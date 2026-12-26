# 用 Steam 好友邀请进入 WorldOnline 私密房

[Steam Online 插件](../../plugins/SteamOnline/README.md)注册 `platform:steam`。Steam 负责本机身份、私有大厅和好友邀请。[WorldOnline](../../Services/Online/README.md)负责玩家令牌、私密房准入与连接协商。进入对局后使用原来的 `Net` 接口。此接入没有启用 Steam 传输、中继、匹配或服务器端 Steam 身份验证。

## 构建与安装

1. 使用获准的 Steamworks SDK、应用和有访问权的测试账号。按[插件说明](../../plugins/SteamOnline/README.md)打开 `WE_NETWORK_STEAM` 并编译。默认关闭。启用时，CMake 会检查 SDK 头文件、导入库和运行库。仓库不会下载或保存这些文件。
2. 将下方插件 ID 合并到 `project.we.yaml`。开发版 Editor 使用引擎的插件产物目录。Runtime 按发行清单的 `plugins.shipped` 加载入口。按[联机发布流程](network-publishing.md)生成包，核对 `network.files.json`。客户端与房主的 `bin/plugins/SteamOnline.dll` 是入口，`bin/online/steam/steam_api64.dll` 是 SDK 运行库，均相对宿主可执行文件。专服可只保留入口。不要把 SDK DLL 放进插件扫描目录。
3. 通过 Steam 启动正式构建。在开发机上直接启动时，将本应用的十进制 AppID 单独写入工作目录的 `steam_appid.txt`。确认 Steam 客户端正在运行、已登录、与游戏运行在同一用户和权限级别，并且账号拥有该应用。发行时移除该文件。详见 Valve 的 [Steamworks API 初始化说明](https://partner.steamgames.com/doc/sdk/api)。
4. 双方项目配置同一个受信任的 [HTTPS online 端点](network-services.md)。保留 `Net:RoomService()` 为 `online`。只有下面明确指定 `"platform:steam"` 的操作才发往 Steam。使用本地回环测试时允许单机 HTTP。

```yaml
plugins:
  enabled: [we.online.steam]
```

## 请求和返回值

所有请求使用 [OnlineProviderV1](network-provider.md) 的 JSON 对象。SteamID、Lobby ID、AppID 和本地邀请编号均为十进制**字符串**。不要用 Luau 的数值转换 SteamID64。Steam 服务拒绝未知请求字段，尤其不要传入 WorldOnline 的 `token`、入场票据、端点或邀请密钥。

| 操作 | 输入 | 成功时的结果 |
| --- | --- | --- |
| `Capabilities` | `{}` | 当前应用的 `appId` 和可用操作列表。首次调用会尝试初始化 SDK。 |
| `Guest` | `{}`，首次登录可加 `inviteTtlSeconds`，范围 5 至 300，默认 90 | `playerId` 为当前 SteamID64，另含 `name`、`appId` 和接收端生效的本地邀请时限。没有 WorldOnline 令牌。 |
| `CreateRoom` | `code` 为 WorldOnline 的 8 位房间码。可加 `capacity`（2 至 32，默认 4）与本人公开的 `worldPlayerId` | 创建邀请制 Steam 大厅。成功后返回 `room`。 |
| `Invite` | 大厅所有者提交 `playerId`（对方的 SteamID64） | 仅允许直接好友。`sent=true` 仅说明 Steam 接受了发送请求。 |
| `Poll` | `{}` | `playerId`、`room` 和至多 16 条本地 `invites`。每条含 `invite`、`from`、`lobbyId`、`expiresIn`。 |
| `JoinRoom` | 本地待处理的 `invite` 编号，可加本人 `worldPlayerId` | 消费该邀请，异步加入并检查大厅所有者、房间码和有效期，返回 `room`。拒绝任意 URL 或直接提交的 Lobby ID。 |
| `Invite` | 本地 `invite` 编号与 `accept=false` | 本地拒绝后返回 `accepted=false`。不会代用户向好友发消息。过期、已使用和已拒绝的编号返回 410 `InvalidInvite`。 |
| `Leave` | `{}` | 离开 Steam 大厅并返回 `state="idle"`。WorldOnline 的房间和游戏会话分别退出。 |

`room` 包含 `lobbyId`、`ownerId`、`code` 和 `members`。每个成员的 `playerId` 是 SteamID64。`worldPlayerId` 是成员自己声明的 24 位小写十六进制 WorldOnline 玩家号，可能稍后才同步。它仅用于定向投递邀请，不能证明账号归属。大厅只写公开房间码和这些玩家号。房主更换、房间码变动或失去成员资格后，下一次检查会退房并返回 `LobbyChanged`。应用应同步结束关联流程。

Steam 的 [LobbyInvite_t](https://partner.steamgames.com/doc/api/ISteamMatchmaking#LobbyInvite_t) 和 [GameLobbyJoinRequested_t](https://partner.steamgames.com/doc/api/ISteamFriends#GameLobbyJoinRequested_t) 进入同一个邀请队列。游戏冷启动时还读取 Steam 传来的 `+connect_lobby`，此时 `from` 可能为 `"0"`。先让用户确认，再加入并核对所有者确实是 Steam 好友。拒绝和过期由本地应用处理，计时从处理邀请通知时开始。平台可能仍显示原邀请。详见 [Steam 大厅和好友邀请](https://partner.steamgames.com/doc/features/multiplayer/matchmaking)。

## Luau 接入

在关卡、系统或实体脚本中调用。服务在请求被轮询时执行 `SteamAPI_RunCallbacks`。在菜单等需要接收邀请的阶段保持短周期 `Poll`，每次等上一请求完成，避免堆积。注册接口返回 0 时本次没有后续回调。

```lua
local steam = "platform:steam"
local function call(service, method, body, done)
    local id = Online[method](body, function(e)
        if not e.done then return end
        if not e.ok then
            warn((e.json and e.json.error) or e.error)
            return
        end
        done(e.json)
    end, service)
    if id == 0 then warn(Online.LastError()) end
    return id
end

local loggedIn, pending = false, false
local invitations = {}
call(steam, "Guest", "{}", function(me)
    loggedIn = true
    -- me.playerId 是 SteamID64。界面可显示 me.name。
end)
local wait = 0
ecs:AddSystem("SteamInbox", function(dt)
    wait -= dt
    if not loggedIn or pending or wait > 0 then return end
    wait, pending = 0.1, true
    local id = Online.Poll("{}", function(e)
        if not e.done then return end
        pending = false
        if e.ok then invitations = e.json.invites else loggedIn = false end
    end, steam)
    if id == 0 then pending, loggedIn = false, false end
end)
```

[可运行示例](../../tests/Network/SteamOnline.py)的 `PROBE` 在真实 Vault 关卡中执行以下完整流程。生产项目可把其中的选择步骤绑定到玩家确认按钮。

1. 双方分别对 `online` 调用 `Guest`，令牌只留在本人内存。房主向 `online` 发送 `CreateRoom`，设置 `private=true` 和 `capacity=2`。向 Steam 的 `CreateRoom` 仅传返回的 `room.code`、容量和自己的 `worldPlayerId`。
2. 房主调用 Steam 的 `Invite`，指定好友 SteamID64。受邀玩家确认 `Poll` 中的发送者，调用 Steam 的 `JoinRoom` 并提供自己的 `worldPlayerId`。如果选择拒绝则调用 Steam 的 `Invite` 并传 `accept=false`。
3. 房主在 Steam 的 `Poll` 里匹配刚才邀请的 SteamID64，取得该成员的 `worldPlayerId`，使用房主自己的 WorldOnline 令牌向 `online` 提交 `Invite`。邀请密钥由 WorldOnline 投递到目标账号的私有邮箱。房主调用 `Net:HostRoom(code, hostToken, 2)`。
4. 访客用自己的令牌轮询 `online`，在 `invites` 中同时核对房间码和房主的 WorldOnline 玩家号，再向 `online` 的 `JoinRoom` 提交自己的令牌、房间码和收到的私密邀请。核对 `room.private`、`room.hostId` 后调用 `Net:JoinRoom(code, guestToken)`。开始协商后，停止脚本对 **WorldOnline** 的 `Poll`，避免取走游戏信令。Steam 轮询可独立继续。
5. 两端等网络操作成功后执行 `Net:SetReady(true)`。退出时依次执行 `Net:Leave()`、Steam 的 `Leave` 和带本人令牌的 WorldOnline `Leave`。具体约束见[房间协商](network-signaling.md)。

## C++ 接入

下面的对象在游戏线程创建，生命周期覆盖所有操作。每帧调用 `Client.Pump()`，在终态回调中立即复制响应。上表的操作都可按同一方式提交。使用 `World::Wui::JsonValue::Parse` 检查返回字段，按上面的顺序用同一客户端分别访问两种服务。

```cpp
#include "World/Network/OnlineProvider.h"
#include <string>

struct SteamMenu
{
    std::string reply;
    uint32_t status = 0;
    World::Network::ServiceClient Client;

    World::Network::NetOperation Start(const char* service, const char* method, const std::string& body)
    {
        using namespace World::Network;
        if (body.size() > 65536) return 0;
        ServiceRequest r{};
        r.Kind = ServiceKind::Online;
        r.Service = service;
        r.Target = method;
        r.Data = body.data();
        r.Size = static_cast<uint32_t>(body.size());
        return Client.Start(r, [](const ServiceEvent& event, void* context) {
            if (event.Notice != ServiceNotice::Finished) return;
            auto& menu = *static_cast<SteamMenu*>(context);
            menu.status = event.Status;
            menu.reply.assign(event.Data ? event.Data : "", event.Size);
        }, this);
    }
};

// 一个操作结束后再提交下一个，避免覆盖同一份 reply。
// SteamMenu menu;
// auto login = menu.Start("platform:steam", "Guest", "{}");
// auto poll = menu.Start("platform:steam", "Poll", "{}");
```

`OnlineCapabilities("steam")` 仅表明入口已注册，真实可用性以 `Capabilities` 或 `Guest` 的终态为准。首次请求按可执行文件的绝对路径加载 SDK，使用 [MSVC 延迟加载](https://learn.microsoft.com/en-us/cpp/build/reference/linker-support-for-delay-loaded-dlls)预解析导入。缺库、缺导出和初始化失败分别报告 `SteamLibraryUnavailable`、`SteamLibraryIncompatible`、`SteamInitFailed`。同一进程中只允许一个模块拥有 SDK 生命周期。另一个模块已加载该运行库时返回 `SteamAlreadyInUse`。登录失效或账号改变后需要重新执行 `Guest`，不会自动改用其他账号或服务。身份来自 [ISteamUser](https://partner.steamgames.com/doc/api/ISteamUser)，好友判断和显示名来自 [ISteamFriends](https://partner.steamgames.com/doc/api/ISteamFriends)。

取消请求使用 `Client.Cancel(id)` 或 `Online.Abort(id)`，继续泵送直到终态。Steam 已经提交的异步建房或入房可能晚到，插件丢弃已取消的请求编号，并在后续轮询收到结果时退出该大厅。在此之前并发建房或入房会得到 `LobbyBusy`。卸载前先离开游戏会话、停止新请求并清空客户端，再按[安全卸载流程](network-provider.md)操作。注册成功后，`RegisterManagedOnlineProvider` 将上下文的销毁责任交给 WorldRuntime。引擎在 DLL 映像仍有效时调用插件的销毁函数，先清理回调，再执行 `SteamAPI_Shutdown`。

## 用真实 SDK 短测

测试启动临时隐藏 Runtime，通过关卡脚本调用插件。使用与 Runtime 同一构建的骨架 Game.dll。非标准目录可加 `--game`。脚本只在临时工作目录创建开发用 AppID 文件。它不会下载 SDK，也没有伪造平台响应的路径。

```powershell
$probe = @("tests/Network/SteamOnline.py", "--runtime", "build/x64-Debug/Runtime/Debug/Runtime.exe",
           "--plugin", "build/x64-Debug/bin/Debug/plugins/Debug/SteamOnline.dll")
python -B @probe --mode missing
python -B @probe --mode solo --app-id $env:SteamAppId
```

- `missing` 有意不复制 SDK 运行库，要求 Steam 返回缺库错误，并验证真实本地 WorldOnline 仍可登录和退出。`solo` 用当前 Steam 账号检查 AppID、取消、建房、离开和再次建房。这两个模式会启动临时本地 WorldOnline。
- 双账号使用两台机器、同一个已授权 AppID、互为好友的测试账号和同一个 HTTPS WorldOnline。将 `$peer` 设为**对方**的 SteamID64 字符串。先在访客机运行下方第一条，看到 `listening` 后在房主机运行第二条。`host` 和 `send` 会向指定好友发出真实邀请。

```powershell
python -B @probe --mode accept --app-id $env:SteamAppId --peer $peer --services network.services.json
python -B @probe --mode host   --app-id $env:SteamAppId --peer $peer --services network.services.json
```

- 两端均须核对 `playing`、正确角色、两位玩家已就绪、`roomReady` 和房间信令，再退回离线。再次执行同一对命令验证退房后重入。拒绝与过期分别将访客模式换为 `reject`、`expire`，房主换为 `send`。访客要求旧邀请再次使用时被拒绝，过期模式使用 5 秒本地时限。发送方单独成功不能证明对方收到、拒绝或成功进入。
- 保存测试记录时注明应用、SDK 版本、两个测试账号的别名、双方模式、结果及平台退出时的诊断。不要记录令牌、邀请密钥或原始信令。没有可用 SDK 和两个真实账号时，该项保持未验证。

# 通过 Epic 好友邀请进入 WorldOnline 私密房

[EOSOnline](../../plugins/EOSOnline/README.md) 向 [OnlineProviderV1](network-provider.md) 注册 `platform:eos`，提供身份、邀请和邀请制大厅。玩家通过 Epic 的 Account Portal 登录，Connect 返回本产品的 Product User ID（PUID）。[WorldOnline](../../Services/Online/README.md) 仍负责令牌、私密房授权与连接协商。此插件未实现 EOS 匹配、P2P、中继或服务端 Epic 身份验票。

## 准备客户端

1. 在 Epic Developer Portal 中为产品配置部署、Epic Account Services 应用和关联的游戏客户端。客户端使用需登录用户的**非受信客户端策略**，具备 Connect、Lobbies 所需权限。应用申请 Basic Profile 和 Friends List。测试账号需要应用访问权并同意授权，两账号应互为 Epic 好友。参见 Epic 的[客户端策略](https://dev.epicgames.com/docs/epic-online-services/eos-fundamentals/client-and-client-policy/client-policy-guide?lang=en-US&slug=dev-portal)、[好友接口](https://dev.epicgames.com/docs/epic-online-services/accounts-and-social/eos-friends-interface?lang=en-US)与[官方大厅示例](https://dev.epicgames.com/docs/epic-online-services/multiplayer/lobbies-and-sessions/lobby-interface/eos-lobbies-sample)。
2. 按[构建说明](../../plugins/EOSOnline/README.md)启用 `WE_NETWORK_EOS`，使用同一套授权 [Windows PC SDK](https://dev.epicgames.com/docs/epic-online-services/platforms/windows) 的头文件、导入库和运行库。将下方 ID 合并进项目清单。按[网络发布说明](network-publishing.md)核对客户端或房主的 `bin/plugins/EOSOnline.dll` 和 `bin/online/eos/EOSSDK-Win64-Shipping.dll`。这两个路径均相对宿主可执行文件。专服可只加载插件入口。
3. 从受控启动环境向客户端进程注入下表的五个值。插件不从脚本、命令行或房间数据读取凭据。环境变量只能避免把值写进工程或构建日志，无法对本机用户保密。**禁止使用 trusted server 策略、后台服务端密钥、WorldOnline 注册密钥或专服凭据。**
4. 在两端配置相同的 [HTTPS 服务](network-services.md)。保持 `Net:RoomService()` 为 `online`，仅对平台请求显式传入 `"platform:eos"`。本地单机测试可使用回环 HTTP。

```yaml
plugins:
  enabled: [we.online.eos]
```

| 客户端进程环境变量 | 取值 |
| --- | --- |
| `WORLD_EOS_PRODUCT_ID` | 产品 ID |
| `WORLD_EOS_SANDBOX_ID` | 沙箱 ID |
| `WORLD_EOS_DEPLOYMENT_ID` | 本次测试或发行所在的部署 ID |
| `WORLD_EOS_CLIENT_ID` | 与 EAS 应用关联的游戏客户端 ID |
| `WORLD_EOS_CLIENT_SECRET` | 仅对应上述非受信游戏客户端的客户端密钥 |

## 登录和轮询

`Online.Guest` 使用 [Auth 登录](https://dev.epicgames.com/docs/epic-online-services/accounts-and-social/eos-epic-account-services/auth-interface/auth-guide/auth-intro)和 [Connect 登录](https://dev.epicgames.com/docs/epic-online-services/eos-fundamentals/connect-interface/connect-guide/log-in-with-an-epic-games-account)。首次返回 202 和 `state="authorizing"` 后，玩家在 Epic 页面完成授权。每帧或每隔几帧提交一次 `Poll`，等上次回调结束再发下一次。收到 `state="connected"` 才能发起大厅操作。授权等待上限为五分钟，实际计时由请求驱动。

```lua
local platform = "platform:eos"
local active, pending = false, false
local playerId, invites
local function received(e)
    if not e.done then return end
    pending = false
    if not e.ok then
        active = false
        warn((e.json and e.json.error) or e.error)
        return
    end
    if e.json.state == "connected" then
        playerId, invites = e.json.playerId, e.json.invites
        -- 显示邀请列表，由玩家确认后再提交 JoinRoom。
    end
end
local function begin(method, json)
    pending = true
    local id = Online[method](json, received, platform)
    if id == 0 then
        active, pending = false, false
        warn(Online.LastError())
    end
end
-- 在玩家选择 Epic 登录时调用。提交其他大厅操作时暂停此处的轮询。
local function signIn()
    if active or pending then return end
    active = true
    begin("Guest", "{}")
end
ecs:AddSystem("EpicInbox", function()
    if active and not pending then begin("Poll", "{}") end
end)
```

首次使用尚未建立 PUID 的账号时，默认返回 `EOSCreateUserRequired`。确认玩家希望新建该产品的用户后再传 `{"createUser":true}`，避免已有其他平台进度的玩家误建新用户。已有用户无需此参数。SDK 的 Epic ID Token 仅在插件内用于 Connect，插件订阅[认证到期通知](https://dev.epicgames.com/docs/epic-online-services/eos-fundamentals/connect-interface/connect-guide/refresh-player-authentication?lang=en-US)并刷新同一身份。玩家取消授权会返回 `EOSLoginCancelled`，授权失败、Connect 失败或登录状态丢失时停止使用该会话。重新发起 `Guest` 才能再次登录。

## 大厅请求

下表的 JSON 参数通过 `Online[方法名](json, 回调, "platform:eos")` 发送。C++ 调用使用 `ServiceClient`，将 `ServiceRequest.Kind` 设为 `ServiceKind::Online`，`Service` 设为 `"platform:eos"`，`Target` 为方法名，提供 JSON 字节和长度。在所有者线程每帧调用 `Pump()`，按回调中的 `Status` 和 `Data` 处理结果。

| 操作 | 输入 | 返回与限制 |
| --- | --- | --- |
| `Capabilities` | `{}` | 操作列表。只确认插件已注册，未加载 SDK。 |
| `Guest` | `{}`，初次可加布尔值 `createUser` 和 5 到 300 的整数 `inviteTtlSeconds`，默认 90 秒 | 启动授权，已登录时返回当前快照。 |
| `Poll` | `{}` | 授权进度，或含 `playerId`、`room` 和至多 32 条 `invites` 的快照。每条邀请含 `from`、本地一次性字符串 `invite` 和 `expiresIn`。 |
| `CreateRoom` | WorldOnline 返回的 8 位 `code`，可加 `capacity`（2 至 32，默认 4）及本人的 `worldPlayerId` | 新建邀请制大厅，禁止房主迁移。元数据发布成功后返回快照。 |
| `Invite` | `{"playerId":"对方 PUID"}` | 仅房主可向已确认的 Epic 好友发送，`sent=true` 表示 SDK 接受请求。 |
| `JoinRoom` | `invite` 和可选的本人 `worldPlayerId` | 消费邀请，验证好友、房主、邀请制权限、应用分组和房间码，返回快照。 |
| `Invite` | `{"invite":"本地邀请编号","accept":false}` | 调用 EOS 拒绝邀请，成功返回 `accepted=false`。过期、拒绝或已用的本地编号均返回 410 `InvalidInvite`。 |
| `Leave` | `{}` | 取消正在进行的门户登录，或由成员离开、房主销毁大厅。已登录用户保留身份，返回 `state="idle"`，可再次建房或凭新邀请加入。 |

插件接收当前登录期间的实时邀请，关闭社交覆盖层，无离线邀请补查。有效期从处理收到通知时算起，过期在本地立即失效，并尝试通知 EOS。脚本无法直接提交原生邀请 ID、任意大厅 ID 或 URL。参阅 Epic 的[大厅接口](https://dev.epicgames.com/docs/epic-online-services/multiplayer/lobbies-and-sessions/lobby-interface/lobby-interface-reference?lang=en-US)、[事件订阅](https://dev.epicgames.com/docs/epic-online-services/multiplayer/lobbies-and-sessions/lobby-interface/lobbies-guide/get-notified-about-lobby-events)和[大厅成员属性](https://dev.epicgames.com/docs/epic-online-services/multiplayer/lobbies-and-sessions/lobby-interface/lobbies-guide/manage-lobby-member-data)。

## 私密房邀请入局

`room` 含 `lobbyId`、`ownerId`、`code` 和 `members`。成员的 `playerId` 与 `ownerId` 都是 Epic PUID。成员自报的 `worldPlayerId` 是 24 位小写十六进制的公开玩家号。大厅只写房间码和公开玩家号，两者都不能证明身份。切勿写入令牌、私密邀请、入场票据或连接信令。

1. 双方各自登录 Epic 并向 `online` 发起 `Guest`。房主在 `online` 创建 `private=true`、`capacity=2` 的房间，再用返回的 `code`、相同容量及自己的公开玩家号创建 EOS 大厅。
2. 房主向指定好友的 PUID 发送 EOS 邀请。访客核对 `from` 并确认后，用本地邀请编号和自己的公开玩家号调用 EOS 的 `JoinRoom`。
3. 房主在 EOS 大厅中匹配刚才邀请的 PUID，使用自己的 WorldOnline 令牌向该成员的公开玩家号发送 `online` 的 `Invite`，然后调用 `Net:HostRoom(code, hostToken, 2)`。
4. 访客通过 `online` 的 `Poll` 从本人邮箱取得私密邀请，核对房间码和房主公开玩家号。再通过 `online` 的 `JoinRoom` 提交自己的令牌、房间码和私密邀请，核对返回的私密属性和房主，调用 `Net:JoinRoom(code, guestToken)`。从此停止脚本对 `online` 的轮询，让[房间协商](network-signaling.md)消费信令。保持平台轮询以处理邀请、状态变更与刷新。
5. 双方连接成功后调用 `Net:SetReady(true)`。退出时依次处理 `Net:Leave()`、EOS 的 `Leave` 与 WorldOnline 的 `Leave`。若收到 `LobbyChanged`，停止关联流程并退出。

每个登录会话串行处理大厅操作。对仍在等待回调的请求调用 `Online.Abort(id)` 或 `ServiceClient::Cancel(id)`，继续轮询。已提交的外部操作可能仍会成功，已发出的邀请无法撤回。晚到的建房、入房或发布成功会触发清理。清理完成前可能返回 `LobbyBusy`，清理失败时通过 `Leave` 重试。授权中的 202 已是该请求的终态，改用 `Leave` 取消授权。

插件在首次登录时从受控路径加载运行库，缺库、版本不兼容、重复占用和缺配置分别报告 `EOSLibraryUnavailable`、`EOSLibraryIncompatible`、`EOSAlreadyInUse` 和 `EOSConfigurationMissing`。卸载前结束联网会话，排空请求。托管销毁函数在插件 DLL 仍有效时移除通知、[释放平台](https://dev.epicgames.com/docs/api-ref/functions/eos-platform-release)、[关闭 SDK](https://dev.epicgames.com/docs/api-ref/functions/eos-shutdown)并释放延迟加载引用。EOS 要求一次初始化，在同一进程中不要让其他模块持有这套 SDK。卸载后如需重新初始化，重启宿主。

## 用真实应用验收

[EOSOnline.py](../../tests/Network/EOSOnline.py) 在临时 Vault 关卡里运行 Luau 和隐藏的 Runtime。Epic 门户由 SDK 打开，需要在浏览器中完成授权。测试不会自动取得 SDK、应用凭据或授权。默认使用同一开发构建的骨架 Game.dll，非标准布局用 `--game` 指明。

```powershell
$probe = @("tests/Network/EOSOnline.py", "--runtime", "build/x64-Debug/Runtime/Debug/Runtime.exe",
           "--plugin", "build/x64-Debug/bin/Debug/plugins/Debug/EOSOnline.dll")
python -B @probe --mode missing
python -B @probe --mode solo
python -B @probe --mode deny
```

- `missing` 仅复制插件，要求缺库时真实本地 WorldOnline 仍能登录和退出。`solo` 验证登录、取消请求、真实私密房、大厅销毁和再次创建。仅在明确允许创建全新 PUID 时加 `--create-user`。`deny` 需要在 Epic 登录页面取消授权，要求收到明确的取消结果。
- 双机使用同一部署与 HTTPS 服务。将各自的 `$peer` 设为对方测试账号在该产品中的 32 位小写十六进制 PUID，可从对应客户端登录成功的 `playerId` 获取。先启动受邀端，看到 `listening` 后启动房主端。`host` 和 `send` 将向指定好友发送真实邀请。

```powershell
python -B @probe --mode accept --peer $peer --services network.services.json
python -B @probe --mode host   --peer $peer --services network.services.json
```

双方必须验证 `playing`、各自角色、两人已就绪、`roomReady` 及房间信令，再回到离线。重复一轮验证再次入局。拒绝或过期检查将受邀端改成 `reject` 或 `expire`，房主改成 `send`。受邀端会尝试重放旧编号，要求得到 `InvalidInvite`。过期检查使用五秒的本地时限。发送方单独成功不能证明好友收到或拒绝。

记录应用与部署别名、SDK 版本、两名测试账号别名和两端结果。不要记录令牌、私密邀请或原始信令。缺少已授权 SDK 或账号时，保留对应未验证项。

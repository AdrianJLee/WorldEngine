# 原生平台适配与安全卸载

通过 `World/Network/OnlineProvider.h`，Game 或插件 DLL 可以把自己的 SDK 接到 `ServiceClient` 和 Luau 的 `Online`。服务名 `platform:studio` 只访问名为 `studio` 的适配器。没有注册、能力不足或正在卸载时，请求会同步失败，凭据不会转发给 HTTP 端点。纯 HTTP 后台可直接使用[项目命名服务](network-services.md)。

## 使用现有的好友邀请插件

仓库包含两套可选的 Windows x64 插件源码，构建开关默认关闭。选择平台后，按对应指南准备获准使用的 SDK 和测试账号，配置开关与 SDK 路径，构建插件并将插件 ID 加入项目的 `plugins.enabled`。

| 接入指南 | CMake 开关与路径 | 插件 ID | `Online` 服务名 |
| --- | --- | --- | --- |
| [Steam 好友邀请](network-steam.md) | `WE_NETWORK_STEAM=ON`、`WE_STEAMWORKS_SDK` | `we.online.steam` | `platform:steam` |
| [Epic 好友邀请](network-eos.md) | `WE_NETWORK_EOS=ON`、`WE_EOS_SDK` | `we.online.eos` | `platform:eos` |

两者提供平台身份、私有大厅和好友邀请，注册的能力为 `Identity | Rooms | Invitations`。具体可用操作以各插件指南和 `Capabilities` 返回值为准。仅在相应的 `Online` 调用中显式指定平台服务名。保留 `Net:RoomService()` 为 `online`，由 [WorldOnline](../../Services/Online/README.md) 处理玩家令牌、私密房准入和[连接协商](network-signaling.md)。请勿把令牌、私密邀请或票据放进平台大厅元数据。

这两套插件都没有接入平台匹配、平台数据传输、中继或专服侧的平台身份验证。若要开发自己的服务提供方，可从下面的注册流程开始。

## 注册位置

- **Game DLL** 从 `WeGameModuleQuery` 返回的 `WeModule.Register(WorldContext&)` 注册，在对应的 `Unregister` 注销。仓库的 [Game/src/GameAPI.cpp](../../Game/src/GameAPI.cpp) 中这两个函数是 `RegisterGameModule` 和 `UnregisterGameModule`。使用自有模块入口时保留原有的 Schema 和场景系统注册，失败时逆序回滚。模板的 `GameProject.cpp` 中 `AttachProjectSystems` 按场景执行，不能在这里注册进程级适配器。只需扩展现有模板时，可以单独编写插件。
- **插件 DLL** 从 `WePluginQuery` 返回的 `WePlugin.Register(WorldContext&, const WeHostApi&)` 注册，在对应的 `Unregister` 注销。这个插件需要链接 `World` 的导入库，并在运行时使用宿主的 `WorldRuntime.dll`。只用 `WeHostApi` 的普通插件无需增加这项依赖。
- **独立宿主 EXE** 可以直接注册本映像内的回调，并自行管理注销和上下文寿命。可卸载 DLL 的三个回调入口必须与其 `Register` 位于同一映像。若 SDK 位于单独的依赖库，在入口 DLL 内写三个转发函数，并让依赖库活到注销完成。

注册名用 1–64 个 ASCII 字母、数字、下划线或连字符，不带 `platform:` 前缀。进程内最多 16 个注册名，不能重名。引擎复制 V1 函数表。DLL 的注册先暂存，待整个 `Register` 成功后才可被调用。返回失败或抛出异常都会撤销本次登记。

### 选择上下文的释放方式

- `RegisterOnlineProvider(name, api)` 由模块管理 `Context` 和 SDK 句柄。注册失败时自行回滚，正常卸载时先确认注销成功再释放资源。
- `RegisterManagedOnlineProvider(name, api, destroy)` 仅在宿主管理的 DLL 注册入口内可用。`destroy(void*)` 必须位于该 DLL，不能抛异常。`Context` 必须独占，不能与其他提供方共用。这个调用本身返回 `false` 时，资源仍由调用方释放。
- 托管注册一旦返回 `true`，WorldRuntime 会在注销、后续模块注册失败回滚或管理器最终清理时，于 DLL 卸载前调用一次 `destroy(Context)`。此时相关请求已取消。模块不得再自行释放同一指针。参见 [Steam 的 Install 和 Destroy](../../plugins/SteamOnline/src/SteamOnline.cpp) 与 [EOS 的实现](../../plugins/EOSOnline/src/EOSOnline.cpp)。

## 随联机包发行

客户端、房主和独立服务器共用一份运行时插件清单。只启用允许向所有玩家分发、能在无窗口服务器注册的 DLL。专服私有模块不得加入通用启用项或其依赖。把密钥和私有实现留在独立服务中。发布器无法判断一个未标记的 DLL 内部是否含有机密。

例如，在项目的 `project.we.yaml` 中选择适配器的**插件 ID**。在脚本里调用时仍使用它注册的**服务名**，两者可以不同。

```yaml
plugins:
  enabled: [com.studio.online]
```

在 `plugins/StudioOnline/plugin.we.yaml` 声明插件及其运行时依赖。没有依赖时可省略 `depends`。

```yaml
id: com.studio.online
scope: project
ship: auto
depends: [com.studio.core]
```

1. 按[插件框架的产物布局](plugin-framework.md)准备 `plugins/StudioOnline/bin/StudioOnline.dll` 和依赖插件的清单与 DLL。也可使用对应项目或引擎的标准开发构建目录。每个 DLL 都须导出 `WePluginQuery`，查询返回的 ID 与其清单一致。
2. 执行[联机发行](network-publishing.md)。发布器从 `plugins.enabled` 出发，递归加入 `depends`，将依赖排在使用方之前。未被选中或引用为依赖的插件即使声明 `ship: always` 也不会随包。开发清单中的旧 `shipped` 和 `tolerate_missing` 无法绕过校验。未启用的插件如果声明了本角色脚本引用的命名空间，发布器会指出引用位置。
3. 如果选中项或其依赖缺失、形成循环、声明 `ship: never`、提供 `editor.*` 扩展，或 ID 和目录名中出现按点分隔的角色或私有标记（如 `server`、`authority`、`client`、`private`），发布会失败。只将可共享插件加入清单。解除依赖或移除相应启用项后重新发布。
4. 在成品中检查 `project.we.yaml` 的 `plugins.shipped` 顺序和 `network.files.json` 的 `bin/plugins/*.dll` 条目。启动时可在日志中查找 `[plugin] loaded` 和 `release manifest order`。联机包缺少必需的插件或注册失败会终止启动，日志给出对应 ID。

当包中包含 `SteamOnline.dll` 或 `EOSOnline.dll` 时，[PackageRole.py](../../tools/network/PackageRole.py) 会为客户端和房主从 Runtime 旁复制对应的 `bin/online/steam/steam_api64.dll` 或 `bin/online/eos/EOSSDK-Win64-Shipping.dll`，缺少所需运行库会中止发布。专服包保留已启用的插件入口，跳过这两种客户端运行库。请将 SDK 运行库放在各自的依赖目录，避免放进 `bin/plugins/`。其他插件的附属库和许可证需要按授权另行部署。

## 能力与调用

| V1 能力 | 位值 | 允许的操作 |
| --- | --- | --- |
| `Identity` | 1 | `Guest` |
| `Rooms` | 2 | `CreateRoom`、`JoinRoom`、`ListRooms`、`SetReady`、`Kick`、`Leave` |
| `Invitations` | 4 | `Invite` |
| `Matchmaking` | 8 | `FindMatch`、`Cancel` |
| `Signaling` | 16 | `Signal` |
| 任一已注册能力 | 非零 | `Capabilities`、`Poll` |

`OnlineCapabilities("studio")` 直接读取本地能力位，返回 0 表示不可用。将适配器设为房间服务需要同时声明 `Rooms | Signaling`，并在离线时成功调用 `NetSession::Get().UseRoomService("platform:studio")`。房间服务还需实现[房间协商协议](network-signaling.md)。V1 不提供替换底层数据传输或平台中继的入口。

完整的可编译示例见 [WePluginTestOnlineProvider.cpp](../../tests/plugins/WePluginTestOnlineProvider.cpp)。它同时导出插件和 Game 入口，使用 DLL 内的请求表演示身份查询、延迟完成和取消。示例中的故意漏注销、失败入口仅用于回归测试。生产适配器需为每次成功注册配对注销。

下面的调用可在示例插件加载成功后使用。让 `Login` 对象存活到终态，在所属线程每帧调用 `login.Client.Pump()`。

```cpp
#include "World/Network/OnlineProvider.h"
#include <string>

using namespace World::Network;

struct Login
{
    std::string Reply;
    ServiceClient Client;

    NetOperation Begin()
    {
        constexpr char body[] = R"({"name":"player-1"})";
        ServiceRequest request{};
        request.Kind = ServiceKind::Online;
        request.Service = "platform:pluginDirectory";
        request.Target = "Guest";
        request.Data = body;
        request.Size = sizeof(body) - 1;
        return Client.Start(request, [](const ServiceEvent& event, void* context) {
            if (event.Error == ServiceError::None)
                static_cast<Login*>(context)->Reply.assign(event.Data, event.Size);
        }, this);
    }
};
```

`Begin()` 返回 0 时立即查看 `Client.LastError()`，本次不会收到回调。Luau 可在系统、关卡或实体脚本内使用同一服务。

```lua
local id = Online.Guest('{"name":"player-1"}', function(event)
    if event.done and event.ok then print(event.json.name) end
end, "platform:pluginDirectory")
```

### 适配器的线程和内存约定

1. 在游戏线程调用注册、请求、轮询、注销和模块管理接口。三个原生回调都应非阻塞，禁止向宿主抛异常。SDK 异步线程只把结果放入适配器自己的队列。
2. `Start` 接收操作名、唯一请求 ID 和最多 65536 字节的 UTF-8 JSON 对象。需要跨调用使用的数据由适配器复制。返回 `false` 表示拒绝，不能遗留请求。每个客户端最多同时持有 16 个请求，同一个平台服务最多 4 个。
3. `Poll` 返回 `false` 表示继续等待。返回 `true` 时应退休该请求，提供最长 65536 字节的 JSON 对象、字节数和 100–599 的状态码。输出缓冲至少有效到下一次适配器调用。引擎复制数据，2xx 为成功，其他有效状态为 `HttpStatus`。格式异常为 `Protocol`。
4. `Cancel` 必须同步解除请求和 SDK 回调的关联，确保上下文可以安全回收。不要在 SDK 回调栈内销毁模块管理器或客户端。业务操作 `Online.Cancel` 用于匹配服务，取消本地请求请使用 `ServiceClient::Cancel(id)` 或 `Online.Abort(id)`。

## 卸载与热重载

1. 先停止发起请求。对仍需接收终态的请求调用 `Cancel(id)` 并继续 `Pump()`，等取消事件返回。只调用 `Cancel` 仍会占用 DLL。放弃整个客户端时用 `Shutdown()`，它会静默撤销该客户端的所有操作。
2. 结束对局并调用 `NetSession::Leave()`。可恢复的断线仍会锁定提供方。若永久移除所选房间适配器，在离线状态显式选回项目的可用服务，例如 `UseRoomService("online")`。
3. 请求卸载或热重载。存在活跃请求、回调或未结束会话时，相关插件或 Game 模块返回 `NotSafePoint`，并在错误文字中给出提供方名称和原因。原 DLL 保持加载。批量卸载也会保留被拒绝的条目，解除占用后重试。
4. 到达卸载安全点后，模块在 `Unregister` 内调用 `UnregisterOnlineProvider(name, context)`。普通注册成功注销后由模块销毁上下文，托管注册由引擎调用销毁函数。宿主会在释放 DLL 前清除该次加载遗漏的注册。新映像须重新注册。管理器最终析构时，宿主还会在映像仍有效时强制取消该模块残留的请求，丢弃其接收器，保留其他提供方和普通 HTTP 操作。正常停机应提前完成上述清理。

这套保护只覆盖平台提供方持有的函数表。模块自行注册的游戏消息接收器及使用其他服务的回调仍须由模块在卸载前解除，详见[网络接口生命周期](network-api.md)。

## 验证范围

`World.Plugins` 使用真实 DLL 测试登记失败、在途请求和会话占用、取消后卸载、覆盖文件再载入、跨提供方隔离与析构回收，也检查托管销毁函数的调用次数。`World.NetPlatform` 覆盖 C++ 和 Luau 的能力检查及请求契约。

`World.NetPackagePlugins` 发布客户端、房主和专服三个独立的 Vault 包，核对依赖顺序与 DLL 清单，在三个进程中调用 `platform:pluginDirectory` 并检查回显。测试还会移除已发布的插件来验证启动失败，并检查禁用、缺失与私有依赖的发布诊断。单独运行 [PackagePlugins.py](../../tests/Network/PackagePlugins.py) 时传入 `--runtime`、`--server` 和 `--plugin`，最后一项指向与 `WePluginTestAlpha.dll` 同目录的 `WePluginTestOnlineProvider.dll`。

仓库未附带 Steamworks 或 EOS SDK。以上测试使用测试提供方，无法证明商业 SDK 构建、登录或好友邀请成功。平台实测需在获准的应用环境中按 [Steam 指南](network-steam.md)或 [EOS 指南](network-eos.md)分别执行。双账号验收应核对双方的收发邀请、拒绝、过期、入局及退房重入结果。

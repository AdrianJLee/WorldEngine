# 联机接口与数据约定

游戏 DLL 通过 `World/Network/NetSession.h` 访问 WorldRuntime 内的会话。Luau 的 `Net` 调用同一实现。一个游戏进程只持有一局。编辑器为每个游戏端启动独立进程。普通单机不调用开房、加入、发现、服务请求时，网络系统不监听端口。

## 开局

| 目的 | C++ · `auto& n = World::Network::NetSession::Get()` | Luau |
| --- | --- | --- |
| 本机房主 | `n.Host(27777, 8)` | `Net:Host(27777, 8)` |
| 检查发行角色是否允许开房 | `n.CanHost()` | `Net:CanHost()` |
| 局域网监听 | `n.Host(27777, 8, "0.0.0.0")` | `Net:Host(27777, 8, "0.0.0.0")` |
| 查询可见房主 | `n.Discover()`、`n.NextRoom()` | `Net:Discover()`、`Net:NextRoom()` |
| 直连 | `n.Join("127.0.0.1", 27777)` | `Net:Join("127.0.0.1", 27777)` |
| 已加入大厅的成员 | `n.HostRoom(code, token, 4)`、`n.JoinRoom(code, token)` | `Net:HostRoom(code, token, 4)`、`Net:JoinRoom(code, token)` |
| 匹配到独立服务器 | `n.JoinTicket(ip, port, ticket)` | `Net:JoinTicket(ip, port, ticket)` |
| 准备、移出、离开 | `n.SetReady(true)`、`n.Kick(player)`、`n.Leave()` | `Net:SetReady(true)`、`Net:Kick(player)`、`Net:Leave()` |
| 暂时断开后恢复 | `n.Suspend()`、`n.Resume()` | `Net:Suspend()`、`Net:Resume()` |
| 离线选择路径与弱网 | `n.ConfigureTransport(PathPolicy::PreferDirect, NetworkPreset::Poor)` | `Net:ConfigureTransport("prefer", "poor")` |
| 动态生成与移交 | `n.Spawn(scene, prototype, owner, parent)`、`n.TransferOwner(scene, object, owner)` | `Net:Spawn(prototype, owner, parent)`、`Net:TransferOwner(object, owner)` |
| 回收动态实体 | `n.Despawn(object)` | `Net:Despawn(object)` |

路径策略可选 `direct`、`prefer`、`relay`，默认直连。后两项需要配置 TURN 环境变量，缺失时禁止开局，直到显式重新配置。弱网预设为 `off`、`typical`、`poor`，默认关闭。弱网延迟作用于出站的游戏消息，连接统计中的传输 RTT 不包含这部分延迟。已连接时不能改配置。

开房、加入、恢复返回操作。原生调用返回 0 或脚本返回 nil 表示未启动。C++ 用 `n.Operation(id)` 和 `n.Cancel(id)`。Luau 用 `op:State()` 和 `op:Cancel()`。状态包括 pending、succeeded、cancelled、failed 和 unknown。操作历史只保留最近 128 项。失败原因由 `Error()` 提供。`Status()` 返回 JSON 诊断快照。

`LocalId()` 在专服或尚未分配本地席位时返回 0。`IsAuthority()` 在房主或专服上为真。所有者编号是本局的编号，专服可用 `OnlinePlayer(player)` 查询已核验的大厅身份。不要用客户端正文里自报的身份做授权。

## 连接错误与重试

原生代码读取 `n.ErrorCode()` 和 `n.CanRetry()`，脚本读取 `Net:ErrorCode()` 和 `Net:CanRetry()`。它们描述当前会话的最近一次连接错误，开始新操作时清空。实时状态 JSON 对应 `errorCode` 和 `retryable`，脱敏回放不包含这些字段。不要用原始错误字符串决定业务行为。

| 错误码 | 允许提示稍后重试 | 处理 |
| --- | --- | --- |
| `none` | 否 | 当前无错误 |
| `room_full` | 是 | 等待玩家离开或席位保留期结束 |
| `unreachable`、`timeout`、`disconnected`、`service_unavailable` | 是 | 检查连接，仍有保留席位时可用 `Resume` |
| `queue_full` | 是 | 降低发送频率，待积压消退后重连 |
| `access_denied`、`service_rejected`、`kicked`、`resume_expired` | 否 | 检查身份和房间权限，必要时重新获取凭证或重新加入 |
| `version_mismatch`、`level_mismatch`、`configuration`、`listen_failed` | 否 | 核对两端协议、关卡包、配置或端口 |
| `server_draining`、`unknown` | 否 | 更换服务器或查看诊断信息 |

重试标记仅用于连接提示。它不会自动重放玩法请求、复用一次性入场票据或保证下一次操作成功。单个请求的限流通知仍由 `Poll` 返回。

## 区分短暂断线和新一局

| C++ | Luau | 用途 |
| --- | --- | --- |
| `n.SessionGeneration()` | `Net:SessionGeneration()` | 本机开局代次。新开的房间和新加入的对局取得新值，切图和恢复连接保留原值，主动离开后为 0。不能作为跨进程 ID。 |
| `n.RetainsPlayer(id)` | `Net:RetainsPlayer(id)` | 仅权威端可查询。玩家在线或暂断保留席位时为真。到期、离开或被移除后为假。 |
| `n.CanResume()` | `Net:CanResume()` | 离线客户端仍持有恢复凭据。最终是否允许恢复由权威端决定。 |

保留期内不要把角色或背包转给新玩家。需要让旁观者补位时，按当前玩家编号分配空闲角色，并再次检查角色上的 Owner 和玩家的准备状态。游戏内的席位序号和网络分配的玩家编号可能不同。密室示例在新一局开始时还原钥匙和门的位置。

## 声明与处理

编号范围为 1 至 65534，单个项目至多 256 条。名字最多 64 个 ASCII 字符，可用字母、数字、下划线和点号。每条规则选择一种定义来源。只有标为可选的自动字段允许在对端缺失。两端都声明的规则，其编号、名称、类型、大小、实时选项、消息策略、字段绑定和可选设置必须一致。

以下 C++ 和 Luau 片段是同一请求的两种写法。若已通过[协议面板或源码注解](network-protocol.md)完整配置规则，只注册接收器即可。示例中的 `resolve` 和 `resolvePickup` 由项目实现。完整的拾取裁决可参考 [C++ 系统](../../templates/network/native/src/Systems/VaultAuthority.h)或 [Luau 关卡脚本](../../templates/project-example/assets/scripts/levels/NetworkCoop.luau)。

~~~cpp
#include "World/Network/NetSession.h"
using namespace World::Network;

bool BindPickup(Receiver resolve, void* game) {
    auto& n = NetSession::Get();
    return n.Define(4101, "Vault.Action", MessageKind::Request, 16)
        && n.SetMessagePolicy(4101, 12, 1024, 2)
        && n.On(4101, resolve, game);
}

bool TakeKey(uint64_t object, uint64_t requestSequence) {
    return NetSession::Get().Send(4101, "take", 4, 0, object, requestSequence);
}
~~~

~~~luau
assert(Net:Define(4101, "Vault.Action", "request", 16))
assert(Net:SetMessagePolicy(4101, 12, 1024, 2))
assert(Net:On(4101, function(m)
    if Net:IsAuthority() and m.data == "take" then
        resolvePickup(m.sender, m.object, m.sequence)
    end
end))
-- 在玩家准备好、点击领取按钮后执行。41 是本例的请求序号。
local sent = Net:Send(4101, "take", 0, "996000000000000005", 41)
~~~

原生接收器签名为 `void(const MessageView&, void*)`。消息数据只在回调期间有效。脚本以十进制字符串接收对象 ID 和序号，避免大整数精度损失。发送时 Luau 的自定义序号为正 32 位整数，省略时引擎自动生成。正文按字节处理，协议并不自动序列化 C++ 内存布局或任意 Lua 表。游戏层还需校验命令、数据范围和对象类型。

| 类型 | 方向与用途 |
| --- | --- |
| request | 准备好的玩家提交给权威端。房主走同一条处理路径。连接决定发送者。 |
| event | 权威端通过 `Send` 发给指定玩家，目标为 0 时广播。按消息类型过滤旧序号。 |
| field | 权威端以 `Publish` 保留最后一个值，或通过 `BindField` 自动同步组件属性。迟加入和恢复时发送可见的基线。只走可靠通道。 |

可靠正文上限 60000 字节。实时通道允许至多 1100 字节，可能丢失或乱序，适合能被后续数据替代的消息。序号在同一玩家、消息类型、场景代次内单调递增。去重无法代替游戏数据库事务。发奖时需要在一次权威裁决内完成条件检查和唯一性更新。

## 限制请求和事件

在 `Define` 之后、首次握手和发送之前配置。上例允许每秒 12 条拾取请求和 1024 字节，入队优先级为高。对已经定义的 4102 回复事件，C++ 可调用 `n.SetMessagePolicy(4102, 24, 4096, 1)`，Luau 可调用 `Net:SetMessagePolicy(4102, 24, 4096, 1)`。最后一项可省略，默认为普通。条数和带宽各自传 0 可关闭相应限制。字段不接受这项设置。

| 发生位置 | 如何处理 |
| --- | --- |
| 本地发送 | 额度不足或队列拥挤时，`Send` 可返回 `false`。发送成功也要等待权威回复或同步状态。 |
| 权威端对远程可靠请求限流 | 客户端在 `n.Poll(m)` 返回真时检查 `m.Type == Notice::RateLimited`，或在 `local m = Net:Poll()` 之后检查 `m and m.kind == "rateLimited"`。通知带原请求的编号、对象和序号，绕过请求接收器。 |
| 权威端对远程实时请求限流 | 只计数并丢弃，不发拒绝通知。后续更新应能替代旧消息。 |

明确收到限流通知后，可等额度恢复再用**递增的新序号**重试。若同一业务操作可能被重复提交，另外携带稳定的业务编号，由权威端保证幂等。用 `Status()` 中的 `throttled` 查看限流和队列压力导致的拦截次数。计费、取值范围和优先级见[协议配置](network-protocol.md)。

## 手动发布字段

`n.Publish(object, field, bytes, size, player)` 对应 `Net:Publish(object, field, bytes, player)`。最后一个参数为 0 或省略时公开，非零时只发给指定玩家。调用者负责选择收件人。例如 `Net:Publish(key, 4104, "key", winner)` 只把钥匙放进赢家的背包。调用 `TransferOwner` 移交网络实体时，发给旧所有者的私有字段会撤回，旧端收到 `removed`。新所有者的私有内容需要重新发布。

一个场景最多保存 4096 个手动字段，含帧头的存储限额为 512 KiB。`Despawn(object)` 回收动态子树并撤销持久字段。对关卡预置实体只停止同步，关卡实体本身仍交给游戏代码管理。

## 自动同步组件属性

以 [NetworkCoop 的门](network-examples.md)为例。两端都要加载带有 `MeshRendererComponent` 的实体并启用其网络身份。在首次握手前选用下面一套声明。颜色同步模板已经声明并订阅了 4180，使用该模板时直接修改原有脚本，避免重复声明或注册回调。

~~~cpp
#include "World/Network/NetSession.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"

bool DeclareTint() {
    using namespace World::Network;
    auto& n = NetSession::Get();
    return n.Define(4180, "Vault.Tint", MessageKind::Field, 16)
        && n.BindField(4180, "World::MeshRendererComponent.Color", "vec4");
}

// 只在权威端判定开门成功后调用。
void ShowOpenDoor(World::Scene& scene) {
    if (!World::Network::NetSession::Get().IsAuthority()) return;
    auto door = scene.GetEntityByUUID(996000000000000004ull);
    if (!door || !door.HasComponent<World::MeshRendererComponent>()) return;
    door.GetComponent<World::MeshRendererComponent>().Color = {0.10f, 0.96f, 0.38f, 1.0f};
    scene.MarkChanged<World::MeshRendererComponent>();
}
~~~

~~~luau
assert(Net:Define(4180, "Vault.Tint", "field", 16))
assert(Net:BindField(4180, "World::MeshRendererComponent.Color", "vec4"))

-- 可选。客户端收到通知时，组件已更新，可以直接读颜色。
assert(Net:OnRequired(4180, function(m)
    if m.kind ~= "field" or m.object ~= "996000000000000004" then return end
    local door = ecs:ResolveEntity(m.object)
    local mesh = door and door:GetComponent("MeshRendererComponent")
    if mesh then print(mesh.Color.y) end
end))
~~~

- `BindField` 的第四个参数为 `ownerOnly`，默认 `false`。绑定对具有该组件的**所有相关网络实体**生效，回调可按对象 UUID 筛选。传 `true` 只同步给当前所有者，未分配所有者时不会下发。不要用 `Publish` 写同一编号。
- 权威端按网络身份的 `RateHz` 采样，发送初值和后续变化。休眠暂停常规更新，撤权仍会处理。客户端会重新应用权威值。在组件仍存在时，失去可见性或断开会恢复首次覆盖前的本地值。重连或新获权限时自动接收基线。详见[动态实体、可见性与变换预算](network-dynamic.md)。
- 客户端无需注册接收器即可同步。注册了接收器时，写入后派发 `Notice::Field`，撤回时派发 `Notice::Removed`，Luau 对应 `field` 和 `removed`。未订阅的自动字段不会进入 `Poll()`。房主直接使用权威组件，不依赖客户端回调。
- 单个接收者最多有 4096 个相关的对象与自动字段组合。路径或类型与已加载的 Schema 不符、非有限浮点值或超出 Schema 范围都会导致场景同步失败。可绑定类型、尺寸和可见性见[协议配置](network-protocol.md)。

## 查询每条连接支持的自动字段

`BindField` 默认创建必需绑定。若允许对端缺少 4180，使用上例的动态声明时，在 `BindField` 成功后、首次握手前调用 `n.SetFieldOptional(4180)` 或 `Net:SetFieldOptional(4180)`。第二个参数默认 `true`，传 `false` 可恢复必需设置。请求、事件和手动发布的字段不接受此设置。使用[面板或源码注解](network-protocol.md#让缺少颜色规则的客户端也能加入)声明时，直接在原规则上设置可选性。

握手成功后，在每条连接上单独查询。客户端省略玩家编号或传 0，房主和专服传入要查询的远端玩家编号。

| 查询端 | C++ | Luau |
| --- | --- | --- |
| 客户端 | `n.FieldNegotiated(4180)` | `Net:FieldNegotiated(4180)` |
| 权威端 | `n.FieldNegotiated(4180, player)` | `Net:FieldNegotiated(4180, player)` |

若一端没有声明该可选规则，这条连接的查询结果为 `false`，引擎跳过颜色同步，客户端保留本地场景或原型的初值。两端都声明了同一编号却配置冲突时，握手会失败。返回 `true` 仅表示这条连接支持该字段，具体实体仍受可见性和所有者限制。要在颜色实际写入后更新界面，可使用上例的字段回调。

## 生命周期

- `GameApp` 在游戏线程驱动网络和服务回调。`FixedStep` 在场景固定更新前派发已注册消息，场景更新后同步变换与绑定属性。未注册的请求、事件、手动字段与成员通知由 `Poll()` 消费，项目应定期排空。不及时消费会触发队列限制。
- `On` 每个编号只接受一个接收器。原生模块卸载前用 `On(id, nullptr, nullptr)` 注销并释放上下文。Luau 用 `Net:On(id, nil)` 或随所属脚本作用域回收。在线期间延后系统脚本热重载，改变协议布局后应重新启动会话。
- 在场景挂载时为必需的裁决者调用 `n.OnRequired(id, receiver, context)` 或 `Net:OnRequired(id, callback)`。找不到规则或已有接收器时立即停止联网，修复冲突并重新启动游戏。仍可用普通 `On` 解绑定。使用 `Poll` 的项目无需注册接收器。
- `CanHost()` 表示当前发行包允许主持对局。客户端包中返回 false，应仅显示加入和匹配入口。是否已连接、端口是否可用仍以实际开房操作为准。
- `Suspend` 和意外断线保留 15 秒恢复机会。`Resume` 重用对应的席位和已发布字段。主动 `Leave` 会清掉本地恢复信息。房主掉线时结束本局。
- 权威端 `NextScene()` 增加同步代次、清空旧状态并重置准备。项目仍须协调关卡加载和重新准备。它自身不会把一个关卡文件推送到其他机器。
- [权威动态实体](network-dynamic.md)以各端都存在的关卡实体为原型。可见性过滤无法隐藏已经随资产分发的秘密。

## 接入其他平台

`World/Network/OnlineProvider.h` 定义版本 1 的原生能力表。模块在离线时调用 `RegisterOnlineProvider`，传入模块拥有的上下文、非阻塞 Start / Poll / Cancel 以及所支持的 Identity、Rooms、Invitations、Matchmaking 和 Signaling 位。`OnlineCapabilities(name)` 为 0 表示未注册。连接期间或还有请求在用时禁止注销。所有回调在所属线程执行，禁止让异常穿过 DLL 边界。停止操作后必须先确认 `UnregisterOnlineProvider` 成功再卸载相关 DLL。

服务名 `platform:studio` 选择名为 studio 的原生适配器。C++ 使用 `ServiceKind::Online`，脚本可用 `Online.Guest("{}", callback, "platform:studio")`。缺少能力时同步拒绝，不会把令牌转交其他服务。适配器返回长度明确的 JSON 对象和状态码，凭据留在项目自己的认证流程中。自有 HTTP 后台也可直接按 [WorldOnline 的接口](../../Services/Online/README.md)实现，用项目命名端点选择。

仓库提供可选的 [Steam 好友邀请](network-steam.md)和 [Epic 好友邀请](network-eos.md)插件源码，默认关闭，不附带 SDK。两个插件都保留 WorldOnline 的房间准入和连接协商。DLL 注册、托管销毁、打包和验证边界见[原生平台适配与安全卸载](network-provider.md)。

[合作示例工程](network-examples.md) · [动作预测、历史射线与回合](network-simulation.md) · [外部服务](network-services.md) · [房间协商](network-signaling.md) · [诊断](network-diagnostics.md)

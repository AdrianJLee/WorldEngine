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

## 区分短暂断线和新一局

| C++ | Luau | 用途 |
| --- | --- | --- |
| `n.SessionGeneration()` | `Net:SessionGeneration()` | 本机开局代次。新开的房间和新加入的对局取得新值，切图和恢复连接保留原值，主动离开后为 0。不能作为跨进程 ID。 |
| `n.RetainsPlayer(id)` | `Net:RetainsPlayer(id)` | 仅权威端可查询。玩家在线或暂断保留席位时为真。到期、离开或被移除后为假。 |
| `n.CanResume()` | `Net:CanResume()` | 离线客户端仍持有恢复凭据。最终是否允许恢复由权威端决定。 |

保留期内不要把角色或背包转给新玩家。需要让旁观者补位时，按当前玩家编号分配空闲角色，并再次检查角色上的 Owner 和玩家的准备状态。游戏内的席位序号和网络分配的玩家编号可能不同。密室示例在新一局开始时还原钥匙和门的位置。

## 声明与处理

编号范围为 1 至 65534，单个项目至多 256 条。名字最多 64 个 ASCII 字符，可用字母、数字、下划线和点号。每条规则选择一种定义来源。两端的规范编号、名字、类型、大小和实时选项必须一致。下面两段分别演示同一请求的两种定义方式。一个项目只运行其中一份。如果已经在编辑器定义，请省略 `Define`。

~~~cpp
#include "World/Network/NetSession.h"
using namespace World::Network;

bool BindPickup(Receiver resolve, void* game) {
    auto& n = NetSession::Get();
    return n.Define(4101, "Vault.Action", MessageKind::Request, 16)
        && n.On(4101, resolve, game);
}

bool TakeKey(uint64_t object, uint64_t requestSequence) {
    return NetSession::Get().Send(4101, "take", 4, 0, object, requestSequence);
}
~~~

~~~luau
assert(Net:Define(4101, "Vault.Action", "request", 16))
assert(Net:On(4101, function(m)
    if Net:IsAuthority() and m.data == "take" then
        resolvePickup(m.sender, m.object, m.sequence)
    end
end))
-- 在玩家准备好、点击领取按钮后执行。重试同一次请求时复用序号。
local sent = Net:Send(4101, "take", 0, "996000000000000005", 41)
~~~

原生接收器签名为 `void(const MessageView&, void*)`。消息数据只在回调期间有效。脚本以十进制字符串接收对象 ID 和序号，避免大整数精度损失。发送时 Luau 的自定义序号为正 32 位整数，省略时引擎自动生成。正文按字节处理，协议并不自动序列化 C++ 内存布局或任意 Lua 表。游戏层还需校验命令、数据范围和对象类型。

| 类型 | 方向与用途 |
| --- | --- |
| request | 准备好的玩家提交给权威端。房主走同一条处理路径。连接决定发送者。 |
| event | 权威端通过 `Send` 发给指定玩家，目标为 0 时广播。按消息类型过滤旧序号。 |
| field | 权威端通过 `Publish` 持久化最后一个值，迟加入和恢复时发送基线。只走可靠通道。 |

可靠正文上限 60000 字节。实时通道允许至多 1100 字节，可能丢失或乱序，适合能被后续数据替代的消息。序号在同一玩家、消息类型、场景代次内单调递增。去重无法代替游戏数据库事务。发奖时需要在一次权威裁决内完成条件检查和唯一性更新。重试需要返回相同业务结果时，项目应按请求编号缓存结果。

`n.Publish(object, field, bytes, size, player)` 对应 `Net:Publish(object, field, bytes, player)`。最后一个参数为 0 或省略时公开，非零时只发给对应玩家。切换所有者时旧端收到 removed。新所有者的私有内容需要重新发布。一个场景最多保存 4096 个字段，含帧头的存储限额为 512 KiB。`Despawn(object)` 回收动态子树并撤销持久字段。对关卡预置实体只停止同步，关卡实体本身仍交给游戏代码管理。

## 生命周期

- `GameApp` 在游戏线程驱动网络和服务回调。`FixedStep` 在场景固定更新前派发已注册消息，场景更新后按网络身份采集变换。未注册的消息与成员通知由 `Poll()` 消费，项目应定期排空。不及时消费会触发队列限制。
- `On` 每个编号只接受一个接收器。原生模块卸载前用 `On(id, nullptr, nullptr)` 注销并释放上下文。Luau 用 `Net:On(id, nil)` 或随所属脚本作用域回收。在线期间延后系统脚本热重载，改变协议布局后应重新启动会话。
- 在场景挂载时为必需的裁决者调用 `n.OnRequired(id, receiver, context)` 或 `Net:OnRequired(id, callback)`。找不到规则或已有接收器时立即停止联网，修复冲突并重新启动游戏。仍可用普通 `On` 解绑定。使用 `Poll` 的项目无需注册接收器。
- `CanHost()` 表示当前发行包允许主持对局。客户端包中返回 false，应仅显示加入和匹配入口。是否已连接、端口是否可用仍以实际开房操作为准。
- `Suspend` 和意外断线保留 15 秒恢复机会。`Resume` 重用对应的席位和已发布字段。主动 `Leave` 会清掉本地恢复信息。房主掉线时结束本局。
- 权威端 `NextScene()` 增加同步代次、清空旧状态并重置准备。项目仍须协调关卡加载和重新准备。它自身不会把一个关卡文件推送到其他机器。
- [权威动态实体](network-dynamic.md)以各端都存在的关卡实体为原型。变换以毫米量化，旋转以四元数传输。相关性半径按世界缩放计算。观察位置优先使用玩家拥有的最小 UUID 预置实体，缺少时选其最小 UUID 动态根节点。离开半径有 5% 滞回。仅过滤变换无法隐藏已经随资产分发的秘密。

## 接入其他平台

`World/Network/OnlineProvider.h` 定义版本 1 的原生能力表。模块在离线时调用 `RegisterOnlineProvider`，传入模块拥有的上下文、非阻塞 Start / Poll / Cancel 以及所支持的 Identity、Rooms、Invitations、Matchmaking 和 Signaling 位。`OnlineCapabilities(name)` 为 0 表示未注册。连接期间或还有请求在用时禁止注销。所有回调在所属线程执行，禁止让异常穿过 DLL 边界。停止操作后必须先确认 `UnregisterOnlineProvider` 成功再卸载相关 DLL。

服务名 `platform:studio` 选择名为 studio 的原生适配器。C++ 使用 `ServiceKind::Online`，脚本可用 `Online.Guest("{}", callback, "platform:studio")`。缺少能力时同步拒绝，不会把令牌转交其他服务。适配器返回长度明确的 JSON 对象和状态码，凭据留在项目自己的认证流程中。自有 HTTP 后台也可直接按 [WorldOnline 的接口](../../Services/Online/README.md)实现，用项目命名端点选择。

仓库不附带 Steamworks 或 EOS SDK。`World.NetPlatform` 覆盖能力表、ABI 拒绝、跨语言回调、取消和卸载，仅验证适配器契约。实际 DLL 的注册时机和回收流程见[原生平台适配与安全卸载](network-provider.md)。

[三种示例工程](network-examples.md) · [动作预测、历史射线与回合](network-simulation.md) · [外部服务](network-services.md) · [房间协商](network-signaling.md) · [诊断](network-diagnostics.md)

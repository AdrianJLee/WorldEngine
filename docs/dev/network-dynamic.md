# 权威动态实体

房主或专服可以从当前关卡的实体生成运行时副本。各端必须安装同一版本的关卡和组件定义。先在检查器里给原型添加网络身份，启用 `Enabled` 和 `SyncTransform`，设置队伍、范围、所有者过滤和更新频率。原型仍然留在关卡中，创建副本不会移走它。

## 用关卡里的门和钥匙试一次

`NetworkCoop.wlevel` 中的门和钥匙分别是 `996000000000000004` 和 `996000000000000005`。以下示例在房主或专服运行，将钥匙的副本挂在门的副本上。示例中的 `player` 应来自已验证的会话成员。

~~~cpp
#include "World/Network/NetSession.h"

uint64_t MakeVault(World::Scene& scene, uint32_t player)
{
    auto& net = World::Network::NetSession::Get();
    if (!net.IsAuthority()) return 0;
    const auto door = net.Spawn(scene, 996000000000000004ull);
    if (!door) return 0;
    const auto key = net.Spawn(scene, 996000000000000005ull, player, door);
    if (!key) {
        net.Despawn(door);
        return 0;
    }
    return door;
}
~~~

Luau 的 UUID 使用十进制字符串，玩家编号使用数字。下例包含移交和清理入口。

~~~luau
local function makeVault(player)
    if not Net:IsAuthority() then return nil end
    local door = Net:Spawn("996000000000000004")
    if not door then return nil end
    local key = Net:Spawn("996000000000000005", player, door)
    if not key then
        Net:Despawn(door)
        return nil
    end
    return {
        door = door,
        key = key,
        transfer = function(nextPlayer) return Net:TransferOwner(key, nextPlayer) end,
        remove = function() return Net:Despawn(door) end,
    }
end
~~~

## 调用时机和生命周期

- 只在游戏线程调用。客户端可通过项目声明的请求表达意图，由权威端检查玩家、目标、数量和游戏规则，再由权威端选取允许的原型。禁止把请求里任意给出的 UUID 直接转发给 `Spawn`。
- `Spawn(scene, prototype, owner, parent)` 返回新 UUID，拒绝时返回 0，Luau 返回 `nil`。不传 `owner` 或传 0 表示由权威端持有。不传 `parent` 时副本是根节点。有父对象时沿用原型的**局部**位置、旋转、缩放和继承设置。父对象可以是已有网络实体，也可以是本轮刚返回的动态 UUID。
- 停止的场景和已处于脚本结构写入作用域的回调可立即创建。其他活动场景调用会先预留 UUID，待场景提交结构命令后再用 `scene.GetEntityByUUID(id)` 取得实体。在提交前可以移交、取消或作为后续生成的父对象。原型、父对象或命令来源在提交前失效时，创建会取消。不要在遍历中手动刷新结构队列。
- `TransferOwner(scene, id, player)` 立即更新权威归属。旧所有者专属的已发布字段会被撤回，项目需为新所有者重新发布。所有权不授予客户端创建、改写权威变换或销毁对象的权限。
- `Despawn(id)` 撤销动态子树和关联的已发布字段。对关卡预置实体调用时，仅撤销其复制并清理动态后代。要改变动态对象的父级，请销毁后按新关系重新生成。切图、离开和断开会取消未提交的创建、移除已生成副本，并还原预置实体的网络覆盖。运行时副本不会写回关卡资产。

## 客户端会收到什么

首次可见、权限移交、丢失基线后的全量恢复、迟加入和重连都使用可靠控制通道。每个生成包固定 93 字节，含场景代次、对象 UUID、版本、原型 UUID、父 UUID、所有者和完整局部变换。双方按本地 Schema 的复制规则克隆单个原型的已注册组件，包括渲染、数据层和已加载的脚本组件。父子链接按本地实体句柄重建。网络不会加载消息指定的资产路径、脚本或任意组件数据。原型自身的子树不会隐式复制，需要逐个声明动态子对象。

首帧确认后只发送量化变换差量。非变换组件沿用各端原型初值，游戏中的额外状态请使用 [字段与消息](network-api.md) 同步。没有匹配的本地原型时不创建副本，原型重新加载后可在后续同步时建立副本。若本地已有同 UUID 的其他实体，会保留本地实体。

距离匹配按世界缩放计算，离开半径有 5% 滞回。观察位置优先取玩家拥有且 UUID 最小的预置同步实体，缺少时取其拥有且 UUID 最小的动态根。子对象和所有动态父级及其预置父对象均通过可见性检查后，才按父到子的顺序建立副本。离开范围、失去权限或销毁时按子到父撤销。重入范围时重新发全量。客户端丢弃旧代次和被撤销版本的迟到消息。

每个场景代次同时最多 512 个动态对象，动态父链最多 32 层。累计撤销记录达到 65536 条后停止接收新生成请求。单个观察者每步最多接收 256 个复制包、48 KiB 数据，超出的部分在后续步骤继续。

## 验证

`World.NetReplication` 从 `NetworkCoop.wlevel` 分别实例化权威和客户端场景，检查渲染组件、层掩码、父子句柄、旋转和缩放后的世界坐标，以及权限移交、重连、旧包重放、活动场景的命令提交和撤销。`World.NetSession` 覆盖独立进程之间的实际会话路径。

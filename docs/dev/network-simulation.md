# 联机运动、历史射线和回合

原生项目包含 `World/Network/NetSimulation.h`，使用 `World::Network::NetMotion`、`NetHistory` 和 `NetTurn`。Luau 的 `NetMotion` 与 `NetTurn` 调用同一份实现。所有操作在游戏线程执行。

## 固定步与预测

建立会话后，在项目脚本中为每个参与者调用一次 `NetMotion.Open(actor, origin, speed, radius?, mask?)`。同一编号再次打开会清空该角色的历史，适用于重生或重新取得基线。编号是项目分配的正 32 位整数，一次最多保留 256 个流。销毁时调用 `NetMotion.Close(actor)`。离开、切换场景或关闭 VM 时会清空本地仿真。

引擎在 `GameApp` 的固定步中先分发 `Net.On`，再推进运动和回合，最后执行场景物理。运行频率取自项目的 `fixed_step_hz`。将输入提交与画面刷新分开，同一帧执行多个固定步时，方向持续生效，按下的位只在下一步产生一次。项目可在更新回调中读取位置并消费事件。

```luau
-- 在会话就绪后初始化。spawn 和 axes 都是 vec3.new 或 vector.create 创建的向量。
local actor = Net.LocalId()
assert(NetMotion.Open(actor, spawn, 5))
local seq = 0
local function input(axes, pressed)
    seq += 1
    assert(NetMotion.SubmitInput(actor, seq, axes, pressed))
end

local function updateVisual(visual)
    local state = NetMotion.State(actor)
    if not state then return end
    visual:SetPosition(state.position)
    while true do
        local edge = NetMotion.NextEdge(actor)
        if not edge then break end
        -- 按 edge.tick 和 edge.pressed 触发项目的单次表现。
    end
end
```

- 方向长度截到 1，保留模拟摇杆的较小输入。最大速度由项目在创建时设定，范围为 (0, 1000] 米/秒。停止移动要提交零向量。输入序号从 1 开始递增，拒绝重复、倒退及一次跳过超过 256 的序号。同一步内保留最新的方向，按下位按位合并。
- 每步只积分一次。状态中的 `sequence` 是已应用的输入序号，`tick` 是本机固定步号，两者可能不同。最近 256 步的位移和最多 256 条未读事件分别保存。项目应及时读取事件。
- 服务器从经认证的请求 `msg.sender` 取得玩家编号，使用服务器配置的出生点、速度和碰撞参数。正半径启用权威侧 Jolt 球扫，单位为米，上限 100。掩码选择参与碰撞的层，应排除控制器自身。接触动态刚体时仅沿接触法线传递闭合速度。原生调用为 `Advance(tick, &scene, radius, mask)`。客户端和仅做显示的角色省略半径。
- 项目通过 `Net.Send` 发送输入及对应的客户端步号。服务器校验步号、所有权和输入，积分后回传确认到的**客户端固定步号**和服务器位置。客户端调用 `NetMotion.Reconcile(actor, confirmedTick, position)`，只重演较新的位移。重复、未来或已经被淘汰的确认返回 false。丢失历史时重新取得权威基线并通过 `Open` 重置序号。重演不会重复触发按键、奖励或物理冲量。
- `State` 还提供 `pending`、`correction` 和 `clockOffset`，分别是缓冲步数、上次纠正距离（米）和远端时钟偏移（步）。远端快照写入 `NetMotion.Snapshot(actor, serverTick, position, teleport?)`。使用 `NetMotion.SampleRemote(actor, delayTicks)` 获取显示位置。时钟估计以到达步和服务器步之差为起点，每次最多调整 0.25 步，保留 32 个有序样本。显示时间落在样本之间时线性插值，超出最新样本时按限速最多外推 100 毫秒，传送时重置样本和时钟。显示位置只应用于表现对象。

这组接口不指定项目的报文编码，也不会自动替换场景实体的 Transform 复制策略。若项目同时启用网络组件的 Transform 同步，应把视觉插值放在独立显示对象上，避免写回权威刚体。

## 有时限的历史命中

在服务器为射手登记本地眼位。UUID 使用十进制字符串，以保留完整的 64 位精度。蹲伏、站立等姿态由服务器更新。历史查询使用服务器核准的步号、射击方向和射程。

```luau
assert(NetMotion.TrackEye(shooterUuid, vector.create(0, standingEyeHeight, 0)))
-- 由后续固定步采集历史。在请求回调中只查询已经完成采集的步。
local sample = NetMotion.SampleHistory(approvedTick, shooterUuid, aim, rangeMetres)
if sample and sample.hit == targetUuid then
    -- 继续验证射速、队伍、存活状态和伤害。
end
-- 移除射手时调用 NetMotion.TrackEye(shooterUuid)。
```

每个固定步记录最多 32 个射手的世界眼位和 8192 个激活的非传感器盒体。读取父级变换、旋转和缩放，半尺寸跟随世界缩放，形状中心偏移采用与 `BoxCollider3DComponent` 相同的不缩放约定。盒体集合不完整时放弃该步。射线在历史旋转盒的局部空间求交，仅返回最近的阻挡实体，排除射手本身。当前场景和物理世界保持原状。

查询只覆盖最近 250 毫秒内的完整固定步。缺帧、过期、未来、未登记的射手或非法方向返回 `nil`。有效结果包含 `origin`、`distance` 和 `hit`，未命中时 `hit` 为字符串 `"0"`。该接口仅覆盖盒体，关卡若有网格、地形或其他形状参与遮挡，应另行验证这些遮挡后再结算伤害。

## 回合与私有手牌

服务器分牌时首次出现的玩家顺序决定座次。每局最多 32 人，每人最多 128 张牌，玩家编号和牌号均为正整数。发完牌后以固定步数启动回合。每位玩家的行动号从 1 开始，仅在实际出牌后递增。超时自动轮转并增加回合版本，跳过空手玩家。全部出完后 `active` 和 `deadline` 变为 0。

```luau
-- 协商前，所有参与端声明同一份字段。
assert(Net.Define(72, "hand", "field", 2048))
-- 以下在服务器建房且成员就绪后运行，p1 和 p2 为实际成员编号。
assert(NetTurn.Reset())
assert(NetTurn.Deal(p1, 31) and NetTurn.Deal(p2, 41))
assert(NetTurn.Start(turnTicks))
assert(NetTurn.PublishHand(p1, tostring(p1), 72))
assert(NetTurn.PublishHand(p2, tostring(p2), 72))

-- 在 Net.On 请求回调中使用服务器识别出的 msg.sender。
local function play(msg, command, version, card)
    local result = NetTurn.Play(msg.sender, command, version, card)
    if result == "played" then
        assert(NetTurn.PublishHand(msg.sender, tostring(msg.sender), 72))
    end
    return result
end
```

`NetTurn.View(0)` 为旁观视图，只含公开的 `version`、`active`、`deadline` 和空手牌。`View(player)` 仅附加该玩家的 `hand`。客户端无法调用服务器的读取或出牌逻辑。发布私有手牌时为每人使用不同的对象编号，字段内容是逗号分隔的版本号和牌号，底层 `Net.Publish` 按该成员限制接收者。公开回合状态另行同步，未行动者的手牌版本可早于当前回合。重开一局时替换所有玩家的私有字段或销毁旧对象。

`Play` 成功返回 `played`。最近一次成功行动的重试返回 `duplicate`，其他失败原因包括 `invalid-sequence`、`stale-version`、`out-of-turn`、`missing-card`、`closed` 和 `denied`。仅成功时进行项目结算。

## 回归

Windows Debug 构建后在仓库根运行 `ctest --test-dir build/x64-Debug -C Debug -R "^World[.]NetPrediction$" --output-on-failure`。测试从 `templates/project-example/assets/levels/Physics3DTest/entities` 读取真实实体和项目物理频率，覆盖两个渲染节拍、一次性边沿、纠偏和外推、Jolt 推箱、历史遮挡、回合越权和重复提交，以及 Luau 通过本机监听主机的请求、私有字段和切场景重置。此测试不测跨机器网络质量。

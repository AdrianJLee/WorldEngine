# 双人射击练习场

蓝方推动挡在射线前的箱子，红方从蹲姿向金色靶板射击。先让红方开一枪，观察箱子怎样挡住射线。蓝方推开箱子后，红方再开一枪，命中时保险库门和钥匙一起升起。

## 创建和启动

按[联机示例构建说明](network-examples.md#构建并验证)准备同一构建目录下的 Runtime、WorldServer 和空 Game 模块。在仓库根目录打开 PowerShell，选择尚不存在的项目目录。

~~~powershell
$build = Join-Path $PWD "build/x64-Debug"
$runtime = Join-Path $build "Runtime/Debug/Runtime.exe"
$server = Join-Path $build "Server/Debug/WorldServer.exe"
$project = Join-Path $env:USERPROFILE "WorldProjects/VaultRange"
python -B tools/network/CreateExample.py --language luau --mode range --output "$project"
$game = @("--project", $project, "--net-scene", "scenes/NetworkCoop.wlevel")
~~~

在同一台电脑的两个终端设置这些变量，分别执行 `& $runtime @game`。第一个窗口点 **Host [H]**，第二个窗口点 **Join [J]**。默认使用本机 27777 端口，座位按成员编号分配。两人准备后箱子从上方落下。

专服模式在单独终端启动 WorldServer，再启动两个 Runtime。也可以用以下玩家主机命令开房，此时只需再启动一个客户端。

~~~powershell
# 专服
& $server @game --net-host 27777 --net-max 2 --net-emulate poor

# 玩家主机
& $runtime @game --net-host 27777 --net-max 2 --net-ready --net-emulate poor

# 每个客户端
& $runtime @game --net-join 127.0.0.1 27777 --net-ready --net-emulate poor
~~~

在所有进程上去掉 `--net-emulate poor` 可对照正常链路，也可以换成 `typical`。HUD 显示当前预设和传输层 RTT，模拟器施加的额外延迟体现在射击时的 **Age** 读数里。

## 怎么玩

| 玩家 | 操作 | 预期反馈 |
| --- | --- | --- |
| 红方 Coral | 箱子停稳后点 **Fire [F]** | **Blocked** 显示眼位到箱子前表面的距离，门保持关闭 |
| 蓝方 Cobalt | 点 **Push [D]** 持续向右，按空格或点 **Stop** 停下，**Back [A]** 后退 | **Contact X** 记录首次推到箱子时蓝方角色中心的横坐标，**Crate speed** 记录该刻箱子的横向速度。箱子在摩擦力作用下滑行后停稳 |
| 红方 Coral | 箱子移出射线后再点 **Fire [F]** | **Hit** 显示到金色靶板的距离。两人同时看到门和钥匙升起 |
| 蓝方 Cobalt | 点 **Reset [R]** | 门关闭，箱子回到起始高度重新下落，双方行动序号归零 |
| 任一玩家 | 点 **Leave [L]** | 离开对局。对方回到等待界面 |

**Step** 是服务器模拟步号，**Fall** 是本轮测得的最低竖直速度。**Shot** 一行显示上一次射击的结果、距离、采样步和接收时相隔的步数。**Eye** 显示当时的世界眼位。权威端只保留最近四分之一秒的完整历史。看到 **Shot expired** 时重新开火即可，过期请求不会打开门或增加有效射击次数。

## 场景和消息

生成器保留 `templates/project-example/assets/levels/NetworkCoop/entities` 中原有的七个实体。关卡脚本读取钥匙的 `Script::CoopKey`，通过 `PlayerOne`、`PlayerTwo` 和 `Door` 操作玩家及门。开门高度由该组件的 `Lift` 决定。练习场新增的实体位于 `templates/network/range/assets/levels/NetworkCoop/entities`。

| 实体编号末三位 | 来源与用途 |
| --- | --- |
| 008 | 沿用 `templates/project-example/assets/levels/Physics3DTest/entities/960000000000000003.entity` 的静态刚体。盒体按 NetworkCoop 可见地面的位置和 12 × 1 × 8 米尺寸设置，避免重复绘制地面 |
| 009 | 沿用同目录 `960000000000000004.entity` 的动态刚体、网格、碰撞体和 4 米初始中心高度。将 Z 移到蓝方所在的推箱轨道，增加网络身份组件 |
| 010 | 金色靶板，位于门前。静态刚体与 008 同源，盒体尺寸跟随可见网格 |

蓝方的半径取自角色宽度。权威端通过 [NetMotion](network-simulation.md) 的正半径球形扫掠向动态箱体传递接触法线方向的速度。脚本读取实际位置与 `Physics.GetLinearVelocity`，角色和箱子的最终变换由网络身份组件复制。重置调用 `Physics.ResetRigidBody3D` 恢复初始姿态并清除速度。

红方固定沿世界 −Z 方向射击。通过 `TrackEye` 登记的局部眼位随角色变换缩放，落在蹲姿高度的 80%。射击请求携带最近看到的服务器步号。服务器验证身份、角色、轮次、个人行动号和时间，再用 `SampleHistory` 查询那个时刻最近的盒体。只有最近的命中实体为靶板时才开门。查询不会回写现场刚体。

| 编号 | 通道 | 内容 |
| --- | --- | --- |
| 4401 | 可靠请求 | 角色对象、轮次、个人行动号、动作和观察步号 |
| 4402 | 可靠事件，仅发给请求者 | 拒绝原因 |
| 4403 | 钥匙的公开持久字段 | 座位、轮次、确认序号和最近一次射击结果 |
| 4404 | 实时事件 | 权威步号、箱子位置与速度、接触和下落读数。旧样本可被更新的样本取代 |

## 本机回归

~~~powershell
$testArgs = @("--runtime", $runtime, "--server", $server, "--project", $project)
python -B tests/Network/PlayRange.py @testArgs
python -B tests/Network/PlayRange.py @testArgs --listen
python -B tests/Network/PlayRange.py @testArgs --packaged --emulate poor
~~~

省略 `--project` 会先生成临时项目。`--packaged` 还会分别打包各角色，移开临时源码后从包启动。测试通过隐藏窗口的实际按钮操作两个玩家，用项目重力和落差核对下落速度，检查无输入时的静止对照、接触位置与位移方向。它从两个客户端独立读取场景变换，计算眼位与有向盒的交点，核对遮挡、命中、开门、重置及越权、过期、重复请求的拒绝结果。该测试只覆盖本机回环。

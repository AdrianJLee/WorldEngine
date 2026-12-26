# 双人移动与预测示例

关卡中有蓝色的 Cobalt 和红色的 Coral 两名玩家。按住 **W** 向门移动，观察自己和另一台客户端看到的位置。松开按键后，两边应停在门前同一点。这个示例复用 NetworkCoop 的实体和镜头，钥匙只作场景装饰。

## 开始一局

在仓库根目录打开 PowerShell。使用[纯 Luau 项目的构建方式](network-examples.md#构建并验证)准备 Runtime、WorldServer 和空 Game 模块。下例假设使用 Debug 构建，项目输出目录尚不存在。

~~~powershell
$build = Join-Path $PWD "build/x64-Debug"
$runtime = Join-Path $build "Runtime/Debug/Runtime.exe"
$server = Join-Path $build "Server/Debug/WorldServer.exe"
$project = Join-Path $env:USERPROFILE "WorldProjects/Motion"
python -B tools/network/CreateExample.py --language luau --mode motion --output "$project"
$game = @("--project", $project, "--net-scene", "scenes/NetworkCoop.wlevel")
~~~

用两个终端分别运行 `& $runtime @game`，每个终端都要先设置上面的路径变量。在第一个窗口按 **H** 开房，在另一个窗口按 **J** 加入。本机监听地址为 `127.0.0.1:27777`。两端自动准备，房主直接查看权威状态，加入的玩家查看预测结果。

要在两端都看预测，先关闭上一局，然后启动专服。在另外两个终端各执行一次客户端命令。三端都用 `poor` 可以观察延迟、抖动和实时消息丢失的影响。移除弱网参数可作对照。

~~~powershell
# 专服
& $server @game --net-host 27777 --net-max 2 --net-emulate poor

# 两个客户端分别执行
& $runtime @game --net-join 127.0.0.1 27777 --net-emulate poor
~~~

| 操作 | 按键 | 屏幕按钮 |
| --- | --- | --- |
| 左右、向门、后退 | 按住 A / D / W / S，松开即停 | Left / Right / Forward / Back，单击后持续移动 |
| 停止 | 空格 | Stop |
| 保持连接，释放或重新领取席位 | — | 右上角 Not ready / Ready |
| 暂时断开、恢复原席位 | P / R | Pause link / Resume，客户端在 15 秒内恢复 |
| 退出本局 | L | Leave |

按下 WASD 会取消之前点击的持续移动。取消准备或暂时断开后，另一端可看到角色停在最后一个权威位置。重新准备或恢复连接时会优先领回原席位，领回后需要重新输入方向。如果席位换人，新玩家从该角色的关卡出生点开始。主动离开会清除恢复凭据。

## 读懂画面

- **Server** 是权威端最近一次发来的 X、Z 坐标，单位为米。**Gap** 是当前预测位置与这次快照的距离。移动时它包含消息在途期间的位移，停稳后应趋近零。
- **Seat** 显示当前角色的席位代次。**Ack** 是权威端已应用的本代输入步号。重新领座后从 0 开始等待确认，第一条输入编号为 1。**Pending** 是本地还可重演的未确认步数，即使静止也可能大于零。
- **Corrections** 只统计重演后位置改变超过 1 毫米的次数。**Peak** 是最大一次校正距离。**Remote peak lag** 是远端角色显示位置与最新快照的最大距离，包含插值延迟和有限外推的影响。三项均按当前角色代次统计。

## 看代码和验证

生成项目的 `assets/scripts/levels/NetworkCoop.luau` 通过字符串 UUID 找到场景实体。运行时只关闭两名玩家的默认 Transform 复制，避免覆盖单独计算的显示位置。移动速度为 3 米/秒，斜向输入会归一化。角色的整个网格限制在地板中间一半的宽度和深度内。门的阻挡依据这个关卡中轴对齐的门板和角色网格尺寸计算，适用于当前无旋转、无父级的场景布局。示例不进行通用刚体碰撞或玩家之间的推挤。

1. 每个项目固定步发送下一步的方向，包括零向量。请求 4201 只带对象 UUID、席位代次、相对步号以及 X、Z 方向。相对步号等于当前本地固定步减去本次领座时的本地固定步，再加 1。权威端以连接给出的发送者为准，校验所有权、代次和轴值，步号必须递增且最多领先服务端的本代席位年龄 256 步。失去输入约 250 毫秒后归零，收到离开通知就释放运动流。拒绝原因通过 4204 只发给请求者。
2. 权威端每个固定步最多积分一次。完成积分后，才把已生效的客户端步号放进快照。4202 和 4203 分别传输两名角色的水平位置与所有者信息，默认 60 Hz 模拟下每 3 步发送一次，后续快照能替代丢失的快照。
3. 客户端把 Ack 加上本次领座时的本地固定步，换算成 `NetMotion.Reconcile` 所需的本机步号，应用确认并重演较新的输入。如果确认已落在最近 256 步的历史之外，客户端以权威位置重建预测，保留本代步号的起点。客户端先按地板限界预测，门前的阻挡由权威端裁决，因此撞门时可以观察到真实校正。远端使用 `Snapshot` 和 `SampleRemote`，显示时间延后约 100 毫秒。详见[固定步与预测](network-simulation.md#固定步与预测)。

在仓库根目录运行黑盒测试。省略 `--project` 时会自动生成临时工程。`--packaged` 会发布临时的 client 和 server 包，并移开临时项目源码后再启动进程。测试默认读取项目清单的 `physics.fixed_step_hz`。指定 `--fixed-hz 30` 只修改临时副本，并用两个客户端从固定步回调测出的频率核对配置。

~~~powershell
$testArgs = @("--runtime", $runtime, "--server", $server, "--project", $project)
python -B tests/Network/PlayMotion.py @testArgs
python -B tests/Network/PlayMotion.py @testArgs --emulate poor --packaged --fixed-hz 60
python -B tests/Network/PlayMotion.py @testArgs --emulate poor --packaged --fixed-hz 30
~~~

测试启动一台专服和两个隐藏的 Runtime，通过真实按钮驱动两名玩家。它从场景读取门、地板和角色尺寸，核对贴地、门前接触、移动限界和停止后的双端位置，并检查实际校正、远端显示延迟、越权与非法输入拒绝。Coral 的 Ack 超过 256 后，测试点击 **Not ready** 和 **Ready**，核对代次更新、旧代输入被拒绝、新代确认持续推进，以及两端角色移动到同一地板边界。Cobalt 在移动中断开再恢复，核对旧输入和预测历史已清除。测试范围限于本机回环和指定的弱网预设。

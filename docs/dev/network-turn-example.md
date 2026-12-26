# 双人回合制示例 · 琥珀钥匙

两位玩家各拿到两张私有数字牌。轮到自己时，按提示选较小或较大的那张。每答对一次，琥珀钥匙就向门锁前进四分之一。四张牌全部打出后，钥匙贴上门板，跟随保险库的门一起升起。第三个窗口可以随时加入旁观。

## 创建并开局

在仓库根目录打开 PowerShell。参照[纯 Luau 项目构建说明](network-examples.md#构建并验证)准备同一构建目录的 Runtime、WorldServer 和空 Game 模块。下例使用 Debug 构建，项目输出目录须尚不存在。

~~~powershell
$build = Join-Path $PWD "build/x64-Debug"
$runtime = Join-Path $build "Runtime/Debug/Runtime.exe"
$server = Join-Path $build "Server/Debug/WorldServer.exe"
$project = Join-Path $env:USERPROFILE "WorldProjects/AmberTurn"
python -B tools/network/CreateExample.py --language luau --mode turn --output "$project"
$game = @("--project", $project, "--net-scene", "scenes/NetworkCoop.wlevel")
~~~

用两个终端分别执行 `& $runtime @game`。在第一个窗口点击 **Host local**，在第二个窗口点击 **Join local**。每个终端都需先设置上面的路径变量。连接后自动准备，房主也通过同一组牌面按钮提交行动。

若要改用专服，先关闭上一局，再在一个终端启动 WorldServer。在另外两个终端分别执行客户端命令。发牌后再开一个客户端即可旁观。也可以用下方的玩家主机命令替代专服，此时房主占一个玩家席位。

~~~powershell
# 专服
& $server @game --net-host 27777 --net-max 3 --net-emulate poor

# 玩家主机，与专服二选一
& $runtime @game --net-host 27777 --net-max 3 --net-ready --net-emulate poor

# 其他玩家和旁观者
& $runtime @game --net-join 127.0.0.1 27777 --net-ready --net-emulate poor
~~~

移除所有进程的 `--net-emulate poor` 可对照正常网络，也可改用 `typical`。面板显示本机预设和传输层 RTT。模拟延迟作用于出站消息，RTT 读数不含这部分延迟。

## 玩一局

1. 成员编号最小的两人分别坐在蓝色 **Cobalt** 和红色 **Coral** 席位。两人准备好后，第一手由 Cobalt 先出。**Deal** 是牌局编号，**Turn** 是当前回合版本，**Locks** 是开锁进度。
2. 轮到自己时，奇数回合选择较小的数字，偶数回合选择较大的数字。点击对应的 **Play** 按钮。选错会收到提示，仍可在当回合再次选择。只剩一张牌时直接打出即可。
3. 每回合有 15 秒。以权威端收到行动的时刻为准。超时不扣牌，轮到下一名仍有牌的玩家。未轮到自己时仍能看到手牌，旁观者只看到公共进度。
4. 看到 **Vault open!** 即表示两人合作成功。任一玩家可以通过右上角的 **Not ready** 结束当前牌局，再按 **Ready** 重新发牌。玩家离开导致席位变化时，剩余成员按编号重新入座并开始新局。

## 网络与场景

生成项目的 `assets/scripts/levels/NetworkCoop.luau` 使用 [NetTurn](network-simulation.md#回合与私有手牌) 驱动回合。固定步长来自项目。服务器在每局开始后随机生成四张不同的八位数字牌。示例仅演示手牌可见性和行动裁决，玩家主机持有整副牌的权威状态。

| 编号 | 用途 | 接收范围 |
| --- | --- | --- |
| 4301 | 牌局编号、个人行动号、回合版本、所选牌号 | 可靠请求，只有权威端接收。发送者由连接确定 |
| 4302 | 成功、超时、重复、越权、牌号或顺序错误等结果 | 仅提交者 |
| 4303 | 牌局编号、回合版本、当前玩家、剩余秒数、两名玩家编号、开锁进度 | 钥匙上的公开持久字段，迟加入可见 |
| 4304 | 手牌版本和仍持有的牌号 | 每个角色使用各自的对象编号，`NetTurn.PublishHand` 只发给持有者 |

个人行动号从 1 开始，成功才递增。超时或队友出牌后，自己的手牌版本可能落后于公共回合版本。出牌时应提交最新的公共版本。重试同一次行动得到 `duplicate`，只有 `played` 触发钥匙移动。门锁位置取自钥匙、门板的实际厚度和门板中心，开门高度读取钥匙上 `Script::CoopKey.Lift` 的米数。位置由关卡原有的网络身份组件复制。

## 本机回归

~~~powershell
$testArgs = @("--runtime", $runtime, "--server", $server, "--project", $project)
python -B tests/Network/PlayTurn.py @testArgs
python -B tests/Network/PlayTurn.py @testArgs --packaged --emulate poor
python -B tests/Network/PlayTurn.py @testArgs --listen
~~~

省略 `--project` 会自动生成临时项目。`--packaged` 分别发布各角色的包，移开临时项目源码，再从包内启动。测试默认启动专服和三个隐藏的 Runtime，`--listen` 改由其中一名玩家开房。测试等待真实超时，检查两手牌保持不变，再通过控制通道提交过期、越权、非法和重复行动。它点击真实按钮完成四次出牌，核对各端的私有字段收包对象、画面文字、钥匙位置、门板升幅和最终胜利状态。测试范围限于本机回环。

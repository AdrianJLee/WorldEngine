# 在 NetworkCoop 大厅开局

纯 Luau 版 [NetworkCoop](network-examples.md) 支持两条入局路径。和朋友玩时可以共享八位房码，由创建房间的玩家主持对局。选择 **Find match** 时，大厅会向已登记的 WorldServer 申请席位。两条路径都使用同一个保险库关卡。

## 在本机进入大厅

准备 Windows 版 Runtime 和 Python 3.10 或以上版本。在引擎根目录用 PowerShell 创建一份独立项目，避免修改模板。下面使用默认的 Debug 构建目录。

```powershell
$project = Join-Path $env:USERPROFILE "WorldProjects/Vault-Lobby"
python -B tools/network/CreateExample.py --language luau --output "$project"
```

在该项目的 `project.we.yaml` 旁新建 `network.services.json`，保存为 UTF-8。以下明文配置只用于本机回环联调。远程服务请按[命名服务策略](network-services.md)配置 HTTPS。

```json
{
  "services": {
    "online": {
      "protocol": "http",
      "host": "127.0.0.1",
      "port": 8080,
      "allowInsecure": true,
      "timeoutMs": 2500
    }
  }
}
```

在独立终端中启动 [WorldOnline](../../Services/Online/README.md)。只用房码开局时无需登记专服。

```powershell
python -I -B Services/Online/WorldOnline.py --host 127.0.0.1 --port 8080
```

在另外两个终端分别运行下面的命令。两个玩家都应使用同一个项目版本。

```powershell
$project = Join-Path $env:USERPROFILE "WorldProjects/Vault-Lobby"
& .\build\x64-Debug\Runtime\Debug\Runtime.exe --project "$project" --net-scene scenes/NetworkCoop.wlevel
```

进入关卡后默认离线。点击 **Online lobby** 可以预览登录页，点击 **Play as guest** 才会向服务申请游客身份。每个窗口各登录一次。开发版和房主包均可选择 **Host local** 或 **Join local**。客户端包标有 **Client build**，可以加入、输入房码或匹配，不能主持房间。通过 `--net-host`、`--net-join`、`--net-host-room` 或 `--net-join-room` 启动的对局继续使用命令行指定的连接。

### 从三个发行包一键试用

在[发布](network-publishing.md)之前将上面的本机服务配置放进项目。把三个角色分别发布到同一父目录下的 `host`、`client`、`server`。从引擎根目录执行以下命令。使用此方式时，先退出手动启动的示例服务，以免占用同一端口。

~~~powershell
python -B tools/network/PlayLocal.py --packages E:/Games/Vault-Release --lobby Services/Online/WorldOnline.py
~~~

启动器只接受三个角色使用同一个 `127.0.0.1` HTTP 服务的项目。它生成本次运行专用的登记密钥，仅传给 WorldOnline 和 WorldServer。专服登记成功后打开两个离线窗口。可按下文尝试房码或匹配。关闭任一游戏窗口会回收本次启动的游戏和服务进程。追加 `--check` 可以隐藏启动，验证服务登记和两端离线就绪后退出，不代替下方实际入局回归。

## 用房码和朋友玩

1. 房主选 **Create room**，把 **Room** 旁的八位房码告知另一名玩家。示例创建公开双人房，房码用于查找房间，不能代替私密邀请。
2. 另一名玩家选 **Enter code**，在屏幕键盘上依次选择八个字符。输错时用 **Delete** 回退，再点 **Join room**。房间不存在或已满时可以留在输入页修改。
3. 两边会看到 **Host** 和 **Guest**，本人标有 **(you)**。各自点 **Ready**。点 **Unready** 可取消准备。两人准备后房主点 **Start game**，另一方自动连接。
4. 任意一方点 **Take key**。只有拿到钥匙的一方能用 **Open door** 升起门，另一方会看到拒绝提示。点 **Leave game** 结束本局并返回大厅。开局前可点 **Leave room**。回到大厅后选 **Back to local** 返回离线界面。

开始指令经 `Online.Signal` 发送。接收端核对房主身份、房码与双方准备状态。随后房主调用 `Net:HostRoom`，另一方调用 `Net:JoinRoom`。从此脚本停止轮询，避免取走[引擎的房间信令](network-signaling.md)。玩家主机退出时本局结束，其他队员需要重新建房或加入。

## 匹配专服

**暂时断线时**，仍持有凭据的玩家可以点 **Reconnect**。权威端为原玩家保留 15 秒席位。恢复成功后，原玩家继续持有尚未使用的钥匙。选择 **Leave game** 或超过保留时间后，需要重新入局。服务重启后维持的冻结直连对局不能通过旧凭据重新进入。

向 WorldOnline 和 WorldServer 两个受信进程注入相同的 `WLD_ONLINE_SERVER_KEY`，再启动它们。已启动的无密钥大厅需要重启，玩家需要重新登录。密钥由服务环境提供，具体要求见[专服自动登记](../../Services/Online/README.md#用-worldserver-自动登记)。不要将它写入项目或传给玩家进程。

```powershell
$project = Join-Path $env:USERPROFILE "WorldProjects/Vault-Lobby"
& .\build\x64-Debug\Server\Debug\WorldServer.exe --project "$project" --net-scene scenes/NetworkCoop.wlevel --net-host 27777 --net-bind 127.0.0.1 --net-max 2 --net-version 1
```

两个玩家在登录后分别选择 **Find match**。示例按单人排队，使用默认地区和模式，要求实例容量至少为 2。没有兼容席位时可点 **Cancel match** 取消，或点 **Leave queue** 退出。取得席位后会自动调用 `Net:JoinTicket`，使用服务返回的 IPv4 地址和一次性票据进入对局。已进入连接阶段时可点 **Leave game** 退出。匹配仅分配席位，不会重置已运行的关卡。再玩一次完整的保险库示例时请使用新启动的专服。

若登录失败，先确认服务可达并重试。更改项目的服务配置后需重启 Runtime。退出请求未能送达时，优先点 **Retry leave**。选择直接返回本地会丢弃本机游客身份，服务端的残留席位可能要等到超时才释放。

## 自动验证

以下命令会在临时项目副本中启动两个隐藏的 Runtime、一个独立 WorldOnline 和一个 WorldServer。无需预先启动服务或设置密钥。

```powershell
python -B tests/Network/PlayLobby.py --runtime build/x64-Debug/Runtime/Debug/Runtime.exe --server build/x64-Debug/Server/Debug/WorldServer.exe
```

追加 `--packaged` 可在实际发行目录中测试，并检查客户端无法建房，房主仍能主持。测试从离线界面点击实际按钮，核对登录失败后重试、输入纠错、成员和准备状态、房间信令、退出恢复、取消后席位回收及两个独立身份的专服准入。两种模式都通过场景查询检查钥匙移动、非持有者开门被拒、门升高和背包清空。测试范围为本机回环。

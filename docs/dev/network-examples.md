# 双人合作示例 NetworkCoop

两个玩家同时领取琥珀色钥匙。服务器只发一把钥匙，持有者可以打开保险库。第三名玩家可以进房旁观，加入时能看见门的最终位置。示例固定两个玩家的站位，便于观察同时领取、距离检查和私有背包。

## 创建项目

在 Windows 的引擎源码根目录运行 PowerShell。准备好 [构建环境](build.md)、仓库子模块和 Python 3。选一个语言模式，输出目录必须尚不存在。

```powershell
$language = "cpp"  # cpp、mixed 或 luau
$project = Join-Path $env:USERPROFILE "WorldProjects/Vault-$language"
python -B tools/network/CreateExample.py --language $language --output "$project"
```

| 模式 | 权威端 | 客户端 | 发布模块 |
| --- | --- | --- | --- |
| `cpp` | `src/Systems/VaultAuthority.h` | `src/GameProject.cpp` 订阅 `assets/ui/Vault.wui` 的按钮事件 | `native` |
| `mixed` | 同一份 C++ 裁决 | `assets/scripts/levels/NetworkCoop.luau` 发送请求并显示结果 | `native` |
| `luau` | `assets/scripts/levels/NetworkCoop.luau` | 同一关卡脚本绘制界面 | `skeleton` |

生成器复制 `templates/project-example/assets` 内的真实关卡和实体，保留原 UUID，并检查钥匙引用的门和两个玩家。三种项目的入口都是 `assets/scenes/NetworkCoop.wlevel`。纯 C++ 项目不带 Luau 脚本，混合项目的专服跳过客户端脚本逻辑。项目里的 `.we/engine-root.txt` 记录当前引擎目录，移动引擎后需更新。

## 构建并验证

沿用上面的变量。每种模式使用独立构建目录。原生模块随 `WorldServer` 一同暂存，发布工具会检查项目来源和源文件时间。纯 Luau 版使用引擎的空 Game 模块。

```powershell
$build = Join-Path $PWD "build/vault-$language"
$module = if ($language -eq "luau") { "skeleton" } else { "native" }
$gameSource = if ($module -eq "native") { $project.Replace('\', '/') } else { "" }
cmake -S . -B "$build" -G "Visual Studio 18 2026" -A x64 -DCMAKE_BUILD_TYPE=Debug `
    "-DWLD_GAME_PROJECT_DIR:PATH=$gameSource"
cmake --build "$build" --config Debug --target Runtime WorldServer
$runtime = Join-Path $build "Runtime/Debug/Runtime.exe"
$server = Join-Path $build "Server/Debug/WorldServer.exe"
$testArgs = @("--runtime", $runtime, "--server", $server, "--project", $project, "--packaged", "--module", $module)
python -B tests/Network/RunMultiplayer.py @testArgs
python -B tests/Network/RunMultiplayer.py @testArgs --dedicated
```

第一条测试使用玩家主机，第二条使用独立专服。测试会启动真实进程，经控制通道同时提交领取请求，检查两端的钥匙高度从 1 m 降至 −10 m，拒绝重复请求和非持有者开门，确认门只从 1.5 m 升至 4.7 m 一次。只有赢家应收到背包中的 `key` 和消耗后的 `empty`，后来加入的玩家应看见已经升起的门。日志目录由测试开头的 `Artifacts` 行给出。

## 在本机玩一局

以下命令发布玩家主机、客户端和专服。三个输出目录都应是新目录。重新发布时为 `$releaseRoot` 选择新路径。

```powershell
$releaseRoot = Join-Path $build "packages"
foreach ($role in "host", "client", "server") {
    python -B tools/network/PackageRole.py --project "$project" --role $role --module $module `
        --runtime "$runtime" --server "$server" --output "$releaseRoot/$role"
}
```

分别在两个终端中进入对应包目录并执行下列命令。默认只在本机回环地址监听，两个进程都传入相同的关卡参数。

```powershell
# host 目录
.\Runtime.exe --project . --net-scene scenes/NetworkCoop.wlevel --net-host 27777 --net-ready
```

```powershell
# client 目录
.\Runtime.exe --project . --net-scene scenes/NetworkCoop.wlevel --net-join 127.0.0.1 27777 --net-ready
```

要改用专服，先退出玩家主机和客户端。在 `server` 目录运行下面的命令，再从 `client` 目录启动两个客户端。专服不占玩家位置。

```powershell
.\WorldServer.exe --project . --net-scene scenes/NetworkCoop.wlevel --net-host 27777
```

两名玩家分别点击 **Take key**。赢家看到背包变为 `key`，另一人收到拒绝原因。赢家点击 **Open door**，两边都能看到门升起。要测试拒绝路径，可在编辑器里选中钥匙，将 `Capacity` 设为 0，或把 `Radius` 减到 1 m，保存并重新发布，再开始新一局。默认两名玩家距钥匙约 1.32 m。

## 修改玩法

原生版与混合版的 C++ 类型为 `World::CoopKeyComponent`，实体文件按 Schema 模块名保存为 `Game::CoopKeyComponent`。组件暴露门、两名玩家的 UUID、领取距离、门的升程和背包容量。纯脚本版对应 `Script::CoopKey`。位置同步使用关卡中各实体的 `NetworkIdentityComponent`。名称只用于显示，裁决按请求的对象 UUID、会话分配的玩家 ID 和组件引用查找实体。

| ID | 规则 | 方向与内容 | 上限 |
| --- | --- | --- | --- |
| 4101 | `Vault.Action` | 玩家向权威端请求 `take` 或 `open`，对象为钥匙 UUID | 16 字节 |
| 4102 | `Vault.Result` | 权威端单独回复发起者 | 64 字节 |
| 4103 | `Vault.State` | 全体可见的持久状态，值为 `taken:<玩家 ID>` 或 `open` | 32 字节 |
| 4104 | `Vault.Inventory` | 仅赢家可见的背包字段，值为 `key` 或 `empty` | 16 字节 |

原生版和混合版的协议在项目根目录 `network.protocol.json` 中声明。纯脚本版通过 `Net:Define` 声明，切勿同时用两种方式注册同一编号。混合版的 Luau 只订阅 4102–4104，4101 由 Game.dll 在场景启动时绑定、停止时解绑。Luau 侧对象 UUID 使用十进制字符串，避免转成浮点数损失精度。

修改 C++ 后重新构建 `WorldServer` 并重新发布关联角色。若发布工具提示模块来源不匹配，请检查 `Server/Debug/Game.source` 与 `WLD_GAME_PROJECT_DIR` 的值。使用独立项目构建生成的 Game.dll 不会自动更新专服暂存目录。

# 双人合作示例 NetworkCoop

两个玩家同时领取琥珀色钥匙。服务器只发一把钥匙，持有者可以打开保险库。第三名玩家可以进房旁观，加入时能看见门的最终位置。示例固定两个玩家的站位，便于观察同时领取、距离检查和私有背包。

## 创建项目

可以从编辑器的[新建项目向导](network-wizard.md)选择联机密室或联机颜色同步，也可以在 Windows 的引擎源码根目录运行 PowerShell。使用命令行时准备好[构建环境](build.md)、仓库子模块和 Python 3.10 或更新版本。以下两组创建命令任选一组，输出目录必须尚不存在。

**普通密室**支持三种语言模式。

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

**联机颜色同步（Luau）**对应向导模板 `network-luau-fields`。它在普通 Luau 密室上增加门的颜色反馈，发布模块仍为 `skeleton`。`--bound-fields` 只可用于 `--language luau --mode vault`。

```powershell
$language = "luau"
$project = Join-Path $env:USERPROFILE "WorldProjects/Vault-fields"
python -B tools/network/CreateExample.py --language $language --mode vault --bound-fields --output "$project"
```

生成器复制 `templates/project-example/assets` 内的关卡和实体，保留原 UUID，并检查钥匙引用的门和两个玩家。项目入口都是 `assets/scenes/NetworkCoop.wlevel`。纯 C++ 项目不带 Luau 脚本，混合项目的专服跳过客户端脚本逻辑。项目里的 `.we/engine-root.txt` 记录当前引擎目录，移动引擎后需更新。

## 观察自动同步的颜色

已有同一构建的 Editor、Runtime 和 WorldServer 时，可以直接打开颜色同步项目，按[联机播放快速入门](../user/network-quickstart.md)启动房主和一个客户端，开启自动准备。也可按下文构建和打包后，从终端启动两端。

1. 在客户端点击 **Take key**。钥匙消失，两端的门由关卡原色变为琥珀色。让房主尝试 **Open door**，门应保持关闭和琥珀色。
2. 让拿到钥匙的客户端点击 **Open door**。两端的门升起并变绿。此时再加入一个客户端，检查门已升起且为绿色。
3. 在远程客户端日志里查找 `[Vault] replica door RGB`。领取后读数约为 `1, 0.58, 0.08`，开门后约为 `0.10, 0.96, 0.38`。若启动前开启了录制，可在停止后用[诊断页](network-diagnostics.md)筛选字段 `4180` 和门的 UUID `996000000000000004`。录制只显示流量，具体颜色从客户端组件读回。

项目根目录的 [network.protocol.json](../../templates/network/bound/network.protocol.json) 将 `Vault.Tint` 绑定到 `World::MeshRendererComponent.Color`（`vec4`，16 字节）。生成器把 [DoorTint.luau](../../templates/network/bound/DoorTint.luau) 追加到 `assets/scripts/levels/NetworkCoop.luau` 末尾。修改生成后的关卡脚本即可调整颜色。权威端只修改门的 `mesh.Color`，客户端在通知中直接读取组件。绑定适用于所有匹配的网络实体，因此脚本还会核对钥匙组件引用的门。

在 **运行 → 联机播放 → 协议** 中可查看 4180 的 **自动同步字段**。示例的门没有玩家所有者（`Owner = 0`），请保持 **仅所有者** 关闭。脚本还通过 `Net:SetMessagePolicy(action, 12, 1024, 2)` 为 4101 配置每秒 12 条、1024 B/s 和高入队优先级。详见[消息策略与字段类型](network-protocol.md)。

## 构建并验证

沿用上面的变量。若从向导创建，先将 `$project` 设为项目根目录的绝对路径，将 `$language` 设为对应的语言模式。原生模块随 `WorldServer` 一同暂存，发布工具会检查项目来源和源文件时间。两个 Luau 版本均使用引擎的空 Game 模块，可共用同一构建。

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

上述测试检查领取和开门流程。门的颜色按前文步骤单独核对。要验证脚本组件的字段读写，可在 Luau 的骨架构建上运行下列专项测试。它在独立的临时项目中用 C++ 注解、协议文件和 Luau 接口分别绑定 `Script::CoopKey` 的 `Radius`、`Lift` 和 `Capacity`，由权威端修改，再从客户端回调读取三个值。

```powershell
python -B tests/Network/BoundFields.py --runtime "$runtime" --server "$server"
```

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
| 4103 | `Vault.State` | 全体可见的持久状态，值为 `taken:<玩家 ID>`、`available` 或 `open` | 32 字节 |
| 4104 | `Vault.Inventory` | 仅赢家可见的背包字段，值为 `key` 或 `empty` | 16 字节 |
| 4180 | `Vault.Tint` | 仅颜色同步模板，自动同步相关实体的渲染颜色 | 16 字节 |

原生版和混合版在项目根目录 `network.protocol.json` 中声明 4101–4104。两个 Luau 版本通过 `Net:Define` 声明这四条规则。颜色同步版仅将 4180 放在协议文件中，切勿再用脚本声明它。混合版的 Luau 只订阅 4102–4104，4101 由 Game.dll 在场景启动时绑定、停止时解绑。Luau 侧对象 UUID 使用十进制字符串，避免转成浮点数损失精度。用代码绑定其他属性可参考[网络接口](network-api.md)。

修改 C++ 后重新构建 `WorldServer` 并重新发布关联角色。若发布工具提示模块来源不匹配，请检查 `Server/Debug/Game.source` 与 `WLD_GAME_PROJECT_DIR` 的值。使用独立项目构建生成的 Game.dll 不会自动更新专服暂存目录。

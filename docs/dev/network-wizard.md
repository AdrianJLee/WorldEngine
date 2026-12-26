# 用新建项目向导创建 NetworkCoop

打开编辑器，选择 **文件 → 新建项目**，也可以从启动器选择 **新建项目**。填写项目名称和已有的父目录，选择联机模板，再单击 **创建**。向导会显示最终路径。目标目录可以不存在，也可以是空目录。

| 向导模板 | 玩法 | 语言和模式 | 模板 ID |
| --- | --- | --- | --- |
| 联机密室（Luau） | 两名玩家争抢一把钥匙，持有者可以打开保险库 | `luau vault` | `network-luau-vault` |
| 联机运动（Luau） | [角色移动、预测与校正](network-motion-example.md) | `luau motion` | `network-luau-motion` |
| 联机回合（Luau） | [轮流出牌，移动钥匙](network-turn-example.md) | `luau turn` | `network-luau-turn` |
| 联机推箱靶场（Luau） | 一名玩家推动掩体，另一名玩家瞄准射击 | `luau range` | `network-luau-range` |
| 联机密室（C++） | C++ 控制钥匙归属、开门和界面 | `cpp vault` | `network-cpp-vault` |
| 联机密室（混合） | C++ 裁定钥匙归属，Luau 控制客户端界面 | `mixed vault` | `network-mixed-vault` |
| 联机颜色同步（Luau） | 拿到钥匙时保险库门变成琥珀色，开门后变成绿色，两端自动同步门的颜色 | `luau vault --bound-fields` | `network-luau-fields` |

## 打开和运行

创建成功后选择 **打开项目**。七种项目都从 `assets/scenes/NetworkCoop.wlevel` 启动。场景里的实体文件位于 `assets/levels/NetworkCoop/entities/`。向导保留实体的 UUID 和引用，并按项目名生成 `project.we.yaml` 中的项目 ID。

- **Luau** 项目的关卡逻辑位于 `assets/scripts/levels/NetworkCoop.luau`，无需编译项目 C++。用同一次构建的 Editor、Runtime 和 WorldServer，按[联机播放快速入门](../user/network-quickstart.md)启动本地对局。
- **C++ 和混合** 项目会生成项目 C++ 源码与协议文件。向导不编译项目。运行前按[双人合作示例](network-examples.md)的构建步骤将 `WLD_GAME_PROJECT_DIR` 指向新项目，构建匹配的游戏模块和宿主。纯 C++ 版本使用 `assets/ui/Vault.wui`，并关闭脚本热重载和 Luau 存根生成。

## 查看门的颜色同步

选择 **联机颜色同步（Luau）** 创建项目。打开 **运行 → 联机播放 → 协议**，选中 `Vault.Tint`（编号 `4180`）。**自动同步字段** 应为 `World::MeshRendererComponent.Color`（`vec4`，16 字节），**仅所有者** 关闭，所有与该实体相关的玩家都能收到更新。

回到 **会话** 页，启动双人对局。如果未开启自动准备，两名玩家分别点击 **Ready**。一名玩家点击 **Take key**，两端的保险库门都会变成琥珀色。持有钥匙的玩家再点击 **Open door**，门会升起并变成绿色。

项目根目录的 `network.protocol.json` 保存字段绑定。`assets/scripts/levels/NetworkCoop.luau` 末尾的 `DoorTint` 系统展示了权威端如何改变门的颜色。

## 生成器与故障排查

向导使用构建 Editor 时由 CMake 找到的 Python 3.10 或更高版本，以及当前引擎根目录下的 `tools/network/CreateExample.py`。联机按钮灰显时，悬停即可看到原因。缺少解释器时请安装 Python，重新配置并构建 Editor。缺少生成器时请恢复引擎目录中的脚本。项目内的同名脚本和模板清单无法改写生成器路径。

向导只在点击 **创建** 后运行生成器。在目标旁的临时目录中生成关卡和项目文件，校验清单并补齐启动入口后，再将项目移至目标目录。若生成失败，请检查向导显示的错误和目标磁盘的写入权限。非空目录不会被覆盖。

## 自动化回归

在引擎仓库根目录运行以下命令。将路径换成本次构建的 Editor。

```powershell
python -B tests/Network/EditorTemplates.py --editor build/x64-Debug/Editor/Debug/Editor.exe --language zh-CN
```

脚本使用临时项目，通过菜单和向导按钮创建七种项目，再分别启动独立的隐藏编辑器，检查启动关卡、实体位置、缩放和同步频率。颜色同步模板还会检查落盘的协议和关卡脚本，并在重新打开项目后核对协议面板中的字段绑定和可见范围。控制通道记录、界面截图、清单与读回数据保存在输出行列出的 `build/editor-templates-*` 目录。脚本不会编译原生游戏模块或启动对局。对未配置 Python 的 Editor 构建，可追加 `--expect-unavailable` 检查联机模板禁用提示和普通模板的可用性。

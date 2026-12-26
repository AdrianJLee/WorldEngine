# 从编辑器发布联机游戏

在 Windows x64 编辑器打开项目，选择 **运行 → 联机播放 → 发布**。每次生成一个可单独分发的角色目录。发布使用已保存的项目启动关卡，切换编辑器中打开的关卡不会改变它。

## 准备构建

- 在项目目录外安装 Python 3.10 或更新版本。配置 CMake 时，编辑器记录找到的解释器绝对路径。更换解释器后需要重新配置并构建编辑器。
- 使用同一构建目录和配置构建 Editor、WorldServer 和 Runtime。专服包只需 WorldServer 和配套的库。所有角色都由 WorldServer 烘焙。发布页显示实际读取的 `Server/<配置>/bin/Game.dll`。
- 纯脚本项目选择 **引擎骨架**，使用未设置 `WLD_GAME_PROJECT_DIR` 的构建。C++ 或混合项目选择 **项目 C++**，将 `WLD_GAME_PROJECT_DIR` 指向当前项目的绝对路径后构建。引擎依据 WorldServer 旁的 `Game.source` 校验来源。修改项目 C++ 源码后需要重新构建。详见[联机示例的构建步骤](network-examples.md)。

配置阶段只更新 `Game.requested`。成功构建并复制模块后，`Game.source` 第一行记录来源，第二行记录 DLL 的 SHA-256。仅重新配置、构建中断、手工替换 DLL 或发布过程中 DLL 改变，都会使不匹配的模块无法发布。请重新构建 WorldServer，再重试。

发行后的 Runtime 和 WorldServer 只使用各自可执行文件旁的项目和 `bin/Game.dll`。可从其他工作目录直接启动。传入 `--project` 时必须指向同一个发行目录，不能用开发版运行器加载另一份发行包。

## 发布和检查

1. 保存资产、协议和服务设置，停止播放、模拟和联机会话。项目清单的 `content_root` 应为项目内的 `assets`，启动关卡应为 `scenes/<名称>.wlevel`。
2. 更改 C++ 或 Luau 的 `@net` 声明后，点击 **生成协议**。工具会核对磁盘上的规则、声明和退役编号，按需更新项目根目录的 `network.generated.json`。没有声明或退役记录的项目可能只显示检查通过。生成协议不会编译 C++。
3. 选择发行角色和游戏模块，点击 **发布**。操作期间可以切换页签，发布和生成按钮会暂时禁用。请等到发布完成再退出编辑器。
4. 成功后，点击 **复制路径** 获取完整目录。每次发布写入独立的 `local/network-publish/<角色>-<时间戳>-<进程号>/`，重复发布会保留旧包。面板从 `network.files.json` 读取文件、归档条目和脚本数量。文件数不含清单自身，归档条目含脚本和索引。

| 角色 | 入口 | 除共享内容外可包含的标记 |
| --- | --- | --- |
| 客户端 | `Runtime.exe` | `client` |
| 房主 | `Runtime.exe` | `client`、`host`、`authority` |
| 独立服务器 | `WorldServer.exe` | `authority`、`server`、`dedicated`、`server-only` |

标记可以是目录名或用点分隔的文件名段。例如 `scripts/lib/score.authority.luau` 只进入房主和专服包。未标记的白名单资产会共享。同一条路径上的多个限制同时生效。请单独复核共享内容和原生模块，切勿将密钥、票据或服务端凭据写入项目资产、脚本、服务配置或 DLL。

发布页调用引擎自带的 [CompileProtocol.py](../../tools/network/CompileProtocol.py) 和 [PackageRole.py](../../tools/network/PackageRole.py)。后者复核协议生成物、模块来源和运行库匹配情况，读取 WPAK 目录和每个条目的校验值，检查脚本字节码与索引，并生成含 SHA-256 的文件清单。整包分发时须保留 `network.wpak`、外部关卡与实体、索引和 `bin/`。内容校验可以发现文件损坏或版本混用，不提供发行者签名。

若协议检查失败，先在 **协议** 页复查编号和名称冲突，保存并重新生成。若模块来源不符，检查当前构建的 `Game.source` 与所选模块。若打包失败，检查启动关卡、资产链接、磁盘空间和同配置的构建产物。需要详细诊断时，可按[示例中的命令行流程](network-examples.md)向全新目录发布。不要分发临时目录或清单核验失败的输出。

## 回归验证

从引擎根目录运行下面的命令，替换为实际的引擎骨架构建路径。

~~~powershell
python -B tests/Network/EditorPublish.py --editor build/x64-Debug/Editor/Debug/Editor.exe --language zh-CN
~~~

脚本在示例项目副本中通过隐藏编辑器点击控件，检查错误模块和过期协议的拒绝、协议生成、三种角色的文件与归档、重复发布及旧包独立加载。运行时会打印截图、无障碍树、清单和专服日志的保存位置。联机启动参数和部署要求见[联机部署、诊断与回退](network-operations.md)。

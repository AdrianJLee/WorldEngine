# 联机部署、诊断与回退

## 选择启动路径

| 场景 | 进程及入口 | 注意事项 |
| --- | --- | --- |
| 单机 | Runtime，无网络参数 | 项目不主动调用联网 API 时，不会创建游戏监听端口。 |
| 本机、局域网 | Runtime 房主和客户端 | 默认绑定 127.0.0.1，局域网需显式指定监听地址。UDP 39621 用于发现，加入用 IPv4 和游戏协商端口。 |
| 好友房 | WorldOnline、房主 Runtime、其他 Runtime | 大厅验证同房身份并传递协商数据。房主无需对外开放 TCP 游戏监听。 |
| 独立服务器 | Windows x64 WorldServer 和 Runtime | 服务端固定步运行。可直接加入，也可以登记到 WorldOnline 后使用一次性票据。 |
| 强制中继 | 增加 WorldRelay | 两端启用 `--net-relay`，由进程环境提供 TURN 节点和当局凭据。 |

对公网部署优先使用经 TLS 保护的大厅协商，使用项目自己的账号策略与受限中继。直连模式的 TCP 协商不提供独立的对端身份验证。开发控制端口仅用于本机测试。不要将测试环境的回环参数、短期令牌或明文调试端点带入发行配置。

## 组装和检查

1. 按[锁定依赖](../../vendor/NetworkDependencies.md)准备子模块。构建引擎、Runtime 与 WorldServer。专服只支持 Windows x64。大厅是单独的 Python 服务，Relay 用独立 CMake 工程构建。两者均提供 Linux 容器构建文件。
2. 按[示例项目说明](network-examples.md)用 `tools/network/PackageRole.py` 分别生成 `host`、`client` 和 `server` 目录。发布目录必须是新路径。脚本项目使用 skeleton，原生和混合项目使用 native。
3. 检查每个目录的 `network.files.json`。当前发行格式使用 `network.wpak` 保存脚本字节码、声明和协议索引，并保留关卡入口和实体文件。不要单独替换 DLL、索引或清单。完整性校验用于发现混用及损坏，不提供签名认证。
4. 单独复查原生模块和未标记内容。按角色隔离服务端实现和私有资产。客户端角色不能开房。不要把注册密钥写进可分发的 Game.dll、脚本、服务描述或场景。
5. 使用纯脚本示例的三个角色包时，在 Python 3.10+ 环境运行 `python tools/network/PlayLocal.py --packages <三个目录的父目录>`。加 `--dedicated` 运行专服加两个客户端。加 `--check` 可做隐藏启动、连接和退出检查。脚本只管理自己创建的进程。

## 部署服务

[WorldOnline 服务手册](../../Services/Online/README.md)给出身份、邀请、房间、匹配、专服租约和容器命令。[房间协商](network-signaling.md)给出无 TCP 监听的好友连接示例。[WorldRelay 手册](../../Services/Relay/README.md)给出节点外部地址、配额、有效期、排空和健康检查。

- 专服选择 `--net-host 27777 --net-max 32 --net-scene scenes/NetworkCoop.wlevel`。按实际网络配置 `--net-bind`。仅在需要大厅准入时注入 `WLD_ONLINE_SERVER_KEY`，并配置命名服务 `online`。若监听通配地址，另用 `WLD_ONLINE_SERVER_ADDRESS` 指定客户端可达的 IPv4。注册完成前不要把实例标为可用。
- 玩家按匹配结果调用 `JoinTicket`。受控测试也可以通过 `WE_NET_ADMISSION` 为单次进程提供票据。状态文件中的服务器成员映射只给受信运维人员读取。
- TURN 设置为 `WE_TURN_HOST`、`WE_TURN_PORT`、`WE_TURN_USER`、`WE_TURN_PASSWORD`。强制中继时，一条双端连接至少需要两个分配。容量必须覆盖房主的每条连接、其他成员和重新连接的余量。共享凭据只用于同一房间。节点到期会结束现有分配。
- WorldRelay 的私有控制管道可增发短期授权。当前由部署方将凭据注入两端，WorldOnline 尚未按房自动领用、换发或在离房时撤销授权。按预期局长核对有效期，避免使用长期共享密码。
- `--net-status <路径>` 写诊断 JSON，`--net-drain <路径>` 和 `--net-stop <路径>` 指定不同的标记文件。启动前使用全新目录，创建排空标记后确认 `draining` 为真，等待已准入玩家退出，再创建停止标记。进程退出后检查端口已释放。

## 升级和故障处理

保留上一套完整版本和对应的协议文件。先启动仅接收测试流量的新实例，检查[版本兼容与拒绝](network-upgrade.md)、准备、拾取、迟加入和重连，再排空旧实例。要回退时排空新实例，用完整旧目录重启并重新登记。游戏房主迁移和跨版本不断线升级均未实现。

WorldOnline 重启会丢失内存中的房间、玩家身份和排队状态。已登记专服会尝试重登。好友房通常要重新登录和建房。若原有两人在游戏准入后已再次核验，令牌仍有效，原直连仍在，且在 6 秒内确认原地址上的新大厅实例，可按[双人直连冻结条件](network-signaling.md#大厅重启后的双人直连)继续当前对局。此时 `roomFrozen=true`，不能加人或重连。链路断开、任一方离开或令牌到期都会结束本局。三人及以上房间和中继房间没有这项保证。

| 现象 | 先检查 |
| --- | --- |
| version mismatch | 对照游戏协议、工程 ID、固定步频率、关卡路径、内容版本和必需规则。两端都传相同的 `--net-scene`。仅一端缺少可选自动字段时允许加入，双方都有的编号须逐项一致。 |
| invalid ticket | 检查票据是否属于该实例、是否过期或已被使用。重新匹配，避免重复提交旧票。 |
| No usable ICE candidates | 检查 relay 的配额、绑定和通告地址、分配范围以及 UDP 可达性。 |
| 状态未同步 | 检查玩家准备、Owner / Team、观察实体、网络身份启用、休眠和实际变换频率。 |
| 房间状态超时 | 检查大厅可达性、当前房间成员身份和令牌。运行中的房间协商器独占 Poll。 |

## 复验

先按[联机验证与支持范围](network-validation.md)选取与部署方式对应的检查项。回环、局域网和跨公网的结果要分开记录。

引擎测试需要 `WORLD_BUILD_SCRIPT_TESTS=ON`。从引擎根目录运行，多个构建任务按目录串行执行。

~~~powershell
cmake --build build/x64-Debug --config Debug --target ALL_BUILD
ctest --test-dir build/x64-Debug -C Debug -R '^World[.]Net' --output-on-failure
cmake -S Services -B build/services
cmake --build build/services --config Release --target WorldNetProbe WorldNetRelay WorldRelay
ctest --test-dir build/services -C Release --output-on-failure
~~~

压力测试用 `tests/Network/RunMultiplayer.py` 加 `--load-client <WorldNetLoadClient.exe> --players 8 --duration 10`。加 `--dedicated --players 32` 改测专服。测试除三个完整游戏端外，其余参与者只执行协议客户端，使用真实 RPC 并检查私有字段未泄露。固定步耗时不包含 GPU、网络等候或渲染帧耗时。结果不能直接推算为公网容量。详细信号见[诊断说明](network-diagnostics.md)。

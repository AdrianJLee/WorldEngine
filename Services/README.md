# WorldEngine 网络服务与传输验证

[WorldOnline](Online/README.md) 提供大厅、房间、匹配和专服登记。[WorldRelay](Relay/README.md) 提供可单独部署的 STUN 和 TURN 节点。Windows 游戏专服由引擎的 WorldServer 目标构建。游戏代码使用[同一套 C++ 和 Luau 接口](../docs/dev/network-api.md)。

## 大厅和中继联合自检

从仓库根运行 [ServiceDeployment.py](../tests/Network/ServiceDeployment.py)。先按[依赖清单](../vendor/NetworkDependencies.md)准备源码，使用 CMake 3.20+、C11/C++17 工具链和 Python 3.10+。自检会启动独立的 WorldOnline、WorldRelay 和宿主机探针，无需预先启动后台、游戏专服或编辑器。

### Windows 原生

在已配置 MSVC x64 的终端中执行。使用 Visual Studio 多配置生成器时，WorldRelay 位于构建目录的 `Relay/Release` 下。

```powershell
cmake -S Services -B build/services-win -A x64
cmake --build build/services-win --config Release --target WorldRelay WorldNetProbe
python -B tests/Network/ServiceDeployment.py --relay build/services-win/Relay/Release/WorldRelay.exe --peer build/services-win/Release/WorldNetProbe.exe
```

### Linux 原生

以下命令使用单配置生成器。容器模式也会用到这里构建的宿主机探针。

```sh
cmake -S Services -B build/services-linux -DCMAKE_BUILD_TYPE=Release
cmake --build build/services-linux --target WorldRelay WorldNetProbe --parallel
python3 -B tests/Network/ServiceDeployment.py \
  --relay build/services-linux/Relay/WorldRelay --peer build/services-linux/WorldNetProbe
```

### Linux 本地 Docker 镜像

使用本机 Docker Engine 和受信镜像。已有镜像可跳过两条构建命令。构建时可能需要访问基础镜像和软件包源。自检只连接本机 `/var/run/docker.sock`，禁止拉取镜像。两个镜像的构建上下文不同。

```sh
docker build -t worldonline:v1 Services/Online
docker build -t worldrelay:local -f Services/Relay/Dockerfile .
python3 -B tests/Network/ServiceDeployment.py --docker \
  --online-image worldonline:v1 --relay-image worldrelay:local \
  --peer build/services-linux/WorldNetProbe
```

两个容器共享 Linux 主机网络，分别只监听 `127.0.0.1` 和 `127.0.0.2` 的动态端口，无需发布端口或调整防火墙。容器使用只读文件系统并禁用日志驱动。一次性引导凭据通过环境变量传入，拥有 Docker 管理权限的人在容器删除前可查看该环境。房间凭据另行随机生成，通过私有管道授予中继、通过子进程环境传给探针。脚本只清理本次创建的实例。回环自检会覆盖镜像的启动参数，关闭固定在 8080 端口的 TLS 健康检查，直接探测动态端口。生产部署的证书、凭据挂载与排空步骤见各服务文档。

### 如何判读

两种模式执行相同的检查。访客创建私密房，验证公开搜索不可见、无邀请入房和冒用邀请被拒绝、房外收不到信令。两名获准成员经大厅的 `Signal` 和 `Poll` 交换真实连接描述。脚本还会检查大厅与中继健康、STUN 映射和错误 TURN 密码被拒绝。

成功时输出一行 JSON，失败返回非零状态。双方必须选中中继路径，完成 32 次往返及边界大小消息校验，每方向交付 83120 字节。中继的 `forwarded` 和 `delivered` 在交换期间须各增加至少两倍单向业务字节数。`clean_exit=true` 表示探针与服务已正常退出，容器模式还会核对容器退出码并删除实例。

Windows 原生回环已实测。Linux 原生及容器命令待在对应主机实测。以上检查不覆盖公网 NAT 穿透、生产 TLS 证书或异地网络。

## 独立传输层试验

下列试验使用 `WorldNetRelay` 计量代理。监督进程通过私有管道交换协商信息，业务消息走真实数据通道。强制中继场景另起一个有临时凭据的 TURN 进程。默认试验仅使用 IPv4 回环地址。

### Windows 本机复验

先按照[依赖清单](../vendor/NetworkDependencies.md)准备源码。在可用 CMake 3.20 以上版本、MSVC x64 和 Python 3.9 以上版本的终端中，从仓库根执行以下命令。标准库已包含所需 Python 模块。

```powershell
cmake -S Services -B build/network-N0 -G "Visual Studio 18 2026" -A x64
cmake --build build/network-N0 --config Debug --target ALL_BUILD
ctest --test-dir build/network-N0 -C Debug -V --no-tests=error
cmake --build build/network-N0 --config Release --target ALL_BUILD
ctest --test-dir build/network-N0 -C Release -V --repeat until-fail:3 --no-tests=error
```

若只需构建试验中继，在单独目录运行以下命令。此配置不需要 Python 和 Mbed TLS。

```sh
cmake -S Services -B build/network-relay -DWE_BUILD_PEERS=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build/network-relay --config Release --target WorldNetRelay
```

单独复核两个构建目录产出的程序时，可显式指定路径。使用单配置生成器时去掉可执行文件前的 `Release/`，在 Linux 上去掉 `.exe`。未在 Linux 验收。

```powershell
python tests/Network/RunTransport.py relay --peer build/network-N0/Release/WorldNetProbe.exe --relay build/network-relay/Release/WorldNetRelay.exe
```

构建不读取游戏资产。`direct`、`relay`、`stale` 在运行时读取 `templates/project-example/assets/levels/Physics3DTest/entities/960000000000000004.entity`。若在独立源码包运行脚本，可通过 `--entity` 指向该文件的副本。测试按字节检查同一份实体数据，未启动游戏场景或模拟实体复制。

### 判读结果

每次成功运行输出一条 JSON。失败会返回非零状态。CTest 设置每例 60 秒上限。日志不含 SDP 和 TURN 密码。

| 用例 | 验收行为 |
| --- | --- |
| direct | 两个进程的 ICE 选路均为 d。双向可靠有序回显、1200 字节实时与 65536 字节控制消息校验通过。拒绝空包和超限包。 |
| relay | 客户端在 127.0.0.1，中继在 127.0.0.2，使 TURN 的 IP 权限可以区分两者。拒绝主机候选，双方都选中两个 relay 候选组成的路径 r。检查成功分配及双向隧道流量。 |
| cutoff | 先互通再正常停止中继。进程退出后双方各尝试发送全新随机载荷，分别观察 1800 毫秒，断言没有额外业务字节到达。 |
| impaired | 协商后对客户端发往中继的 UDP 包施加延迟、丢失、重复、乱序。检查实际注入计数，96 条控制消息顺序和内容均须一致。实时消息允许丢失，拒绝重复与损坏。恢复后检查积压。 |
| credentials | 错误密码触发与鉴权请求事务匹配的 401，分配及隧道字节均为零。 |
| blocked | 对唯一允许的 UDP 入口只收不答。取消一次再重试，观察实际发出的请求及显式协商超时。测试不修改系统防火墙。 |
| lifecycle | 取消、重复关闭、六次重新连接、旧句柄发送和关闭、终态交付与进程清理。 |
| pressure | 512 字节、两条消息的队列内先淘汰旧实时数据。控制消息无法再入队时保留前两条，随后只交付一次失败。 |
| stale | 合并同一流中尚未发出的状态。通过真实实时通道依次送达旧、重复、超龄、未来及截断样本，接收结果保持不变，随后可以接受有效更新。 |

- `peer_rtt_us_*` 是探针内部以单调时钟计量的完整应用回显，预热一轮后取 32 轮。单次样本量小，不适合推算公网性能。`supervisor_rtt_ms_*` 另含 Python、管道和轮询开销。`rtt_ms` 来自 SCTP，分辨率为毫秒。
- `sent`、`received` 为本端业务字节，接收计数包含被本地队列淘汰的数据。`queued` 为本地消息队列，`buffered` 为 SDK 待发字节。`user_us`、`kernel_us` 是各进程采样时的累计 CPU 时间，受操作系统计时粒度影响。`peak_rss_bytes` 是进程峰值驻留内存。
- 中继 `udp_in/out` 包含 TURN 封装及协商，`tunnel_in/out` 只计算有效分配下的隧道载荷，仍含内层 ICE、DTLS 和 SCTP。两端均用同一中继时，入口会看到两个方向的消息。不要把节点计数和一方已交付的游戏字节等同。

## 内部接口与边界

`WorldNetTransport` 仅供 C++17 工程试验。单实例只连接一个对端。由所属线程调用 `Connect` 并保存非零代次，轮询 `Poll` 获得完整本地描述，用 `SetRemoteDescription` 交付对端描述。在 `Open` 之后调用 `Send`。遇到 `Backpressure` 需延后发送，`Accepted` 只代表本地接受。调用 `Close` 后继续轮询到 `Closed` 或 `Failed` 才能复用实例。不得在 RTC 工作线程执行游戏或脚本回调。

`LatestState` 每实例管理一个可替换的单向状态流。包头使用大端 64 位有效模拟步，零保留，最大业务数据 1192 字节。发送者以 `Stage` 覆盖旧样本，以 `Flush` 尝试发出，接收者以 `Apply` 检查代次、时效和单调性。双方使用统一的模拟步基准，换场或重新连接时重建实例。该策略用于可覆盖快照，可靠请求及一次性事件走控制通道。

试验节点使用 `WE_TURN_USER` 和 `WE_TURN_PASSWORD`，由监督进程按次随机生成。节点会在收到 `stop`、标准输入关闭或达到 15 分钟上限时释放。只在受控试验环境使用。转发层使映射地址指向代理，不能用它验证公网地址发现。真实局域网、跨运营商、Linux 及容器需要另行验收。

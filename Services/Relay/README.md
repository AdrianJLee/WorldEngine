# WorldRelay 自托管节点

WorldRelay 是独立的 IPv4/UDP STUN 和 TURN 服务。两端使用同一节点和同一份房间凭据，交换各自的 relay 候选。每条转发路径必须连接这个进程的两个不同、有效、同凭据的分配。跨房间、跨节点、单边 TURN 转往普通主机地址以及向任意 UDP 目标发包都会被阻止。需要直连时由客户端另行协商。完全封锁 UDP 的网络无法使用这条路径。

节点直接处理客户端的 STUN 请求，返回真实的映射地址。它不依赖 WorldRuntime、图形环境、游戏资产或平台账号。实验用的 `WorldNetRelay` 及其计量代理仍独立保留。

## 构建及安装

从引擎仓库根执行。按[依赖清单](../../vendor/NetworkDependencies.md)准备固定版本的 libjuice 源码。仅构建本服务时无需 Mbed TLS 或 Python。Windows 使用带 C11 和 C++17 支持的 MSVC x64 工具链，Linux 使用同等级 C/C++ 编译器。

```sh
cmake -S Services -B build/relay -DWE_BUILD_PEERS=OFF -DWE_BUILD_FIXTURES=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build/relay --config Release --target WorldRelay
cmake --install build/relay --config Release --prefix dist/relay
```

可执行文件位于 `dist/relay/bin`，许可文本与说明在 `dist/relay/share/WorldRelay`。Windows 主机还需对应的 Visual C++ 运行库。升级依赖时要重新审查适配器的收发、凭据存活期和排空逻辑。CMake 会拦截未经复核的上游服务源码变更。

## 首次启动

为每场对局独立生成一个用户名和高熵密码。一个节点可以承载多场对局。首份凭据通过进程环境 `WE_TURN_USER`、`WE_TURN_PASSWORD` 提供，或分别用带 `_FILE` 的同名变量指向只读文件。每项只能选择一种来源。文件为无 BOM 的单行 ASCII，允许末尾换行。不要把秘密放入命令行、镜像、场景、终端历史或公开日志。

在 Windows 上将路径替换为受限账户可读取的凭据文件。以下命令只监听本机。

```powershell
$env:WE_TURN_USER_FILE = (Resolve-Path .\private\turn-user).Path
$env:WE_TURN_PASSWORD_FILE = (Resolve-Path .\private\turn-password).Path
& .\dist\relay\bin\WorldRelay.exe --bind 127.0.0.2 --external 127.0.0.2 --port 0
```

Linux 上可由专用服务账户在私有临时目录中生成一份本机测试凭据。生产环境由密钥管理器分发。

```sh
umask 077
secrets_dir=$(mktemp -d)
openssl rand -hex 12 > "$secrets_dir/user"
openssl rand -hex 24 > "$secrets_dir/password"
export WE_TURN_USER_FILE="$secrets_dir/user" WE_TURN_PASSWORD_FILE="$secrets_dir/password"
dist/relay/bin/WorldRelay --bind 127.0.0.2 --external 127.0.0.2 --port 0
```

启动成功的首行是 `READY <port>`。房间服务应仅通过已经验证身份且加密的控制连接向获准进入该房间的成员发放同一组主机、端口、用户名和密码，并附带剩余有效期。现有端点进程读取 `WE_TURN_HOST`、`WE_TURN_PORT`、`WE_TURN_USER`、`WE_TURN_PASSWORD`。端点使用实际值，`_FILE` 由节点读取。节点不验证玩家身份，不解析游戏载荷。控制面负责绑定参与者、限制房间名额以及排除已撤销的玩家。

## 参数和边界

| 参数 | 默认值 | 约束和用途 |
| --- | --- | --- |
| `--bind` | `127.0.0.1` | 本机具体 IPv4 单播地址。拒绝通配地址、组播和链路本地地址。 |
| `--external` | 与绑定地址相同 | 通告给双方的 IPv4 地址，必须与监听地址同为回环或同为非回环。 |
| `--port` | 3478 | STUN/TURN UDP 入口。回环可用 0 自动分配。非回环要求 1024–65535。 |
| `--relay-min`、`--relay-max` | 49152–49215 | 本机分配端口闭区间，1024–65535。必须容纳全部分配且不能包含指定的监听端口。 |
| `--max-allocations` | 32 | 节点同时分配数和本代累计凭据数各自的上限，1–1000。每个对端的每条连接可能需要单独分配。 |
| `--quota` | 2 | 初始凭据的并发分配上限，也是每次增发的最大额度，不能超过节点上限。 |
| `--max-peers` | 16 | 每份分配的 TURN 对端表容量，1–64。 |
| `--rate` | 4194304 | 整个节点对客户端的 UDP 出口字节/秒，4096–1073741824。令牌桶允许一秒突发，计入 STUN/TURN 封装，超额丢弃。 |
| `--ttl` | 900 | 本代节点及所有凭据的共同存活秒数，1–86400。增发不延长截止期。 |
| `--drain-seconds` | 10 | 排空宽限秒数，0–3600，受总存活期限制。 |
| `--no-stdin` | 关闭 | 交给服务管理器或容器运行时显式启用。平时 stdin 关闭即停止。 |

用户名限 1–64 个 ASCII 字母、数字或 `_.-`，密码限 1–128 个可打印非空格 ASCII 字符。非回环密码至少 24 字节。任何非回环监听都要求显式传入 `--allow-network`、通告地址、监听端口、分配端口上下限、节点容量、凭据额度、出口预算和存活期。

## Linux 容器

从仓库根构建。使用 Linux 的主机网络时，`RELAY_BIND_IP` 是分配给授权主机的具体网卡地址，`RELAY_PUBLIC_IP` 是两端看到的地址。容器 UID 65532 需要对两个挂载文件有读取权限。请用容器密钥挂载或为该 UID 单独授权，避免全局可读权限。

```sh
docker build -f Services/Relay/Dockerfile -t worldrelay:local .
docker run --rm --name worldrelay --network host --read-only --cap-drop ALL \
  --security-opt no-new-privileges --stop-timeout 35 \
  --mount type=bind,src="$WE_TURN_USER_FILE",dst=/run/turn-user,readonly \
  --mount type=bind,src="$WE_TURN_PASSWORD_FILE",dst=/run/turn-password,readonly \
  -e WE_TURN_USER_FILE=/run/turn-user -e WE_TURN_PASSWORD_FILE=/run/turn-password \
  worldrelay:local --no-stdin --allow-network \
  --bind "$RELAY_BIND_IP" --external "$RELAY_PUBLIC_IP" --port 3478 \
  --relay-min 52000 --relay-max 52127 --max-allocations 96 --quota 2 \
  --rate 8388608 --ttl 3600 --drain-seconds 30
```

仅对获准的客户端网络放行 UDP 入口。使用 NAT 时将入口端口按原端口映射。两端的分配流量在同一节点内走本机 UDP，分配端口范围应保留给节点并允许本机互发，禁止外部直接访问。不要把分配端口发布到容器外部。为入口配置来源过滤和包速率限制，防止无鉴权的标准 STUN Binding 请求耗尽容量。

## 控制与轮换

管理命令经私有 stdin 管道传入，每行至多 255 字节。禁止暴露管理套接字。用监督进程持续消费 stdout，避免状态输出阻塞。服务只输出计数和状态，拒绝回显未知命令、用户标识、凭据和载荷。

| 命令 | 行为 |
| --- | --- |
| `health` | 返回 `HEALTH ready`、`HEALTH draining` 或 `HEALTH unavailable` 和整数计数。Linux 的 `SIGUSR1` 也会输出一次。 |
| `grant <quota> <user> <password>` | 由可信控制进程通过私有管道增发一份独立房间凭据。返回 `GRANTED` 或 `REJECTED grant`。禁止在交互终端输入明文密码。重复用户名、过量分配、过期和排空都会拒绝。 |
| `drain` | 停止增发和新 TURN Allocate，已有分配可继续传输与释放。分配归零、宽限结束或总期限到达即停止。SIGTERM 和 SIGINT 也启动排空。 |
| `stop` | 立即关闭分配和服务线程，退出码 0。普通模式的 stdin EOF 也会停止。 |

`active` 是当前分配数，`grants` 是本代累计凭据数，`remaining_ms` 是最晚停止前的毫秒数。`udp_in/out` 记录客户端方向的 UDP 载荷字节。`forwarded` 记录成功送入另一份分配的字节，`delivered` 记录成功提交给客户端 UDP 套接字的内层载荷字节。两者都包含内层 ICE/DTLS/SCTP 开销，不能据此认定远端应用已收到。用两端的序号和接收计数核对交付。

容量接近上限或 `quota_denied`、`rate_denied` 持续增长时，停止给该节点分配新房间。监测 `auth_denied`、`policy_denied` 和 `drain_denied` 区分错误凭据、未授权路径和排空拒绝。非零退出表示启动或运行故障。用真实 STUN 映射请求检查入口，再以一组临时凭据做双端 TURN 载荷探测。单个进程存活信号无法证明连通性。

每次重启必须注入全新凭据，禁止用旧密钥自动续期。升级时先在独立地址或端口及不重叠的分配范围启动新节点，探测通过后切换新房间，原节点排空。旧房间在期限前通过已验证的控制连接重新授权并协商新路径。需提前撤销已泄露凭据时，立即停止受影响节点并轮换该节点的全部凭据。当前 libjuice 的活动分配仍引用凭据，节点采用整进程截止期，未在活动分配期间单独释放凭据。此节点使用 UDP TURN，控制面的 TLS 证书轮换由控制服务负责。

## 本机回归

具备完整[网络依赖](../../vendor/NetworkDependencies.md)和 Python 3.9+ 时，从仓库根运行。

```sh
cmake -S Services -B build/relay-check -DCMAKE_BUILD_TYPE=Release
cmake --build build/relay-check --config Release --target WorldRelay WorldNetProbe
ctest --test-dir build/relay-check -C Release -R "^Services\.Relay$" --output-on-failure --no-tests=error
```

测试会检查真实 STUN 映射、参数和凭据拒绝、运行中增发、同房间双向数据、不同房间隔离、配额、出口限速、排空、活动分配到期以及停机阻断。回环结果不能替代两端异地网络、Linux 原生或容器环境的独立验收。

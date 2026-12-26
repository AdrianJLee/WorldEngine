# WorldOnline 自托管大厅

WorldOnline 在一个独立进程中管理访客身份、房间、邀请、匹配队列、专服租约和连接信令。Windows 和 Linux 使用相同的 Python 3.10+ 标准库程序，无需 WorldRuntime、游戏资产或图形设备。服务不转发游戏数据，不启动游戏专服。已协商的直接连接由游戏进程维护。

## 在本机启动

在仓库根目录运行以下命令。Windows 可把 `python` 换成 `py -3`，Linux 可用 `python3`。

~~~sh
python -I -B Services/Online/WorldOnline.py --host 127.0.0.1 --port 8080
~~~

默认地址为 `127.0.0.1:8080`。端口设为 `0` 时，操作系统分配空闲端口，首行标准输出给出实际监听信息，例如 `{"host":"127.0.0.1","port":50123,"tls":false}`。控制器可以添加 `--stdin-control`，保留标准输入管道，写入一行 `stop` 或关闭管道即可结束进程。终端可按 Ctrl+C，Linux 服务管理器可发送 SIGTERM。

用 `GET /health` 探测进程。健康响应为 HTTP 200 和 `{"ok":true,"version":1}`。它不表示已有可用的游戏专服。以下命令会另起独立进程，在随机 IPv4 回环端口上执行黑盒测试，无需手动启动大厅。

~~~sh
python tests/Network/OnlineTests.py
~~~

联调项目的 `network.services.json` 可使用以下配置。明文仅供回环联调。部署时改成 `https`、证书对应的主机名和实际端口，并移除 `allowInsecure`。令牌和注册密钥不得写入项目清单、游戏资产或客户端包。

~~~json
{
  "services": {
    "online": {
      "protocol": "http",
      "host": "127.0.0.1",
      "port": 8080,
      "allowInsecure": true,
      "maxBytes": 65536,
      "timeoutMs": 5000,
      "concurrency": 4
    }
  }
}
~~~

## 注册游戏专服

由部署系统向大厅和受信游戏专服注入同一环境变量 `WLD_ONLINE_SERVER_KEY`。它必须是 16 至 256 个 UTF-8 字节，建议用随机生成的 32 字节以上秘密经 URL 安全编码后保存。不要在命令行中直接填写密钥。未设置时仍可使用房间和信令，`RegisterServer` 返回 `RegistrationDisabled`，排队者无法获得专服席位。

1. 专服向 `RegisterServer` 提交注册密钥、可达的游戏端点和匹配条件。初始化尚未结束时传 `ready=false`。
2. 保存返回的独立租约令牌。每隔租约时长的三分之一发送一次 `Heartbeat`，完成准备后传 `ready=true`。令牌过期时重新注册。同一端点一次只能有一个有效租约。
3. 玩家由 `Poll` 取回本人票据，经受保护的游戏连接交给匹配到的专服。专服用租约令牌提交 `Admit`，建议同时传入期望的 `playerId`。只以准入成功响应中的玩家 ID 绑定游戏会话。禁止把租约令牌交给玩家或脚本。
4. 下线前调用 `Drain`，继续心跳直到已准入席位清空。排空立即撤销未消费票据并保留对局。排空不可撤销。确认空服后，用该实例的租约令牌调用 `UnregisterServer`。注销成功后，新实例可立即登记原端点。异常停机或无法联系大厅时，原租约到期后端点自动释放。

### 用 WorldServer 自动登记

将上面的策略文件放在专服项目的 `project.we.yaml` 旁边。只向大厅和专服进程注入 `WLD_ONLINE_SERVER_KEY`。专服未设置密钥时不会创建大厅客户端。已设置密钥却缺少有效的 `online` 服务配置时，专服拒绝启动。联调可在仓库根目录运行以下命令，按实际构建目录替换程序路径。

~~~sh
WorldServer.exe --project templates/project-example --net-scene scenes/NetworkCoop.wlevel --net-host 27777 --net-bind 127.0.0.1 --net-max 8 --net-version 1 --net-status server.json --net-drain server.drain --net-stop server.stop
~~~

专服使用监听地址和端口登记，匹配版本取 `--net-version` 的十进制字符串。若监听 `0.0.0.0`，需通过专服环境变量 `WLD_ONLINE_SERVER_ADDRESS` 指定玩家可达的 IPv4 地址，端口保持一致。启动前清除上一次的排空、停止标记文件，并为本次跟踪选择新文件名。

专服启动时读取可选环境变量 `WE_ONLINE_REGION` 和 `WE_ONLINE_MODE`，未设置时分别使用 `local` 和 `default`。每项须为 1 至 32 个可打印 ASCII 字符，不能全为空格。启用大厅登记后，非法配置会令专服启动失败。重登沿用启动时的设置。大厅对版本、地区、模式逐项精确匹配，区分大小写。例如专服以 `--net-version 1` 启动，环境中设置 `WE_ONLINE_REGION=eu-central` 和 `WE_ONLINE_MODE=duo`，玩家就应在 `FindMatch` 或创建房间时提交 `"version":"1","region":"eu-central","mode":"duo"`。

观察 `server.json` 的 `lease`。首次登记使用 `ready=false`，进入会话循环后由心跳置为 `ready`。大厅故障时状态进入 `retrying`，专服保留已连接玩家，暂停新准入并自动重试。租约失效后重新登记会扣除在场和断线保留的席位。取到 `match` 的启动器向对应 Runtime 子进程单独注入 `WE_NET_ADMISSION=本人票据`，使用 `--net-join 地址 端口 --net-ready` 连接同一项目和场景。专服异步验证票据，只有验证成功的玩家才进入成员列表。专服状态中的 `members[].onlineId` 是大厅确认的玩家身份，应限制状态文件的读取权限。

创建 `server.drain` 后状态从 `draining` 变为 `drained`，表示大厅已确认排空指令。此时可能仍有玩家在游戏。异常断线保留原席位 15 秒，凭有效的会话恢复密钥重连不会重复消费票据。正常退出、被移出或恢复超时后，专服通过下一次名单更新释放席位。待席位清空后创建 `server.stop` 停机。专服会确认最后一份排空名单，并尝试注销空服租约。停机时仍有玩家或断线保留席位、网络超时或大厅不支持注销时，端点可能在租约到期前返回 `EndpointInUse`。

Windows 上可用独立的临时项目和随机回环端口测试全链路。该脚本自行启动大厅、专服和隐藏的 Runtime，覆盖非法配置、地区和模式隔离、票据重放、心跳续约、带玩家重登、排空及在原大厅上用同端口重启专服。

~~~sh
python -B tests/Network/ServerOnline.py --server path/to/WorldServer.exe --runtime path/to/Runtime.exe --project templates/project-example
~~~

## v1 协议

每个操作向 `/v1/<操作名>` 发送一次 POST，请求使用 `Content-Type: application/json`、明确的 `Content-Length` 和 UTF-8 编码。请求是一个扁平 JSON 对象，只接受字符串、布尔值和整数。拒绝重复键、未知字段、浮点数、嵌套对象、压缩正文和分块上传。每个请求使用独立连接。客户端通过 `ServiceKind::Online` 或 `Online.<操作名>` 提交同样的 JSON，专服操作只供受信宿主使用。

HTTP 200 表示成功，响应带 `ok=true`。失败时返回非 2xx 和类似 `{"ok":false,"error":"RoomFull","retryable":true,"message":"WorldOnline.RoomFull"}` 的对象。`message` 是本地化键。令牌失效返回 401，权限或票据错误返回 403，房间不存在返回 404，状态冲突返回 409，超限返回 413 或 429。客户端应检查 HTTP 状态与错误码，重新读取当前状态，并对可重试错误施加退避。

除 `Guest`、`Capabilities` 外，请求都要包含 `token`。普通操作使用玩家令牌。下表中 `?` 表示字段可省略，匹配条件包含字符串 `version`、`region` 和 `mode`，默认值分别为 `"1"`、`"local"`、`"default"`。

| 操作 | 输入字段 | 响应及行为 |
| --- | --- | --- |
| `Capabilities` | 空对象 | `version=1`、`provider="WorldOnline"`、操作名数组 `capabilities`、开关 `serverRegistration`。 |
| `Guest` | `name?` | `playerId`、`token`、`name`、`expiresIn`。名称可重复，身份由令牌确定。 |
| `CreateRoom` | `name?`、`private?`、`capacity?`、可选匹配条件 | 返回 `room`。默认公开，容量 4，房主占一席。 |
| `ListRooms` | `search?`、`offset?`、可选匹配条件 | 返回 `total` 和至多 32 条 `rooms`。仅显示公开房间。搜索匹配房名或房间码，忽略大小写。匹配条件逐项精确过滤。 |
| `JoinRoom` | `code`、`version?`、`invite?` | 返回 `room`。非默认版本必须显式传入。私密房需要发给本人的有效邀请。 |
| `Invite` | 队长传 `playerId` | 返回 `invite`、`code`、`expiresIn`。重复邀请使旧邀请失效。受邀者可用 `Invite` 传 `invite`、`accept=false` 拒绝，接受时直接调用 `JoinRoom`。 |
| `SetReady`、`Kick` | 分别传 `ready` 或 `playerId` | 返回 `room`。玩家只能修改本人的准备状态。只有队长可以移出其他成员。 |
| `Leave` | 无附加字段 | 退出房间并清除大厅匹配状态。使用专服名单时，对局仍占用的席位由专服释放。队长离开后由最早入房的剩余成员接任，原队长签发的邀请失效。最后一人离开时销毁房间。 |
| `Signal` | `to`、`data` | 目标必须是同房间的另一名成员。`data` 为非空字符串，可携带协商描述或候选地址。返回 `sent=true` 表示已入队。 |
| `FindMatch` | 可选匹配条件、`capacity?` | 单人可直接排队。组队时由队长发起，沿用房间匹配条件，全员须准备好。`capacity` 是实例总容量下限，默认等于队伍人数，实例还须有足够空位容纳整队。 |
| `Cancel` | 无附加字段 | 单人或队长可取消排队和尚无人准入的预留。若已有成员准入则返回 `AlreadyAdmitted`。 |
| `Poll` | 可选 `pollNonce`，32 位小写十六进制 | 返回状态、待收信令、进程标识 `instanceId` 并回显请求随机值。双人快照另含 `pairExpiresInMs`。信令取出后删除，接收方按需重新协商。详见[重启后保留原直连的条件](../../docs/dev/network-signaling.md)。 |
| `RegisterServer` | `token` 为注册密钥，另传 `endpoint`、`capacity?`、`ready?`、`roster?`、可选匹配条件 | 端点格式为 `host:port` 或 `[IPv6]:port`。默认容量 4、已就绪。返回租约 `token` 和实例状态。 |
| `Heartbeat`、`Drain` | `token` 为租约令牌，可成对传入 `roster` 和 `revision`，心跳可传 `ready?` | 返回 `serverId`、`ready`、`draining`、`capacity`、`reserved`、`admitted`、`expiresIn`。暂停就绪时撤销未消费票据。 |
| `UnregisterServer` | 只传该实例的租约 `token` | 返回 `serverId` 和 `unregistered=true`。未排空返回 `NotDraining`，仍有席位返回 `ServerOccupied`。注销后，旧令牌的所有专服操作均返回 `InvalidLease`，不会影响复用原端点的新实例。 |
| `Admit` | `token` 为租约令牌，另传 `ticket`、`playerId?` | 只有匹配到的实例可消费一次，返回 `serverId` 和 `playerId`。过期、重放、玩家或实例不符均被拒绝。 |

登记时提供 `roster` 即启用专服名单。它是逗号分隔的 `playerId` 字符串，空名单传空字符串。重登带回的玩家仅计入容量，不会恢复大厅令牌。租约期间只有 `Admit` 能增加成员，心跳和排空提交完整名单以释放已离场的成员。每份名单携带该租约内递增的 `revision`，范围为 1 至 4294967295。重复或乱序更新返回 `StaleRoster`。专服应在所有待处理的 `Admit` 完成后发送名单，更新获确认后再提交新票据。未启用名单的实例沿用玩家离开、身份过期或租约失效时释放席位的规则。

房间摘要含 `code`、`name`、匹配条件、`capacity` 和 `count`。成员看到的 `room` 还包含 `private`、`leaderId`、`hostId` 和 `members`，每个成员包含 `playerId`、`name`、`ready`。原房主离开后 `hostId` 为 `null`。大厅队长移交不授予游戏权威。

`FindMatch`、`Cancel` 和 `Poll` 返回 `playerId`、`room`、`state`、`match`、`invites` 和 `signals`。无房间或无实例时对应字段为 `null`。邀请包含 `from`、`code`、`invite`、`expiresIn`。只有 `Poll` 取出 `{from,data}` 信令。成员离开或被移出时，清除与该成员有关的未收信令。

匹配状态依次为 `idle`、`queued`、`reserved`、`admitted`。排队、预留或实例失效时返回 `expired`，可重新排队。按队列顺序寻找首个就绪且匹配条件、总容量和空位都符合要求的实例。整队原子占位。相同请求重复提交不会重复预留。等待匹配及持有席位时锁定成员和准备状态。未准入成员离开将取消整队未消费的预留，已准入成员不受影响。`match` 包含 `serverId`、`endpoint`，仅在预留阶段包含本人的 `ticket` 和 `expiresIn`。

## TLS 与 Linux 容器

监听参数只接受 IP 字面量。非回环监听必须同时配置 `--cert` 和 `--key`，最低 TLS 1.2。证书文件包含 PEM 证书链，私钥文件需要由运行账户可读，使用文件权限保护。示例命令适用于已配置证书和防火墙的主机。

~~~sh
python3 -I -B Services/Online/WorldOnline.py --host 0.0.0.0 --port 8080 \
  --cert /run/secrets/online.crt --key /run/secrets/online.key
~~~

在仓库根目录构建镜像。发布环境可通过 `--build-arg PYTHON_IMAGE=...` 指定已审核、以摘要固定的 Python 基础镜像。镜像以 UID/GID 65532 运行。将证书和私钥放在构建目录外，挂载为只读，并预先向当前终端注入注册密钥。健康检查始终连接容器回环地址，以 `WLD_ONLINE_HEALTH_NAME` 指定的证书域名校验 TLS。私有 CA 可挂载根证书并设置 `SSL_CERT_FILE`。

~~~sh
docker build -t worldonline:v1 Services/Online
docker run --name worldonline --read-only --cap-drop=ALL --stop-timeout 12 \
  -p 127.0.0.1:8443:8080 -e WLD_ONLINE_SERVER_KEY \
  -e WLD_ONLINE_HEALTH_NAME=online.example.org \
  -v /srv/worldonline/secrets:/run/secrets:ro worldonline:v1
~~~

以上命令仅将服务发布到宿主机回环端口。对外部署时按站点策略配置入口、证书、限流和防火墙。用受信入口限制连接速率和访客注册速率。禁止在代理日志中记录请求和响应正文。容器内端口若有改动，需要同步调整健康检查。

## 容量、清理和停机

- 每个进程最多容纳 2048 名访客、512 个房间和 128 个专服实例。房间和专服容量为 1 至 64。名字限 64 个 UTF-8 字节，每项匹配条件字段限 32 个字节。每人最多保留 16 份邀请和 32 条待收信令。单条信令按 JSON 编码后至多 16 KiB，个人信令队列共 32 KiB。
- 每份请求正文至多 64 KiB。最多同时处理 32 条连接，超出的连接会关闭。套接字空闲超时为 5 秒，连接总时限约为 10 秒。进程收到停止信号后停止接收新连接，给已有请求最多 5 秒收尾。
- 身份、邀请、排队、预留、专服租约、信令的默认时限分别为 3600、60、120、15、30、30 秒。可通过 `--token-ttl`、`--invite-ttl`、`--queue-ttl`、`--ticket-ttl`、`--lease-ttl`、`--signal-ttl` 分别调整为 1 至 86400 的整数秒。到期检查使用单调时钟，按请求及空闲定时回收。访客身份为固定有效期，轮询不会续期。
- 退出时报告 `success`、`rejected`、`errors` 和 `overload` 聚合计数。服务不记录原始请求、密钥、票据或信令。监控应关注健康探测失败、超载和错误计数。
- 所有状态都保存在单进程内存。不能在多个独立副本间随机分流。更新或轮换密钥前先排空实例。重启后客户端需重新获取访客身份、重建房间并重新匹配，专服需重新登记。旧令牌和票据随进程失效。应用应独立维护已建立的游戏连接。

# 通过 WorldOnline 房间建立游戏连接

房主和每位客户端都只需主动连接 [WorldOnline](../../Services/Online/README.md)。房间服务负责核验成员并私下转交协商消息。游戏请求、事件和状态仍通过 RTC 数据通道传输。房主不监听游戏信令 TCP 端口，也不广播局域网房间。

## 开局

1. 按[网络服务配置](network-services.md)在每份项目的 `network.services.json` 中声明 `online`。本机测试可使用下面的回环地址。外网使用 HTTPS 并验证证书，凭据由运行环境提供。
2. 每位玩家各调用一次 `Online.Guest`，保留自己的 `token`。房主调用 `Online.CreateRoom` 并取得 `room.code`。其他玩家用自己的令牌调用 `Online.JoinRoom`。私密房还需房主对该玩家签发的 `Invite`。
3. 大厅操作成功后，房主调用 `Net:HostRoom(code, token, 4)`，其他成员调用 `Net:JoinRoom(code, token)`。C++ 对应 `NetSession::Get().HostRoom(code, token, 4)` 和 `NetSession::Get().JoinRoom(code, token)`。房间码和令牌均来自上一步，容量包含房主。
4. 等待操作成功后再开始玩法。权威端可用 `Net:OnlinePlayer(player)` 读取玩家号对应的服务身份。对局结束时调用 `Net:Leave()`。若还要退出大厅房间，另行调用 `Online.Leave`。

```json
{
  "services": {
    "online": {
      "protocol": "http",
      "host": "127.0.0.1",
      "port": 8080,
      "allowInsecure": true,
      "maxBytes": 65536
    }
  }
}
```

也可由启动器给每个进程单独注入自己的 `WLD_ONLINE_TOKEN`。下面两条命令分别运行在房主和客户端的环境中，`$RoomCode` 是双方已经加入的房间码。不要通过命令行、项目文件、状态文件或日志传递令牌。

```powershell
Runtime.exe --project templates/project-example --net-scene scenes/NetworkCoop.wlevel --net-host-room $RoomCode --net-max 4 --net-ready --net-status host.json
Runtime.exe --project templates/project-example --net-scene scenes/NetworkCoop.wlevel --net-join-room $RoomCode --net-ready --net-status client.json
```

状态中的 `signaling=room` 和 `port=0` 表示采用房间信令。`roomReady=true` 表示已核验本地身份、房间和房主。游戏是否连通还需检查 `state`、`players` 和 `route`。普通 `--net-host`、`--net-join` 与局域网发现保持原有行为。

## 连接策略与失效处理

- 强制中继时，在两端同时加 `--net-relay`，并通过运行环境注入 `WE_TURN_HOST`、`WE_TURN_PORT`、`WE_TURN_USER`、`WE_TURN_PASSWORD`。使用 [WorldRelay](../../Services/Relay/README.md) 时，同一局使用同一授权，额度至少覆盖每条连接两端的分配。中继不可用时协商失败，不回退到直连。通过 `route=relay` 和节点的 `forwarded`、`delivered` 增量确认流量实际经过中继。
- 每个令牌只能有一个信令消费者。对局期间由引擎独占 `Online.Poll`，它会取走邮箱里的消息。不要在脚本或另一进程中用同一令牌并行轮询。玩家令牌仍遵守后台固定有效期，轮询不会续期。
- 引擎检查每份快照中的房间码、本地身份、`hostId` 和成员列表。客户端只与原房主协商。房主离开不会把游戏权威转移给新队长。已移出的成员在下一份有效快照到达时断开。
- 客户端发起请求，房主返回随机挑战，接着双方交换完整的 offer 和 answer。每条信令绑定房间、收发双方和本轮随机值。错误目标、过期挑战、重复描述和不符合当前阶段的消息都会被拒绝。单条信令按 JSON 编码后最多 16 KiB，邮箱最多 32 条、合计 32 KiB。
- 默认握手时限为 15 秒。正常轮询间隔为 200 毫秒，单次 HTTP 请求最多 2 秒，项目策略可缩短该值。临时连接故障、限流和服务端错误会退避重试。首次验证后连续 6 秒无法联系大厅会终止对局。同一实例拒绝身份、房间不符或房主变化会直接终止。若邮箱消息因响应丢失而未能完成协商，重新发起加入以获取新挑战。

## 大厅重启后的双人直连

如果大厅在 6 秒内于原地址重新启动，已经完成游戏准入的两人可以沿用原直连继续游戏。此时 `Net:Status()` 和 `--net-status` 显示 `roomFrozen=true`、`roomReady=true`、`route=direct`。成员和身份沿用最后一次核验结果，原房间已不在新大厅中。不要再发送邀请或等待其他玩家加入。

- WorldOnline 为每个内存大厅生成随机 `instanceId`。首次成功的 `Poll` 固定实例号。之后客户端在每次 `Poll` 中携带新的 `pollNonce`，服务在成功或拒绝旧令牌时回显。两者均为 32 个小写十六进制字符。只有匹配本次请求、明确返回 HTTP 401 和 `Unauthorized`、实例号改变的响应才允许进入冻结状态。普通停机、同一实例的撤销、旧响应和缺少实例号的旧版服务都不能触发冻结。实例号用于识别进程，服务身份依赖原端点的 HTTPS 证书验证。明文 HTTP 仅供受信任的本机回环测试。
- 双方完成游戏准入后，须在原直连上再成功核验一次大厅成员。最后一份快照和当前游戏中的成员都必须恰好是原有两人，且仍在使用这条直连。正在握手、已有第三名成员或使用中继的房间不适用。双人快照中的 `pairExpiresInMs` 是两份原令牌中较早到期者的剩余毫秒数，客户端从发送请求时起保守计时。冻结不会续期。
- 冻结后停止大厅轮询与信令协商，不能新增玩家、重连或恢复已挂起的连接。原令牌到期、任意一方离开或链路断开后，对局结束。可以调用 `Net:Leave()` 返回离线。要重新联机，请在新大厅重新取得身份、建房并邀请。专服登记与租约使用独立的恢复流程。

## 本机验证

在仓库根目录运行下列命令，将变量指向已构建的 Runtime、WorldRelay 可执行文件。脚本启动独立的 WorldOnline、本机隐藏房主和两个先后加入的客户端，使用临时项目副本。

```powershell
python -B tests/Network/RoomSignaling.py --server Services/Online/WorldOnline.py --runtime $Runtime --project templates/project-example
python -B tests/Network/RoomSignaling.py --server Services/Online/WorldOnline.py --runtime $Runtime --project templates/project-example --restart
python -B tests/Network/RoomSignaling.py --server Services/Online/WorldOnline.py --runtime $Runtime --project templates/project-example --relay $WorldRelay
```

普通和中继用例检查系统 TCP 监听表中只有测试控制端口，验证错误收发身份、重放、同房准入、取钥匙、开门、晚加入状态、移出成员和日志脱敏。中继模式还读取真实节点计量。最后关停大厅，检查两端在短暂重试时仍推进游戏帧，成员资格超时后结束对局。

`--restart` 单独验证直连。脚本关闭旧进程并在同一端口重新启动 WorldOnline，确认两端进入冻结状态、新玩家无法加入，超过普通停机时限后再让原客户端取钥匙、开门并检查两端的场景位置。最后挂起客户端，检查房主回到离线角色且旧身份无法恢复。

可追加 `--artifacts build/room-diagnostics` 保留运行时指标、关卡位置和已知事件计数，不会复制原始日志、玩家账号或信令正文。本机测试不覆盖异地网络、跨 NAT 路径或公网部署。

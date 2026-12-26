# Windows 网络服务访问

`World/Network/ServiceClient.h` 和 Luau 的 `Http`、`WebSocket`、`Stream`、`Datagram`、`Online` 使用同一份项目策略。HTTP 与 WebSocket 走 WinHTTP，TCP 与 UDP 走 Winsock。联机对局的权威消息和状态同步走 `Net`。

## 项目策略

在项目根目录（与 `project.we.yaml` 同级）放置 UTF-8 的 `network.services.json`。示例使用保留的示例域名和本机测试端口，运行前替换为实际端点。

```json
{
  "services": {
    "news": {
      "protocol": "https",
      "host": "news.example.org",
      "path": "/game",
      "maxBytes": 65536,
      "maxDownloadBytes": 8388608,
      "timeoutMs": 5000,
      "concurrency": 4
    },
    "push": {
      "protocol": "wss",
      "host": "news.example.org",
      "path": "/updates",
      "timeoutMs": 60000,
      "reconnects": 2
    },
    "online": {
      "protocol": "http",
      "host": "127.0.0.1",
      "port": 8080,
      "allowInsecure": true
    },
    "frames": {
      "protocol": "tcp",
      "host": "127.0.0.1",
      "port": 9001,
      "allowInsecure": true
    },
    "packets": {
      "protocol": "udp",
      "host": "127.0.0.1",
      "port": 9002,
      "allowInsecure": true,
      "maxBytes": 1200
    }
  }
}
```

策略文件最多 64 KiB、64 个命名端点。名称允许 ASCII 字母、数字、下划线、短横线，最多 64 个字符。缺少文件、端点重复、协议未知或字段越界会使这份策略不可用。C++ 在构造客户端时读取，Luau 在首次请求时读取，重新创建客户端或重启运行会话后生效。发布时把对应环境的文件放进发行项目根目录。文件对玩家可见，不得包含服务密钥。

| 字段 | 约束 | 默认值 |
| --- | --- | --- |
| `protocol`、`host` | 必填，协议取 `https`、`wss`、`http`、`ws`、`tcp`、`udp`。主机和端口分别填写 | 无 |
| `port` | 1–65535，TCP、UDP 必填 | 加密连接 443，明文 HTTP、WS 80 |
| `allowInsecure` | 明文 HTTP、WS、TCP 和 UDP 必须显式允许。Online 身份与票据接口只接受 HTTPS 或本机 `127.0.0.1`、`::1` 上的 HTTP | false |
| `path` | HTTP 和 WebSocket 的基础路径，以 `/` 开头，不含查询串 | `/` |
| `timeoutMs` | 50–120000。HTTP 为总时限，长连接在建立及收到每条完整应用消息后重新计时。调用方只能缩短时限 | 10000 |
| `maxBytes` | 每个请求正文、普通 HTTP 响应或单条消息 1–1048576 字节，UDP 至多 65507 | 65536，UDP 为 65507 |
| `maxDownloadBytes` | 分块下载总限额 1–67108864 字节 | 1048576 |
| `concurrency` | 同一客户端访问该服务的操作数 1–16。每个客户端合计不超过 16 | 4 |
| `reconnects` | WebSocket 断线、连接失败或超时后重试 0–3 次，间隔为 100、200、400 毫秒 | 0 |

每个操作的收发队列各限制为 32 条、2 MiB。发送队列满时 `Send` 返回 false，接收队列满时工作线程等待消费，超时返回 `Backpressure`。WebSocket 使用系统保活，尽可能设置 15 秒间隔。保活帧不会重置应用消息超时，低频订阅需要相应提高 `timeoutMs` 或由服务定期推送应用层心跳。

## Luau

在系统、关卡或实体脚本回调内启动请求。正数句柄表示已受理。同步拒绝时返回 0，可立即调用同一服务表的 `LastError()`，不会收到异步回调。参数类型错误会抛出脚本错误。

```luau
local function received(e)
    if not e.done then return end
    if e.ok then
        print(e.status, e.data)
    else
        print(e.error, e.status)
    end
end

local id = Http.Request("news", {
    path = "/bulletin?lang=zh",
    method = "GET",
    headers = "Accept: application/json",
    timeoutMs = 3000,
}, received)
if id == 0 then print(Http.LastError()) end

local channel = WebSocket.Connect("push", {
    data = '{"action":"subscribe","topic":"news"}',
}, function(e)
    if e.event == "Message" then print(e.data) end
    if e.done then print(e.error) end
end)
-- 取消 HTTP 用 Http.Cancel(id)，结束订阅用 WebSocket.Close(channel)。
```

- `Http.Request(service, options, callback)` 支持 GET、HEAD、POST、PUT、PATCH 和 DELETE。GET、HEAD 不接受正文。使用 `data` 传文本或包含零字节的字符串。设置 `stream=true` 会连续收到 `Chunk` 数据，最终 `Finished` 的 `data` 为空。下载由调用方逐块消费，不允许脚本指定任意本地文件。
- `path` 在配置路径下追加。路径段仅允许可打印 ASCII，拒绝双斜线、点开头的段、百分号编码、反斜线、片段和绝对 URL。查询串可用百分号编码。请求头最多 4096 字节，多行以 CRLF 分隔，可用 `Accept`、`Content-Type`、`Authorization`、`If-None-Match`、`Range` 与 `X-*`。禁用自动重定向、身份协商和 Cookie。HTTP 不自动重试。
- `WebSocket.Connect(service, options, callback)` 可用 `data` 指定每次连接成功后发送的订阅消息。重连会重发该订阅，业务发送不会自动重放。文本消息默认使用 UTF-8，二进制用 `binary=true`。
- `Stream.Connect(service, options, callback)` 每帧为 4 字节无符号大端长度和恰好对应的正文。半包会等待补齐，中途关闭为 `Protocol`。`Datagram.Open(service, options, callback)` 只向指定对端发送并从该对端接收，保留每个报文的边界，包括空报文。两者的 `data` 可指定初始消息。
- 三种通道均支持 `Send(id, data, binary?)`、`Close(id)`、`Cancel(id)`。本地关闭成功的终态是 `None`，主动取消是 `Cancelled`。重复关闭、重复取消、跨脚本所有者操作或消息超限返回 false。先处理 `Open` 再发送有助于区分未连上和队列已满。

所有异步回调收到事件表，字段有 `id`、`event`、`done`、`ok`、`error`、`status`、`data`、`binary`、`sent`、`received` 和 `elapsedMs`。事件为 `Open`、`Message`、`Progress`、`Chunk`、`Reconnecting` 或 `Finished`。只有 `Finished` 是终态。正文收发字节数不含帧头。HTTP 非 2xx 返回 `HttpStatus` 并保留状态码和有界错误正文。其他错误包括 `Denied`、`Invalid`、`Busy`、`TooLarge`、`Cancelled`、`Timeout`、`Resolve`、`Connect`、`Certificate`、`Disconnected`、`Protocol`、`Backpressure` 和 `Internal`。

## 自托管和兼容后台

`Online.<操作>(json, callback, service?)` 向命名 HTTP 服务的 `/v1/<操作>` 发送 POST，最后一个参数默认是 `online`。正文为 JSON 对象字符串，响应原文在 `e.data`。对象响应同时转换成 `e.json`，数组从 1 开始，JSON null 映射为 nil。限制嵌套深度 16，超过 4096 个值时只保留原文。示例给出临时身份接入。

```luau
Online.Guest('{"name":"visitor"}', function(e)
    if not e.done then return end
    if e.ok and e.json then
        -- 将短期 token 保存在内存，按后台契约带到后续 JSON 请求。
        print(e.json.playerId)
    else
        print(e.error, e.status)
    end
end)
```

Luau 提供 `Guest`、`Capabilities`、`CreateRoom`、`ListRooms`、`JoinRoom`、`Invite`、`SetReady`、`Kick`、`Leave`、`FindMatch`、`Cancel`、`Poll` 和 `Signal`。除 `Guest` 与 `Capabilities` 外，自托管接口需要正文中的 `token`。`Online.Cancel(json, callback)` 请求后台取消匹配，`Online.Abort(id)` 只取消本地 HTTP 操作。注册专服、心跳、下线和消费入场票据由受信进程负责。第三方项目后台可实现相同路由和对象格式。

## C++

```cpp
#include "World/Network/ServiceClient.h"

using namespace World::Network;

struct News
{
    ServiceClient client;
    NetOperation pending = 0;

    void Start()
    {
        ServiceRequest request;
        request.Service = "news";
        request.Target = "/bulletin?lang=zh";
        pending = client.Start(request, [](const ServiceEvent& e, void* owner) {
            if (e.Notice != ServiceNotice::Finished) return;
            auto& news = *static_cast<News*>(owner);
            news.pending = 0;
            // 在这里消费 e.Data 的 e.Size 字节。需要保留时复制数据。
        }, this);
    }

    void Tick() { client.Pump(); }
    void Stop() { client.Shutdown(); }
};
```

所有客户端方法在所属线程调用。构造、`Pump` 和 `Shutdown` 应与场景生命周期配对。请求参数在 `Start` 返回前复制，回调上下文由调用方保活。原生端使用 `ServiceKind::Online` 时将 `Target` 设为操作名，`Data` 和 `Size` 提供 JSON 对象。使用 `Shutdown` 后再释放回调上下文、卸载 Game DLL 或销毁虚拟机。正常操作只产生一个终态，作用域销毁与客户端关闭会丢弃尚未派发的回调。每次 `Pump` 每个操作至多派发 8 个事件。

## 验证

在已构建的 Windows 测试目录运行 `ctest -C Debug -R "^World\.NetServices$" --output-on-failure`。测试使用独立进程的本机 HTTP、WebSocket、TCP 和 UDP 服务，使用仓库已有的不受信测试证书检查 HTTPS 和 WSS 的拒绝行为。不会修改用户项目或系统证书库。已受信公网 TLS、异地在线后台和真实平台登录需要另行验证。

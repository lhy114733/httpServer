# HTTP 协议层

[返回项目首页](../../README.md) · [服务端示例](../../examples/server.cc) · [客户端示例](../../examples/client.cc)

`core/http` 将 TCP 字节流转换为 HTTP 消息，管理每条连接上的请求和响应。业务代码通过一个 handler 处理请求，可以在其中按路径分发，也可以接入自己的路由器。

## 模块划分

| 模块 | 职责 |
| --- | --- |
| [message.hpp](message.hpp) | 消息类型、首部容器、正文定界、连接复用和状态码规则 |
| [error.hpp](error.hpp) | 解析结果 `ParseStatus` 和请求、响应各自的错误类型 |
| [RequestDecoder](request_decoder.cc) / [RequestEncoder](request_encoder.cc) | 增量读取请求，或将完整请求一次编码为字节串 |
| [ResponseDecoder](response_decoder.cc) / [ResponseWriter](response_writer.cc) | 增量读取响应，或一次性、分块写出响应 |
| [Server](server.cc) / [ServerSession](detail/server_session.cc) | 适配 TCP 回调，管理每条连接的会话与 [Handler](handler.hpp) |
| [Client](client.cc) | 建立连接、发送单次请求并通过 `Outcome` 返回结果 |
| [picohttpparser](third_party/picohttpparser.h) | 解析请求行、响应状态行和首部 |

## 服务端

在 `Start()` 前设置 handler。`Start()` 会阻塞调用线程。以下示例在 8080 端口监听，将连接分配给 4 个 I/O 工作线程。

```cpp
#include "core/http/server.hpp"

#include <memory>

int main()
{
    http::Server server(8080, 4);
    server.SetHandler([](const http::Request &request,
                         std::shared_ptr<http::ResponseWriter> writer,
                         Eventloop *) -> http::CancelCallback {
        if (request.Path() == "/healthz")
        {
            writer->Write(http::Response::Json(R"({"ok":true})"));
            return {};
        }

        writer->Write(http::Response::Status(404, "not found\n"));
        return {};
    });
    server.Start();
}
```

### 同步、异步与流式响应

同步或异步决定 **handler 返回时响应是否已完成**。一次性或流式决定 **如何写入响应**。例如，`/stream` 在 handler 返回前写完两个分块，`/async` 则将写入安排到事件循环的任务队列。

- **同步完成** · 调用 `writer->Write(response)`，或在最后一段正文写完后调用 `Finish()`，然后返回空的 `CancelCallback`。
- **异步完成** · 返回非空的 `CancelCallback`，保留 `writer`，在连接所属的事件循环中完成响应。如果工作在其他线程执行，用 `loop->QueueInLoop(...)` 投递写入操作。客户端在响应完成前断开时，会话会调用取消回调。
- **中途失败** · 调用 `Abort()`。分块响应不会补写结束块，会话会关闭连接。

需要异步使用请求字段时，先复制所需数据，避免保留会话内的 `Request` 引用或指向其内容的 `string_view`。

以下代码可放在 HTTP/1.1 的 GET 请求处理分支中。

```cpp
http::HeaderMap headers;
headers.Add("Content-Type", "text/event-stream");
writer->WriteHeader(200, "OK", headers, http::BodyMode::kChunked);
constexpr char event[] = "data: hello\n\n";
writer->WriteChunk(event, sizeof(event) - 1);
writer->Finish();
return {};
```

使用 `BodyMode::kFixed` 时，向 `WriteHeader` 传入正文长度，随后用 `WriteBody` 写入。调用方要保证实际字节数与声明一致。对 204 和 304，使用 `Write(Response::Empty(...))` 或显式指定 `BodyMode::kNone`。

### 会话状态机

[Server::OnConnected](server.cc) 将 `shared_ptr<ServerSession>` 存入 `Connection` 的 `std::any` 上下文。会话通过 `weak_ptr` 引用连接，异步完成回调也只弱引用会话，避免循环持有。

| [状态](detail/server_session.hpp) | 触发条件 | [会话处理](detail/server_session.cc) |
| --- | --- | --- |
| `kParsing` | 收到数据 | `OnData` 按解码器报告的字节数推进读指针。请求完整后进入 `kResponding`，解析失败则发送错误并关闭 |
| `kResponding` | 当前响应尚未结束 | 暂停解析下一条请求，后续数据保留在连接的输入缓冲区 |
| `kResponding` | 响应正常结束且允许复用 | `FinishResponse` 清理当前请求，回到 `kParsing`。若缓冲区还有数据，将解析任务排入事件循环 |
| `kClosed` | 连接断开、响应中止或不允许复用 | 停止解析，不再调用 handler。断开时取消仍在进行的异步工作 |

**同步完成为什么要等 handler 返回？** `Write()` 内部会调用 `Finish()`，handler 在这之后仍可能读取 `request`。会话等 handler 返回后再清理请求，只为尚未完成的异步响应注册完成回调。

同一连接上的请求按顺序处理。假设一次读取同时收到 `/async` 和 `/healthz`，第二条请求要等第一条响应完成后才会进入 handler。排队继续解析也避免了连续同步请求造成递归调用。主动关闭时，会话先进入 `kClosed`，再调用 TCP 层的 `Shutdown()`，防止关闭期间的读回调触发新的请求。

### 错误处理

| 情况 | 行为 |
| --- | --- |
| 请求格式错误或 `Content-Length` 非法 | 返回 400 并关闭 |
| 请求体或请求头超过字节上限 | 分别返回 413 或 431 并关闭 |
| 请求使用不支持的 `Transfer-Encoding` | 返回 501 并关闭 |
| 未设置 handler，或 handler 在发送响应头前抛出异常 | 返回 500 并关闭 |
| handler 返回空回调，且未开始响应 | 补发 500，按请求的 Keep-Alive 规则决定是否复用 |
| 已发头但未完成，handler 抛出异常或返回空回调 | 中止响应并关闭，避免再写一份响应头 |

## 客户端

构造参数分别指定事件循环、HTTP `Host` 使用的主机和端口、实际 TCP 连接的 IPv4 地址和端口。事件循环需要覆盖客户端的整个生命周期。

```cpp
#include "core/http/client.hpp"
#include "core/net/eventloop.hpp"

#include <cstdio>
#include <cstdlib>
#include <utility>

int main()
{
    Eventloop loop;
    http::Client client(&loop, "127.0.0.1", 8080, "127.0.0.1", 8080);

    http::ClientHandler handler;
    handler.on_headers = [](const http::Response &response) {
        std::printf("status=%d\n", response.status);
    };
    handler.on_body = [](const char *data, std::size_t len) {
        std::fwrite(data, 1, len, stdout);
    };
    handler.on_complete = [](http::Outcome outcome) {
        if (!outcome)
        {
            std::fprintf(stderr, "error: %s\n", outcome.error.c_str());
            std::exit(1);
        }
        std::exit(0);
    };

    if (!client.Get("/healthz", std::move(handler))) return 2;
    loop.Start();
}
```

- 每个 `Client` 只发起一次请求。`Send`、`Get`、`Head` 和 `Post` 的返回值表示请求是否已发起。重复发起请求或缺少 `on_complete` 时返回 `false`。
- 请求完成或失败时调用一次 `on_complete`，主动 `Cancel()` 会放弃后续回调。`Outcome` 表示传输和解析结果，HTTP 状态码另看 `outcome->status`。
- 设置 `on_body` 后，解码器逐块交付正文。省略该回调时，可在完成回调中读取 `outcome->body`。示例中的 `std::exit` 用于结束独立命令行程序。

## 消息与编解码

```cpp
http::Request request;
request.method = "POST";
request.target = "/echo";
request.body = "hello";
request.headers.Set("Content-Type", "text/plain");

http::Response response = http::Response::Json(R"({"ok":true})");
response.Set("X-Trace-Id", "abc");
```

`Path()` 去掉查询串，`Query(key)` 返回未经 URL 解码的原始值，`HeaderOr` 可指定默认值。请求编码器负责生成 `Host`、`Content-Length` 和 `Connection`。响应写入器根据正文模式和连接状态生成相应首部。

### 增量解析

`Parse` 接收当前缓冲区的全部未读字节。以下示例用 `std::string_view bytes` 表示未读区间。每次调用后按 `used` 推进读指针。首部不完整时，`used` 可能为零，需要保留原数据并在追加新字节后用同一个解码器重试。

```cpp
http::RequestDecoder decoder;
std::size_t used = 0;
auto status = decoder.Parse(bytes, used);
bytes.remove_prefix(used);
if (status == http::ParseStatus::kComplete)
{
    http::Request request = decoder.TakeRequest();
}
```

`TakeRequest()` 和 `TakeResponse()` 会移出消息并重置解码器。解析响应前可按需设置首部、正文回调和 HEAD 标志。以下示例使用 `<cstdio>` 输出状态码和正文。

```cpp
http::ResponseDecoder decoder;
decoder.SetHeadersSink([](const http::Response &response) {
    std::printf("status=%d\n", response.status);
});
decoder.SetBodySink([](const char *data, std::size_t len) {
    std::fwrite(data, 1, len, stdout);
});
decoder.SetExpectNoBody(method == "HEAD");
```

响应支持 `Content-Length`、chunked 和 EOF 定界。连接结束时调用 `OnEof()`，定长或分块正文未收完整会报告 `kTruncated`。请求体只支持按 `Content-Length` 完整缓冲。

默认请求头和响应头各限 16 KiB，请求体限 8 MiB，缓冲响应体限 64 MiB。设置正文回调后，响应体不受该缓冲上限约束。更多信息见[项目构建与运行](../../README.md#快速开始)和[协议范围与限制](../../README.md#协议范围与限制)。

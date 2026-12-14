# httpServer · C++17 异步 TCP 网络库与 HTTP/1.1 框架

基于 Linux 多 Reactor 模型实现 TCP 服务端和客户端，在其上提供 HTTP/1.1 增量解析、长连接、异步请求处理和流式响应。网络层参考 Muduo 的线程模型，HTTP 层使用 picohttpparser 解析起始行和首部。

**本机回环实测** · 服务端绑定 4 个逻辑 CPU，wrk 单独绑核，128 条目标长连接请求 `GET /healthz`，三轮吞吐量中位数为 **83.5 万请求/秒**，P99 延迟中位数为 **0.321 ms**。[查看测试条件和复现步骤](#性能测试)

## 快速开始

需要 Linux、C99 和 C++17 编译器、CMake 3.16+、pthread。仓库已包含 [picohttpparser](core/http/third_party/)。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/server_example 8080 4
```

[示例服务端](examples/server.cc) 的两个参数依次为端口和 I/O 工作线程数，默认值为 `8080` 和 `2`。服务监听 `0.0.0.0`，请在可信网络中运行。在另一个终端执行以下命令。

```bash
./build/client_example 127.0.0.1 8080 /healthz
curl -i http://127.0.0.1:8080/healthz
curl --data-binary 'hello' http://127.0.0.1:8080/echo
curl -N http://127.0.0.1:8080/stream
curl -N http://127.0.0.1:8080/async
```

| 示例接口 | 行为 |
| --- | --- |
| `GET /healthz` | 返回 `{"ok":true}`，正文 11 字节 |
| `POST /echo` | 原样返回请求体，保留请求的 `Content-Type` |
| `GET /stream` | 用 chunked 编码分两块写入 `hello` 和 `world` |
| `GET /async` | 将写入任务投递到当前事件循环，稍后返回 `later` |

构建还会生成 `libhttp.a` 和 `libpico.a`。接入自己的应用可参考 [HTTP 接口与完整示例](core/http/README.md) 和 [客户端示例](examples/client.cc)。

## 架构

```text
主线程     Acceptor → TcpServer → 轮询选择工作线程
                                  │
I/O 线程                       Eventloop ← eventfd 唤醒循环
                                  │
                          Poller / Channel
                                  │
                              Connection
                                  │
HTTP 层                       ServerSession
                                  │
                  RequestDecoder → Handler → ResponseWriter
```

- **线程与事件分发** · [TcpServer](core/net/TcpServer.hpp) 在主循环接收连接，每个工作线程运行一个 [Eventloop](core/net/eventloop.hpp)。连接建立后，所属线程通过水平触发的 `epoll` 处理读写和回调。
- **缓冲与生命周期** · [Connection](core/net/connection.hpp) 分别维护读写缓冲区。跨线程发送时，任务持有连接和数据直到执行。连接释放排到事件分发之后，避免在回调栈中销毁对象。TCP 层还提供可配置的输出高低水位通知和基于 [时间轮](core/net/timerwheel.hpp) 的空闲连接回收。
- **HTTP 会话** · 每条连接通过 `std::any` 持有一个 [ServerSession](core/http/detail/server_session.cc)。同一连接一次处理一个请求，响应完成后再解析缓冲区中的下一条请求，保持流水线响应顺序。详见[会话状态机](core/http/README.md#会话状态机)。
- **异步客户端** · [Client](core/http/client.cc) 通过 TCP 客户端建立连接、发送请求并增量解码响应。调用方可以逐块消费正文，也可以在请求结束后获取完整结果。

## 性能测试

测试于 2026-12-14，使用 Intel Core i7-14650HX、Ubuntu 26.04 / WSL2、GCC 15.2（`-O3 -DNDEBUG`）和 wrk 4.1.0。客户端通过 `127.0.0.1` 访问示例服务，使用 HTTP/1.1 Keep-Alive。以下数据反映本机回环下的短时性能，未计入公网链路、TLS 或数据库开销。

### 128 条长连接下的吞吐量

服务端使用 1 个主线程和 4 个 I/O 线程，整个服务端进程绑定到 4 个逻辑 CPU。服务端、wrk 和测试脚本共用 **4 GiB 的 cgroup 内存上限**，禁用交换空间。wrk 使用 4 个线程，每组预热 4 秒后测 3 轮，每轮 15 秒。吞吐量和 P99 分别取三轮中位数。

| `GET /healthz` | 请求/秒 | P99 | wrk 超时 |
| --- | ---: | ---: | ---: |
| 服务端和 wrk 共用 4 个逻辑 CPU | 492,557 | 6.76 ms | 0 |
| 服务端和 wrk 各用 4 个不同的逻辑 CPU | 835,080 | 0.321 ms | 0 |

第二组中，服务端和 wrk 共使用 8 个逻辑 CPU，三轮吞吐量在 77.6 万至 86.0 万请求/秒之间。

### 并发连接数与尾延迟

以下为单独绑核下的另一组 `GET /healthz` 实验。每个配置重新启动服务并测试 10 秒，包含集中建连阶段。表中列出各配置首轮结果。`-c` 是 wrk 的目标连接数，实际建立的连接数取第 9 秒的采样。

| 目标连接 | 已建立连接 | 请求/秒 | P99 | 服务端 CPU | wrk 超时 |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 32 | 32 | 563,326 | 0.182 ms | 344% | 0 |
| 128 | 128 | 794,392 | 0.390 ms | 391% | 0 |
| 256 | 256 | 798,359 | 0.737 ms | 396% | 0 |
| 512 | 485 | 747,413 | 374.93 ms | 397% | 48 |
| 1,024 | 894 | 765,670 | 573.30 ms | 399% | 119 |

在原版服务上使用 128 条目标连接，各测 10 秒，`POST /echo` 回显 1 KiB 正文达到 614,531 请求/秒，`GET /async` 达到 649,944 请求/秒。

**吞吐量** · 以一个逻辑 CPU 为 100%，从 128 条连接开始，服务端已接近 400% 的上限。另用计时版本在 128 条连接下抽样估算，`send`、`recv`、`epoll_ctl` 和 `epoll_wait` 分别占 I/O 工作线程 CPU 时间的 52.6%、9.6%、8.0% 和 6.1%。这些占比包括系统调用期间的内核工作。

**突发建连** · 当前 [Socket::Listen](core/net/socket.hpp) 的 backlog 仍为 **10**。临时对照版本仅将传给 `listen` 的 backlog 改为 1,024。在 1,024 条目标连接下，第 1 秒已建立的连接从 168 条增至 1,024 条，P99 从 573.30 ms 降至 2.46 ms，超时从 119 次降至 0 次。吞吐量为 752,757 请求/秒，改善主要体现在建连和尾延迟。

### 复现主测试

先完成 Release 构建，停止占用 8080 端口的示例服务。以下命令需要 Bash、用户级 systemd、cgroup v2、`taskset`、`curl` 和 `wrk`。用 `lscpu -e=CPU,CORE` 查看本机拓扑，按可用的逻辑 CPU 编号调整两组绑定。将 `client_cpus` 改为 `0,2,4,6` 可复测共享 CPU 的场景。

```bash
systemd-run --user --scope -p MemoryMax=4G -p MemorySwapMax=0 bash <<'BENCH'
set -eu
server_cpus=0,2,4,6
client_cpus=8,10,12,14
url=http://127.0.0.1:8080/healthz

taskset -c "$server_cpus" ./build/server_example 8080 4 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
sleep 1
test "$(curl -fsS "$url")" = '{"ok":true}'
for duration in 4 15 15 15; do
    taskset -c "$client_cpus" wrk -t4 -c128 -d"${duration}s" --timeout 2s --latency "$url"
done
BENCH
```

忽略首轮预热，记录后三轮的 `Requests/sec` 和延迟分布中的 `99%`，同时检查 `Socket errors` 和非 2xx/3xx 响应。复测突发建连时，每轮重新启动服务，将 `-c128` 改为目标连接数，单轮使用 `-d10s`。用 `ss -lnt` 查看监听队列，比较测试前后 `/proc/net/netstat` 中的 `ListenOverflows` 和 `ListenDrops` 增量。

## 协议范围与限制

- 支持 HTTP/1.0、HTTP/1.1。请求体按 `Content-Length` 读取，响应解码支持定长、chunked 和 EOF 定界。服务端支持 Keep-Alive 与串行 pipelining。
- 默认请求和响应头上限均为 16 KiB，请求体上限 8 MiB，缓冲响应体上限 64 MiB。设置 `on_body` 后由调用方逐块处理响应体。
- 暂不支持 chunked 请求体、请求尾部字段、响应尾部字段输出、`Expect: 100-continue`、1xx 中间响应、Upgrade、WebSocket、CONNECT 隧道、HTTP/2 和 TLS。客户端不提供连接池、自动重定向或 gzip 解压。
- 路由、静态文件、代理和鉴权交给应用层。仓库中的 [examples](examples/) 用于编译和手动验证，尚未集成自动化测试。

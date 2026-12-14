#pragma once

#include "error.hpp"
#include "message.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

class Eventloop;

namespace http
{

struct Outcome
{
    bool ok = false;
    Response response;
    std::string error;

    explicit operator bool() const { return ok; }
    const Response &operator*() const { return response; }
    const Response *operator->() const { return &response; }
};

struct ClientHandler
{
    std::function<void(const Response &)> on_headers;      // 可选
    std::function<void(const char *, std::size_t)> on_body; // 可选；设置后 body 不再累加
    std::function<void(Outcome)> on_complete;               // 必填
};

// HTTP 协议客户端。
//
// 一个 Client 只处理一条请求；Send 立刻返回，结果通过 on_complete 回调。
// 没有 keep-alive 连接池，没有 TLS，也不跟随 redirect。
class Client
{
public:
    Client(Eventloop *loop,
           std::string host, std::uint16_t host_port,
           std::string connect_ip, std::uint16_t connect_port,
           Limits limits = kResponseLimits);
    ~Client();

    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;

    bool Send(const Request &request, ClientHandler handler, int timeout_sec = 3);

    bool Get(std::string_view path, ClientHandler handler);
    bool Head(std::string_view path, ClientHandler handler);
    bool Post(std::string_view path, std::string body,
              std::string_view content_type, ClientHandler handler);

    // 主动放弃；不触发 on_complete。
    void Cancel();

private:
    struct Impl;
    std::shared_ptr<Impl> _impl;
};

} // namespace http

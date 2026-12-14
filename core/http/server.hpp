#pragma once

#include "detail/server_session.hpp"
#include "handler.hpp"
#include "message.hpp"
#include "../net/TcpServer.hpp"

#include <cstdint>
#include <memory>
#include <utility>

namespace http
{

// HTTP 协议服务端。
//
// 只做协议：监听、解析请求、调用一个 handler、写响应、keep-alive。
// 不包含 routing、静态文件、鉴权等应用逻辑。
class Server
{
public:
    Server(std::uint16_t port, int threads, Limits limits = kRequestLimits);

    // 必须在 Start() 之前设置；Start() 之后新连接会拿到新 handler，
    // 已有连接仍持有旧 handler 的拷贝。
    void SetHandler(Handler handler);

    void Start();

private:
    void OnConnected(const std::shared_ptr<Connection> &conn);
    void OnMessage(const std::shared_ptr<Connection> &conn, Buffer *in);
    void OnClosed(const std::shared_ptr<Connection> &conn);

    TcpServer _tcp;
    Handler _handler;
    Limits _limits;
};

} // namespace http

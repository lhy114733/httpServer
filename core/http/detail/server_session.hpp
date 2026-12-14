#pragma once

#include "../handler.hpp"
#include "../message.hpp"
#include "../request_decoder.hpp"
#include "../response_writer.hpp"

#include <memory>

class Buffer;
class Connection;

namespace http
{

// 一条 TCP 连接上的 HTTP 协议状态机。
//
// 只负责：解析请求、调用 handler、写响应、keep-alive/pipelining、关闭。
// 不负责 routing、静态文件、业务策略。
class ServerSession : public std::enable_shared_from_this<ServerSession>
{
public:
    ServerSession(std::weak_ptr<Connection> conn, Handler handler, Limits limits);

    void OnData(Buffer *in);
    void OnClosed();

private:
    enum class State
    {
        kParsing,
        kResponding,
        kClosed
    };

    void BeginResponse();
    void FinishResponse(bool completed);
    void WriteErrorAndClose(const Response &response);
    void Shutdown();

    std::weak_ptr<Connection> _conn;
    Handler _handler;
    RequestDecoder _decoder;

    State _state = State::kParsing;
    Request _request;
    std::shared_ptr<ResponseWriter> _writer;
    CancelCallback _cancel;
    Buffer *_pending_buffer = nullptr; // 由 Connection 持有，响应结束后继续解析剩余数据。
};

} // namespace http

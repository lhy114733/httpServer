#include "server_session.hpp"

#include "../../net/buffer.hpp"
#include "../../net/connection.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace http
{

namespace
{

Response InternalServerError()
{
    Response response = Response::Status(500, "internal server error\n");
    response.Set("Content-Type", "text/plain; charset=utf-8");
    return response;
}

Response ErrorResponse(RequestParseError error)
{
    int status = 400;
    std::string body = "bad request\n";

    switch (error)
    {
    case RequestParseError::kHeaderTooLarge:
        status = 431;
        body = "request header too large\n";
        break;
    case RequestParseError::kBodyTooLarge:
        status = 413;
        body = "request body too large\n";
        break;
    case RequestParseError::kUnsupportedTransferEncoding:
        status = 501;
        body = "transfer-encoding not supported\n";
        break;
    case RequestParseError::kBadContentLength:
    case RequestParseError::kMalformed:
    case RequestParseError::kNone:
        break;
    }

    Response response = Response::Status(status, std::move(body));
    response.Set("Content-Type", "text/plain; charset=utf-8");
    return response;
}

ResponseWriter::ByteSink ConnectionSink(std::weak_ptr<Connection> weak)
{
    return [weak](const char *data, std::size_t len) {
        if (auto conn = weak.lock()) conn->Send(data, len);
    };
}

} // namespace

ServerSession::ServerSession(std::weak_ptr<Connection> conn, Handler handler, Limits limits)
    : _conn(std::move(conn)), _handler(std::move(handler)), _decoder(limits)
{
}

void ServerSession::OnData(Buffer *in)
{
    if (in == nullptr || _state == State::kClosed) return;

    _pending_buffer = in;
    if (_state == State::kResponding) return;

    const std::string_view view(in->ReadPositon(), static_cast<std::size_t>(in->AbleReadSpace()));
    std::size_t used = 0;
    const ParseStatus status = _decoder.Parse(view, used);
    in->MoveReadIdx(used);

    if (status == ParseStatus::kNeedMore) return;
    if (status == ParseStatus::kError)
    {
        WriteErrorAndClose(ErrorResponse(_decoder.error()));
        return;
    }

    _request = _decoder.TakeRequest();
    BeginResponse();
}

void ServerSession::BeginResponse()
{
    if (!_handler)
    {
        WriteErrorAndClose(InternalServerError());
        return;
    }

    _state = State::kResponding;
    auto writer = std::make_shared<ResponseWriter>(
        ConnectionSink(_conn), _request.version, _request.keep_alive, _request.method == "HEAD");
    _writer = writer;

    CancelCallback cancel;
    bool handler_failed = false;
    try
    {
        auto conn = _conn.lock();
        cancel = _handler(_request, writer, conn ? conn->GetLoop() : nullptr);
    }
    catch (...)
    {
        handler_failed = true;
    }

    if (_state == State::kClosed)
    {
        if (cancel) cancel();
        return;
    }

    // 同步写完后再收尾，避免 handler 仍在使用的 request 被提前重置。
    if (writer->finished() || writer->aborted())
    {
        FinishResponse(writer->finished());
        return;
    }

    // 写入和 handler 都在同一 loop 上，只有异步响应需要监听后续完成事件。
    if (cancel)
    {
        _cancel = std::move(cancel);
        writer->SetDoneCallback([weak = weak_from_this()](bool completed) {
            if (auto self = weak.lock()) self->FinishResponse(completed);
        });
        return;
    }

    // 未完成的同步响应只能在发头前补 500。异常时同时关闭连接。
    if (writer->header_sent())
    {
        writer->Abort();
    }
    else if (handler_failed)
    {
        WriteErrorAndClose(InternalServerError());
        return;
    }
    else
    {
        writer->Write(InternalServerError());
    }
    FinishResponse(writer->finished());
}

void ServerSession::FinishResponse(bool completed)
{
    if (_state != State::kResponding) return;

    _writer.reset();
    _cancel = {};
    if (!completed || !_request.keep_alive)
    {
        Shutdown();
        return;
    }

    _request = Request{};
    _state = State::kParsing;
    Buffer *pending = std::exchange(_pending_buffer, nullptr);
    if (!pending || pending->AbleReadSpace() == 0) return;

    // 下一条请求排队处理，避免同步响应在同一调用栈里递归解析。
    if (auto conn = _conn.lock())
    {
        conn->GetLoop()->QueueInLoop([self = shared_from_this(), pending]() {
            self->OnData(pending);
        });
    }
}

void ServerSession::WriteErrorAndClose(const Response &response)
{
    ResponseWriter writer(ConnectionSink(_conn), _request.version, false, _request.method == "HEAD");
    writer.Write(response);
    Shutdown();
}

void ServerSession::Shutdown()
{
    // Connection::Shutdown 可能再次触发读回调，先停止解析并丢弃后续请求。
    if (_pending_buffer) _pending_buffer->MoveReadIdx(_pending_buffer->AbleReadSpace());
    OnClosed();
    if (auto conn = _conn.lock()) conn->Shutdown();
}

void ServerSession::OnClosed()
{
    if (_state == State::kClosed) return;
    _state = State::kClosed;
    _pending_buffer = nullptr;

    auto cancel = std::move(_cancel);
    auto writer = std::move(_writer);
    if (cancel) cancel();
    if (writer) writer->Abort();
}

} // namespace http

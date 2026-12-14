#pragma once

#include "error.hpp"
#include "message.hpp"

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace http
{

// 入站 HTTP 响应解码器。
//
// 和 RequestDecoder 的区别：
//   - 解析状态行（status / reason）
//   - body 支持 Content-Length、chunked、读到 EOF
//   - 支持流式 headers/body sink（SSE 用）
//
// 连接关闭时调用 OnEof()，用于判断 EOF 结束的 body 是否完整，以及是否被截断。
class ResponseDecoder
{
public:
    using HeadersSink = std::function<void(const Response &)>;
    using BodySink = std::function<void(const char *, std::size_t)>;

    explicit ResponseDecoder(Limits limits = kResponseLimits);

    // headers 解析完成、body 开始前调用。
    void SetHeadersSink(HeadersSink sink);
    // 设置后 body 不再累加到 Response::body，而是逐块回调。
    void SetBodySink(BodySink sink);
    // HEAD 请求的响应没有 body；调用方在解析前设置。
    void SetExpectNoBody(bool expect);

    ParseStatus Parse(std::string_view bytes, std::size_t &consumed);
    ParseStatus OnEof();

    const Response &GetResponse() const { return _response; }
    Response TakeResponse();

    ResponseParseError error() const { return _error; }
    void Reset();

private:
    enum class State
    {
        kHeaders,
        kBody,
        kChunked,
        kBodyUntilEof,
        kComplete,
        kError
    };

    enum class ChunkState
    {
        kSizeLine,
        kData,
        kDataCrlf,
        kTrailers,
        kDone
    };

    ParseStatus Fail(ResponseParseError error, std::size_t &consumed);
    ParseStatus Fail(ResponseParseError error);
    ParseStatus ParseChunked(std::string_view bytes, std::size_t &used, std::size_t &consumed);
    bool EmitBody(const char *data, std::size_t len);
    void NotifyHeaders();
    void ComputeKeepAlive();
    void ResetChunkedState();

    Limits _limits;

    State _state = State::kHeaders;
    Response _response;
    std::size_t _body_remaining = 0;
    ResponseParseError _error = ResponseParseError::kNone;

    HeadersSink _headers_sink;
    BodySink _body_sink;
    bool _headers_notified = false;
    bool _expect_no_body = false;

    ChunkState _chunk_state = ChunkState::kSizeLine;
    std::size_t _chunk_remaining = 0;
    std::string _chunk_line;
    std::size_t _crlf_seen = 0;
};

} // namespace http

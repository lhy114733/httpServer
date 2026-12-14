#pragma once

#include "message.hpp"

#include <cstddef>
#include <functional>
#include <string_view>

namespace http
{

// 出站 HTTP 响应 writer。
//
// 和 RequestEncoder 的区别：响应 body 支持 chunked/SSE，所以是 streaming 的。
// 同一套 writer 同时覆盖 one-shot（Write(Response)）和 streaming
// （WriteHeader/WriteBody/WriteChunk/Finish）。
class ResponseWriter
{
public:
    using ByteSink = std::function<void(const char *, std::size_t)>;
    using DoneCallback = std::function<void(bool completed)>;

    ResponseWriter(ByteSink sink, Version version, bool keep_alive, bool head_request);

    // one-shot：header + body + Finish。
    void Write(const Response &response);

    void WriteHeader(int status, std::string_view reason,
                     const HeaderMap &headers, BodyMode mode,
                     std::size_t content_length = 0);
    void WriteBody(const char *data, std::size_t len);
    void WriteChunk(const char *data, std::size_t len);
    void Finish(); // chunked 补 0\r\n\r\n
    void Abort();  // 不补终止块，标记 incomplete，由调用方关闭下游

    void SetDoneCallback(DoneCallback callback);

    bool finished() const { return _finished; }
    bool header_sent() const { return _header_sent; }
    bool aborted() const { return _aborted; }

private:
    void Emit(const char *data, std::size_t len);
    void Complete(bool completed);

    ByteSink _sink;
    Version _version;
    bool _keep_alive;
    bool _head_request;

    DoneCallback _done_callback;
    bool _header_sent = false;
    bool _finished = false;
    bool _aborted = false;
    BodyMode _mode = BodyMode::kNone;
};

} // namespace http

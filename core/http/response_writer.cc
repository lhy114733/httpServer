#include "response_writer.hpp"

#include <charconv>
#include <string>
#include <system_error>
#include <utility>

namespace http
{

ResponseWriter::ResponseWriter(ByteSink sink, Version version,
                               bool keep_alive, bool head_request)
    : _sink(std::move(sink)), _version(version),
      _keep_alive(keep_alive), _head_request(head_request)
{
}

void ResponseWriter::Write(const Response &response)
{
    if (_header_sent || _finished || _aborted) return;

    const std::string_view reason = response.reason.empty()
                                        ? StatusText(response.status)
                                        : std::string_view(response.reason);

    const BodyMode mode = IsNoBodyStatus(response.status) ? BodyMode::kNone : BodyMode::kFixed;

    WriteHeader(response.status, reason, response.headers, mode, response.body.size());

    if (!_head_request && mode == BodyMode::kFixed && !response.body.empty())
    {
        WriteBody(response.body.data(), response.body.size());
    }

    Finish();
}

void ResponseWriter::WriteHeader(int status, std::string_view reason,
                                 const HeaderMap &headers, BodyMode mode,
                                 std::size_t content_length)
{
    if (_header_sent || _finished || _aborted) return;

    // HEAD 不能有 body；如果调用方给了 chunked，退化成没有 body 的响应。
    if (_head_request && mode == BodyMode::kChunked) mode = BodyMode::kNone;

    const std::string_view text = reason.empty() ? StatusText(status) : reason;

    std::string out;
    out.reserve(256);

    out += ToString(_version);
    out.push_back(' ');
    out += std::to_string(status);
    out.push_back(' ');
    out.append(text.data(), text.size());
    out += "\r\n";

    for (const Header &header : headers.All())
    {
        if (IsManagedResponseHeader(header.name)) continue;

        out.append(header.name);
        out += ": ";
        out.append(header.value);
        out += "\r\n";
    }

    if (mode == BodyMode::kFixed)
    {
        out += "Content-Length: ";
        out += std::to_string(content_length);
        out += "\r\n";
    }
    else if (mode == BodyMode::kChunked)
    {
        out += "Transfer-Encoding: chunked\r\n";
    }

    out += _keep_alive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
    out += "\r\n";

    _mode = mode;
    _header_sent = true;
    Emit(out.data(), out.size());
}

void ResponseWriter::WriteBody(const char *data, std::size_t len)
{
    if (!_header_sent || _finished || _aborted) return;
    if (_head_request || _mode != BodyMode::kFixed) return;
    if (len > 0) Emit(data, len);
}

void ResponseWriter::WriteChunk(const char *data, std::size_t len)
{
    if (!_header_sent || _finished || _aborted) return;
    if (_head_request || _mode != BodyMode::kChunked) return;
    if (len == 0) return;

    char size_buf[32];
    const auto result = std::to_chars(size_buf, size_buf + sizeof(size_buf), len, 16);
    if (result.ec != std::errc()) return;

    std::string prefix(size_buf, result.ptr);
    prefix += "\r\n";
    Emit(prefix.data(), prefix.size());
    Emit(data, len);
    Emit("\r\n", 2);
}

void ResponseWriter::Finish()
{
    if (_finished || _aborted) return;
    _finished = true;

    if (_header_sent && _mode == BodyMode::kChunked && !_head_request)
    {
        Emit("0\r\n\r\n", 5);
    }

    Complete(true);
}

void ResponseWriter::Abort()
{
    if (_finished || _aborted) return;
    _aborted = true;
    Complete(false);
}

void ResponseWriter::SetDoneCallback(DoneCallback callback)
{
    _done_callback = std::move(callback);
}

void ResponseWriter::Emit(const char *data, std::size_t len)
{
    if (_sink && len > 0) _sink(data, len);
}

void ResponseWriter::Complete(bool completed)
{
    auto callback = std::move(_done_callback);
    _done_callback = {};
    if (callback) callback(completed);
}

} // namespace http

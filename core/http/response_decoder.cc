#include "response_decoder.hpp"

#include "third_party/picohttpparser.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <system_error>
#include <utility>

namespace http
{

namespace
{
constexpr std::size_t kHeaderArraySize = 64;
constexpr std::size_t kMaxLineSize = 4 * 1024;
}

ResponseDecoder::ResponseDecoder(Limits limits) : _limits(limits) {}

void ResponseDecoder::SetHeadersSink(HeadersSink sink)
{
    _headers_sink = std::move(sink);
}

void ResponseDecoder::SetBodySink(BodySink sink)
{
    _body_sink = std::move(sink);
}

void ResponseDecoder::SetExpectNoBody(bool expect)
{
    _expect_no_body = expect;
}

ParseStatus ResponseDecoder::Parse(std::string_view bytes, std::size_t &consumed)
{
    consumed = 0;

    if (_state == State::kError) return ParseStatus::kError;
    if (_state == State::kComplete)
    {
        return Fail(ResponseParseError::kMalformed, consumed);
    }

    std::size_t used = 0;

    if (_state == State::kHeaders)
    {
        if (bytes.empty()) return ParseStatus::kNeedMore;

        int minor_version = 1;
        int status = 0;
        const char *reason = nullptr;
        std::size_t reason_len = 0;

        std::array<phr_header, kHeaderArraySize> headers{};
        std::size_t num_headers = headers.size();

        const int ret = phr_parse_response(
            bytes.data(), bytes.size(),
            &minor_version, &status,
            &reason, &reason_len,
            headers.data(), &num_headers, 0);

        if (ret == -2)
        {
            if (bytes.size() >= _limits.max_header)
            {
                return Fail(ResponseParseError::kHeaderTooLarge, consumed);
            }
            return ParseStatus::kNeedMore;
        }
        if (ret == -1) return Fail(ResponseParseError::kMalformed, consumed);

        const std::size_t header_len = static_cast<std::size_t>(ret);
        if (header_len > _limits.max_header)
        {
            return Fail(ResponseParseError::kHeaderTooLarge, consumed);
        }
        if (minor_version != 0 && minor_version != 1)
        {
            return Fail(ResponseParseError::kMalformed, consumed);
        }

        _response.status = status;
        _response.reason.assign(reason == nullptr ? "" : reason, reason_len);
        _response.version = minor_version == 0 ? Version::kHttp10 : Version::kHttp11;
        _response.headers.Clear();

        for (std::size_t i = 0; i < num_headers; ++i)
        {
            const std::string_view value(
                headers[i].value == nullptr ? "" : headers[i].value,
                headers[i].value_len);

            if (headers[i].name == nullptr)
            {
                if (!_response.headers.AppendToLastValue(value))
                {
                    return Fail(ResponseParseError::kMalformed, consumed);
                }
                continue;
            }

            const std::string_view name(headers[i].name, headers[i].name_len);
            _response.headers.Add(name, value);
        }

        ComputeKeepAlive();
        NotifyHeaders();
        used += header_len;

        if (_expect_no_body || IsNoBodyStatus(status))
        {
            _state = State::kComplete;
            consumed = used;
            return ParseStatus::kComplete;
        }

        const bool has_transfer_encoding = _response.headers.Has("transfer-encoding");
        const bool chunked = _response.headers.HasToken("transfer-encoding", "chunked");

        if (has_transfer_encoding && !chunked)
        {
            return Fail(ResponseParseError::kUnsupportedTransferEncoding, consumed);
        }

        if (chunked)
        {
            _state = State::kChunked;
            ResetChunkedState();
        }
        else
        {
            const std::size_t content_length_count =
                _response.headers.Count("content-length");

            if (content_length_count > 1)
            {
                return Fail(ResponseParseError::kBadContentLength, consumed);
            }

            if (content_length_count == 1)
            {
                const std::string *value = _response.headers.Get("content-length");
                if (value == nullptr) return Fail(ResponseParseError::kBadContentLength, consumed);

                const auto parsed = ParseContentLength(*value);
                if (!parsed) return Fail(ResponseParseError::kBadContentLength, consumed);
                if (_body_sink == nullptr && *parsed > _limits.max_body)
                {
                    return Fail(ResponseParseError::kBodyTooLarge, consumed);
                }

                _body_remaining = *parsed;
                _state = _body_remaining == 0 ? State::kComplete : State::kBody;
            }
            else
            {
                _state = State::kBodyUntilEof;
                _response.keep_alive = false;
            }
        }
    }

    if (_state == State::kComplete)
    {
        consumed = used;
        return ParseStatus::kComplete;
    }

    if (_state == State::kBody)
    {
        const std::size_t available = bytes.size() - used;
        const std::size_t take = std::min(_body_remaining, available);

        if (take > 0 && !EmitBody(bytes.data() + used, take))
        {
            return Fail(ResponseParseError::kBodyTooLarge, consumed);
        }

        used += take;
        _body_remaining -= take;

        if (_body_remaining == 0)
        {
            _state = State::kComplete;
            consumed = used;
            return ParseStatus::kComplete;
        }

        consumed = used;
        return ParseStatus::kNeedMore;
    }

    if (_state == State::kChunked)
    {
        return ParseChunked(bytes, used, consumed);
    }

    if (_state == State::kBodyUntilEof)
    {
        const std::size_t available = bytes.size() - used;
        if (available > 0 && !EmitBody(bytes.data() + used, available))
        {
            return Fail(ResponseParseError::kBodyTooLarge, consumed);
        }
        used += available;
        consumed = used;
        return ParseStatus::kNeedMore;
    }

    consumed = used;
    return ParseStatus::kNeedMore;
}

ParseStatus ResponseDecoder::OnEof()
{
    if (_state == State::kComplete) return ParseStatus::kComplete;
    if (_state == State::kError) return ParseStatus::kError;

    if (_state == State::kBodyUntilEof)
    {
        _state = State::kComplete;
        return ParseStatus::kComplete;
    }

    return Fail(ResponseParseError::kTruncated);
}

Response ResponseDecoder::TakeResponse()
{
    Response response = std::move(_response);
    Reset();
    return response;
}

void ResponseDecoder::Reset()
{
    _response = Response{};
    _state = State::kHeaders;
    _body_remaining = 0;
    _error = ResponseParseError::kNone;
    _headers_notified = false;
    _expect_no_body = false;
    ResetChunkedState();
}

ParseStatus ResponseDecoder::Fail(ResponseParseError error, std::size_t &consumed)
{
    consumed = 0;
    _error = error;
    _state = State::kError;
    return ParseStatus::kError;
}

ParseStatus ResponseDecoder::Fail(ResponseParseError error)
{
    _error = error;
    _state = State::kError;
    return ParseStatus::kError;
}

void ResponseDecoder::NotifyHeaders()
{
    if (_headers_notified) return;
    _headers_notified = true;
    if (_headers_sink) _headers_sink(_response);
}

void ResponseDecoder::ComputeKeepAlive()
{
    _response.keep_alive = ShouldKeepAlive(_response.version, _response.headers);
}

void ResponseDecoder::ResetChunkedState()
{
    _chunk_state = ChunkState::kSizeLine;
    _chunk_remaining = 0;
    _chunk_line.clear();
    _crlf_seen = 0;
}

bool ResponseDecoder::EmitBody(const char *data, std::size_t len)
{
    if (len == 0) return true;

    if (_body_sink)
    {
        _body_sink(data, len);
        return true;
    }

    if (_response.body.size() > _limits.max_body ||
        len > _limits.max_body - _response.body.size())
    {
        return false;
    }

    _response.body.append(data, len);
    return true;
}

ParseStatus ResponseDecoder::ParseChunked(std::string_view bytes,
                                          std::size_t &used,
                                          std::size_t &consumed)
{
    for (;;)
    {
        if (_chunk_state == ChunkState::kSizeLine ||
            _chunk_state == ChunkState::kTrailers)
        {
            if (used >= bytes.size())
            {
                consumed = used;
                return ParseStatus::kNeedMore;
            }

            const std::string_view rest = bytes.substr(used);
            const std::size_t old_size = _chunk_line.size();

            if (old_size > kMaxLineSize + 2)
            {
                return Fail(ResponseParseError::kChunkedError, consumed);
            }

            // CR 和 LF 可能被拆在两次 Parse 调用里，所以拼到 _chunk_line 再找。
            const std::size_t max_copy = kMaxLineSize + 2 - old_size;
            const std::size_t copy_len = std::min(rest.size(), max_copy);
            _chunk_line.append(rest.data(), copy_len);

            const std::size_t pos = _chunk_line.find("\r\n");
            if (pos == std::string::npos)
            {
                if (old_size + rest.size() > kMaxLineSize + 2)
                {
                    return Fail(ResponseParseError::kChunkedError, consumed);
                }
                used = bytes.size();
                consumed = used;
                return ParseStatus::kNeedMore;
            }

            if (pos > kMaxLineSize)
            {
                return Fail(ResponseParseError::kChunkedError, consumed);
            }

            used += pos + 2 - old_size;
            _chunk_line.resize(pos);

            if (_chunk_state == ChunkState::kTrailers)
            {
                if (_chunk_line.empty())
                {
                    _chunk_state = ChunkState::kDone;
                    _state = State::kComplete;
                    consumed = used;
                    return ParseStatus::kComplete;
                }
                // trailer 目前不暴露，读到后丢弃。
                _chunk_line.clear();
                continue;
            }

            // 跳过 chunk extension，只保留 chunk size。
            std::string_view line(_chunk_line);
            const std::size_t semicolon = line.find(';');
            if (semicolon != std::string_view::npos)
            {
                line = line.substr(0, semicolon);
            }
            line = detail::TrimOws(line);

            if (line.empty())
            {
                return Fail(ResponseParseError::kChunkedError, consumed);
            }

            std::uint64_t size = 0;
            const char *begin = line.data();
            const char *end = begin + line.size();
            const auto result = std::from_chars(begin, end, size, 16);

            if (result.ec != std::errc() || result.ptr != end)
            {
                return Fail(ResponseParseError::kChunkedError, consumed);
            }
            if (size > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
            {
                return Fail(ResponseParseError::kChunkedError, consumed);
            }

            _chunk_line.clear();

            if (size == 0)
            {
                _chunk_state = ChunkState::kTrailers;
                continue;
            }

            _chunk_remaining = static_cast<std::size_t>(size);
            _chunk_state = ChunkState::kData;
            continue;
        }

        if (_chunk_state == ChunkState::kData)
        {
            if (_chunk_remaining == 0)
            {
                _chunk_state = ChunkState::kDataCrlf;
                continue;
            }
            if (used >= bytes.size())
            {
                consumed = used;
                return ParseStatus::kNeedMore;
            }

            const std::size_t available = bytes.size() - used;
            const std::size_t take = std::min(_chunk_remaining, available);

            if (!EmitBody(bytes.data() + used, take))
            {
                return Fail(ResponseParseError::kBodyTooLarge, consumed);
            }

            used += take;
            _chunk_remaining -= take;

            if (_chunk_remaining == 0) _chunk_state = ChunkState::kDataCrlf;
            continue;
        }

        if (_chunk_state == ChunkState::kDataCrlf)
        {
            while (_crlf_seen < 2 && used < bytes.size())
            {
                const char expected = _crlf_seen == 0 ? '\r' : '\n';
                if (bytes[used] != expected)
                {
                    return Fail(ResponseParseError::kChunkedError, consumed);
                }
                ++used;
                ++_crlf_seen;
            }

            if (_crlf_seen < 2)
            {
                consumed = used;
                return ParseStatus::kNeedMore;
            }

            _crlf_seen = 0;
            _chunk_state = ChunkState::kSizeLine;
            continue;
        }
    }
}

} // namespace http

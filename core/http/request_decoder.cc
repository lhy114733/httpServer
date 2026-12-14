#include "request_decoder.hpp"

#include "third_party/picohttpparser.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>
#include <utility>

namespace http
{

namespace
{
constexpr std::size_t kHeaderArraySize = 64;
}

RequestDecoder::RequestDecoder(Limits limits) : _limits(limits) {}

ParseStatus RequestDecoder::Parse(std::string_view bytes, std::size_t &consumed)
{
    consumed = 0;

    if (_state == State::kError) return ParseStatus::kError;
    if (_state == State::kComplete)
    {
        // 调用方忘了 TakeRequest/Reset；不能把下一条请求静默丢掉。
        return Fail(RequestParseError::kMalformed, consumed);
    }

    std::size_t used = 0;

    if (_state == State::kHeaders)
    {
        if (bytes.empty()) return ParseStatus::kNeedMore;

        const char *method = nullptr;
        const char *target = nullptr;
        std::size_t method_len = 0;
        std::size_t target_len = 0;
        int minor_version = 1;

        std::array<phr_header, kHeaderArraySize> headers{};
        std::size_t num_headers = headers.size();

        // last_len 传 0：pico 是无状态的，每次从 bytes 头重新扫 header。
        const int ret = phr_parse_request(
            bytes.data(), bytes.size(),
            &method, &method_len,
            &target, &target_len,
            &minor_version,
            headers.data(), &num_headers, 0);

        if (ret == -2)
        {
            if (bytes.size() >= _limits.max_header)
            {
                return Fail(RequestParseError::kHeaderTooLarge, consumed);
            }
            return ParseStatus::kNeedMore;
        }
        if (ret == -1) return Fail(RequestParseError::kMalformed, consumed);

        const std::size_t header_len = static_cast<std::size_t>(ret);
        if (header_len > _limits.max_header)
        {
            return Fail(RequestParseError::kHeaderTooLarge, consumed);
        }
        if (minor_version != 0 && minor_version != 1)
        {
            return Fail(RequestParseError::kMalformed, consumed);
        }

        _request.method.assign(method, method_len);
        _request.target.assign(target, target_len);
        _request.version = minor_version == 0 ? Version::kHttp10 : Version::kHttp11;
        _request.headers.Clear();

        for (std::size_t i = 0; i < num_headers; ++i)
        {
            const std::string_view value(
                headers[i].value == nullptr ? "" : headers[i].value,
                headers[i].value_len);

            if (headers[i].name == nullptr)
            {
                if (!_request.headers.AppendToLastValue(value))
                {
                    return Fail(RequestParseError::kMalformed, consumed);
                }
                continue;
            }

            const std::string_view name(headers[i].name, headers[i].name_len);
            _request.headers.Add(name, value);
        }

        const bool has_transfer_encoding = _request.headers.Has("transfer-encoding");
        const std::size_t content_length_count = _request.headers.Count("content-length");

        if (has_transfer_encoding && content_length_count > 0)
        {
            return Fail(RequestParseError::kBadContentLength, consumed);
        }
        if (has_transfer_encoding)
        {
            return Fail(RequestParseError::kUnsupportedTransferEncoding, consumed);
        }
        if (content_length_count > 1)
        {
            return Fail(RequestParseError::kBadContentLength, consumed);
        }

        std::size_t body_len = 0;
        if (content_length_count == 1)
        {
            const std::string *value = _request.headers.Get("content-length");
            if (value == nullptr) return Fail(RequestParseError::kBadContentLength, consumed);

            const auto parsed = ParseContentLength(*value);
            if (!parsed) return Fail(RequestParseError::kBadContentLength, consumed);
            body_len = *parsed;
            if (body_len > _limits.max_body)
            {
                return Fail(RequestParseError::kBodyTooLarge, consumed);
            }
        }

        _request.keep_alive = ShouldKeepAlive(_request.version, _request.headers);
        _body_remaining = body_len;
        used += header_len;
        _state = _body_remaining == 0 ? State::kComplete : State::kBody;
    }

    if (_state == State::kBody)
    {
        const std::size_t available = bytes.size() - used;
        const std::size_t take = std::min(_body_remaining, available);

        if (take > 0)
        {
            _request.body.append(bytes.data() + used, take);
            used += take;
            _body_remaining -= take;
        }

        if (_body_remaining == 0)
        {
            _state = State::kComplete;
            consumed = used;
            return ParseStatus::kComplete;
        }

        consumed = used;
        return ParseStatus::kNeedMore;
    }

    if (_state == State::kComplete)
    {
        consumed = used;
        return ParseStatus::kComplete;
    }

    consumed = used;
    return ParseStatus::kNeedMore;
}

Request RequestDecoder::TakeRequest()
{
    Request request = std::move(_request);
    Reset();
    return request;
}

void RequestDecoder::Reset()
{
    _request = Request{};
    _state = State::kHeaders;
    _body_remaining = 0;
    _error = RequestParseError::kNone;
}

ParseStatus RequestDecoder::Fail(RequestParseError error, std::size_t &consumed)
{
    consumed = 0;
    _error = error;
    _state = State::kError;
    return ParseStatus::kError;
}

} // namespace http

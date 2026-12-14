#pragma once

#include "error.hpp"
#include "message.hpp"

#include <cstddef>
#include <string_view>

namespace http
{

// 入站 HTTP 请求解码器。
//
// 用法：
//   RequestDecoder decoder;
//   std::size_t used = 0;
//   auto status = decoder.Parse(bytes, used);
//   if (status == ParseStatus::kComplete) {
//       Request request = decoder.TakeRequest();
//   }
//
// Parse 只消费传进来的 bytes；调用方用 consumed 推进自己的读指针。
// TakeRequest 会移出 Request 并重置解码器，之后可以继续解析下一条请求。
class RequestDecoder
{
public:
    explicit RequestDecoder(Limits limits = kRequestLimits);

    ParseStatus Parse(std::string_view bytes, std::size_t &consumed);

    const Request &GetRequest() const { return _request; }
    Request TakeRequest();

    RequestParseError error() const { return _error; }
    void Reset();

private:
    enum class State
    {
        kHeaders,
        kBody,
        kComplete,
        kError
    };

    ParseStatus Fail(RequestParseError error, std::size_t &consumed);

    Limits _limits;
    State _state = State::kHeaders;
    Request _request;
    std::size_t _body_remaining = 0;
    RequestParseError _error = RequestParseError::kNone;
};

} // namespace http

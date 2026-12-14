#pragma once

#include <string_view>

// 解析状态和错误词汇。
//
// 错误分三类，互不复用名字：
//   - ParseStatus / RequestParseError / ResponseParseError：decoder 的错误
//   - client.hpp 的 Outcome：client 的成功/失败结果
//   - Response::status：应用层 HTTP 状态码
namespace http
{

enum class ParseStatus
{
    kNeedMore,
    kComplete,
    kError
};

enum class RequestParseError
{
    kNone,
    kMalformed,                   // 400
    kHeaderTooLarge,              // 431
    kBodyTooLarge,                // 413
    kUnsupportedTransferEncoding, // 501
    kBadContentLength             // 400
};

enum class ResponseParseError
{
    kNone,
    kMalformed,
    kHeaderTooLarge,
    kBodyTooLarge,
    kBadContentLength,
    kUnsupportedTransferEncoding,
    kChunkedError,
    kTruncated
};

inline std::string_view ToString(RequestParseError error)
{
    switch (error)
    {
    case RequestParseError::kNone: return "none";
    case RequestParseError::kMalformed: return "malformed request";
    case RequestParseError::kHeaderTooLarge: return "request header too large";
    case RequestParseError::kBodyTooLarge: return "request body too large";
    case RequestParseError::kUnsupportedTransferEncoding: return "transfer-encoding not supported";
    case RequestParseError::kBadContentLength: return "bad content-length";
    }
    return "unknown request parse error";
}

inline std::string_view ToString(ResponseParseError error)
{
    switch (error)
    {
    case ResponseParseError::kNone: return "none";
    case ResponseParseError::kMalformed: return "malformed response";
    case ResponseParseError::kHeaderTooLarge: return "response header too large";
    case ResponseParseError::kBodyTooLarge: return "response body too large";
    case ResponseParseError::kBadContentLength: return "bad content-length";
    case ResponseParseError::kUnsupportedTransferEncoding: return "transfer-encoding not supported";
    case ResponseParseError::kChunkedError: return "malformed chunked body";
    case ResponseParseError::kTruncated: return "truncated response";
    }
    return "unknown response parse error";
}

} // namespace http

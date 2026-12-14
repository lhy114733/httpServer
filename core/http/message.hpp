#pragma once

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// HTTP 消息值 + framing 规则。
//
// 这个文件不做 I/O、不解析、不序列化；只定义：
//   - HeaderMap / Request / Response / Version / BodyMode
//   - body 定界、hop-by-hop、keep-alive 这些协议规则
//
// decoder、encoder、writer、session 都调用这里的规则，避免各养一份。
namespace http
{

enum class Version
{
    kHttp10,
    kHttp11
};

enum class BodyMode
{
    kNone,
    kFixed,
    kChunked
};

struct Limits
{
    std::size_t max_header;
    std::size_t max_body;
};

inline constexpr Limits kRequestLimits{16 * 1024, 8 * 1024 * 1024};
inline constexpr Limits kResponseLimits{16 * 1024, 64 * 1024 * 1024};

inline std::string_view ToString(Version version)
{
    return version == Version::kHttp10 ? "HTTP/1.0" : "HTTP/1.1";
}

inline std::optional<Version> ParseVersion(std::string_view text)
{
    if (text == "HTTP/1.0") return Version::kHttp10;
    if (text == "HTTP/1.1") return Version::kHttp11;
    return std::nullopt;
}

namespace detail
{

inline char ToLowerAscii(char c)
{
    if (c >= 'A' && c <= 'Z') return static_cast<char>(c - 'A' + 'a');
    return c;
}

inline std::string ToLowerAscii(std::string_view text)
{
    std::string result;
    result.reserve(text.size());
    for (char c : text) result.push_back(ToLowerAscii(c));
    return result;
}

inline std::string_view TrimOws(std::string_view text)
{
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
    {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
    {
        text.remove_suffix(1);
    }
    return text;
}

inline bool EqualsIgnoreCase(std::string_view left, std::string_view right)
{
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i)
    {
        if (ToLowerAscii(left[i]) != ToLowerAscii(right[i])) return false;
    }
    return true;
}

inline bool ContainsToken(std::string_view value, std::string_view token)
{
    for (;;)
    {
        const std::size_t comma = value.find(',');
        const std::string_view item = TrimOws(value.substr(0, comma));
        if (EqualsIgnoreCase(item, token)) return true;
        if (comma == std::string_view::npos) return false;
        value.remove_prefix(comma + 1);
    }
}

} // namespace detail

struct Header
{
    std::string name;  // 统一小写
    std::string value; // 已去掉首尾 OWS
};

class HeaderMap
{
public:
    void Add(std::string_view name, std::string_view value)
    {
        _headers.push_back(Header{
            detail::ToLowerAscii(name),
            std::string(detail::TrimOws(value))});
    }

    void Set(std::string_view name, std::string_view value)
    {
        Remove(name);
        Add(name, value);
    }

    const std::string *Get(std::string_view name) const
    {
        const std::string lower = detail::ToLowerAscii(name);
        for (const Header &header : _headers)
        {
            if (header.name == lower) return &header.value;
        }
        return nullptr;
    }

    std::string_view GetOr(std::string_view name, std::string_view fallback) const
    {
        const std::string *value = Get(name);
        return value != nullptr ? std::string_view(*value) : fallback;
    }

    std::vector<std::string> GetAll(std::string_view name) const
    {
        const std::string lower = detail::ToLowerAscii(name);
        std::vector<std::string> values;
        for (const Header &header : _headers)
        {
            if (header.name == lower) values.push_back(header.value);
        }
        return values;
    }

    bool Has(std::string_view name) const { return Get(name) != nullptr; }

    bool HasToken(std::string_view name, std::string_view token) const
    {
        const std::string lower = detail::ToLowerAscii(name);
        for (const Header &header : _headers)
        {
            if (header.name == lower && detail::ContainsToken(header.value, token))
            {
                return true;
            }
        }
        return false;
    }

    std::size_t Count(std::string_view name) const
    {
        const std::string lower = detail::ToLowerAscii(name);
        std::size_t count = 0;
        for (const Header &header : _headers)
        {
            if (header.name == lower) ++count;
        }
        return count;
    }

    void Remove(std::string_view name)
    {
        const std::string lower = detail::ToLowerAscii(name);
        _headers.erase(
            std::remove_if(_headers.begin(), _headers.end(),
                           [&lower](const Header &header) {
                               return header.name == lower;
                           }),
            _headers.end());
    }

    // pico 遇到 obs-fold 续行时 name == nullptr，把 value 拼到上一个 header。
    bool AppendToLastValue(std::string_view value)
    {
        if (_headers.empty()) return false;
        value = detail::TrimOws(value);
        _headers.back().value.push_back(' ');
        _headers.back().value.append(value.data(), value.size());
        return true;
    }

    const std::vector<Header> &All() const { return _headers; }

    std::size_t size() const { return _headers.size(); }
    bool empty() const { return _headers.empty(); }
    void Clear() { _headers.clear(); }

private:
    std::vector<Header> _headers;
};

struct Request
{
    std::string method;
    std::string target;
    Version version = Version::kHttp11;
    HeaderMap headers;
    std::string body;
    bool keep_alive = true;

    // 去掉 query 的路径部分（不做 URL 解码）。
    std::string_view Path() const
    {
        const std::size_t pos = target.find('?');
        if (pos == std::string::npos) return std::string_view(target);
        return std::string_view(target.data(), pos);
    }

    // 取 query 参数，值原样返回（不做 URL 解码）。
    std::optional<std::string_view> Query(std::string_view key) const
    {
        const std::size_t pos = target.find('?');
        if (pos == std::string::npos) return std::nullopt;

        std::string_view query(target.data() + pos + 1, target.size() - pos - 1);
        while (!query.empty())
        {
            const std::size_t amp = query.find('&');
            const std::string_view pair = query.substr(0, amp);
            const std::size_t eq = pair.find('=');

            if (pair.substr(0, eq) == key)
            {
                if (eq == std::string_view::npos) return std::string_view{};
                return pair.substr(eq + 1);
            }

            if (amp == std::string_view::npos) break;
            query.remove_prefix(amp + 1);
        }
        return std::nullopt;
    }

    std::string_view HeaderOr(std::string_view name, std::string_view fallback) const
    {
        return headers.GetOr(name, fallback);
    }

    std::string VersionString() const { return std::string(ToString(version)); }
};

struct Response
{
    int status = 200;
    std::string reason;
    Version version = Version::kHttp11;
    HeaderMap headers;
    std::string body;
    bool keep_alive = true;

    static Response Text(std::string body,
                         std::string_view content_type = "text/plain; charset=utf-8")
    {
        Response response;
        response.SetContent(std::move(body), content_type);
        return response;
    }

    static Response Html(std::string body)
    {
        return Text(std::move(body), "text/html; charset=utf-8");
    }

    static Response Json(std::string body)
    {
        return Text(std::move(body), "application/json; charset=utf-8");
    }

    static Response Status(int status_code, std::string body = {})
    {
        Response response(status_code);
        response.body = std::move(body);
        return response;
    }

    static Response Empty(int status_code) { return Response(status_code); }

    Response() = default;
    explicit Response(int status_code) : status(status_code) {}

    Response &Set(std::string_view name, std::string_view value)
    {
        headers.Set(name, value);
        return *this;
    }

    Response &SetContent(std::string new_body, std::string_view content_type)
    {
        body = std::move(new_body);
        headers.Set("Content-Type", content_type);
        return *this;
    }

    Response &SetStatus(int status_code)
    {
        status = status_code;
        return *this;
    }

    std::string_view HeaderOr(std::string_view name, std::string_view fallback) const
    {
        return headers.GetOr(name, fallback);
    }

    std::string VersionString() const { return std::string(ToString(version)); }
};

inline bool IsNoBodyStatus(int status_code)
{
    return (status_code >= 100 && status_code < 200) ||
           status_code == 204 || status_code == 304;
}

inline std::optional<std::size_t> ParseContentLength(std::string_view value)
{
    value = detail::TrimOws(value);
    if (value.empty()) return std::nullopt;

    std::uint64_t parsed = 0;
    const char *begin = value.data();
    const char *end = begin + value.size();
    const auto result = std::from_chars(begin, end, parsed);

    if (result.ec != std::errc() || result.ptr != end) return std::nullopt;
    if (parsed > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(parsed);
}

inline bool IsHopByHopHeader(std::string_view name)
{
    return name == "connection" ||
           name == "keep-alive" ||
           name == "proxy-connection" ||
           name == "proxy-authorization" ||
           name == "transfer-encoding" ||
           name == "te" ||
           name == "trailer" ||
           name == "upgrade";
}

inline bool IsManagedRequestHeader(std::string_view name)
{
    return IsHopByHopHeader(name) ||
           name == "host" ||
           name == "content-length";
}

inline bool IsManagedResponseHeader(std::string_view name)
{
    return name == "content-length" ||
           name == "transfer-encoding" ||
           name == "connection";
}

inline bool ShouldKeepAlive(Version version, const HeaderMap &headers)
{
    const bool close = headers.HasToken("connection", "close");
    if (version == Version::kHttp11) return !close;
    return headers.HasToken("connection", "keep-alive") && !close;
}

inline std::string_view StatusText(int status)
{
    switch (status)
    {
    case 100: return "Continue";
    case 101: return "Switching Protocols";
    case 102: return "Processing";
    case 103: return "Early Hints";
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 203: return "Non-Authoritative Information";
    case 204: return "No Content";
    case 205: return "Reset Content";
    case 206: return "Partial Content";
    case 300: return "Multiple Choices";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 307: return "Temporary Redirect";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 406: return "Not Acceptable";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 410: return "Gone";
    case 411: return "Length Required";
    case 412: return "Precondition Failed";
    case 413: return "Payload Too Large";
    case 414: return "URI Too Long";
    case 415: return "Unsupported Media Type";
    case 416: return "Range Not Satisfiable";
    case 417: return "Expectation Failed";
    case 418: return "I'm a teapot";
    case 421: return "Misdirected Request";
    case 422: return "Unprocessable Entity";
    case 426: return "Upgrade Required";
    case 428: return "Precondition Required";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 451: return "Unavailable For Legal Reasons";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    case 505: return "HTTP Version Not Supported";
    case 507: return "Insufficient Storage";
    case 508: return "Loop Detected";
    case 511: return "Network Authentication Required";
    default: return "Unknown";
    }
}

} // namespace http

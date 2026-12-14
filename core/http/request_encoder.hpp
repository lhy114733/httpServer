#pragma once

#include "message.hpp"

#include <string>
#include <string_view>

namespace http
{

struct RequestEncodeOptions
{
    // 写进 Host 头；为空时使用 request.headers 里的 host。
    std::string_view host;
    bool keep_alive = false;
};

// 出站 HTTP 请求序列化器。
//
// one-shot by contract：请求 body 是全缓冲的，不支持 chunked 请求体。
// 只写 Host、Content-Length、Connection，过滤调用方设置的 managed header；
// 不偷偷改 Accept-Encoding 之类的策略 header。
class RequestEncoder
{
public:
    static std::string Encode(const Request &request,
                              const RequestEncodeOptions &options = {});
};

} // namespace http

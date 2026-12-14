#include "request_encoder.hpp"

#include <string>
#include <string_view>

namespace http
{

std::string RequestEncoder::Encode(const Request &request,
                                   const RequestEncodeOptions &options)
{
    const std::string_view method =
        request.method.empty() ? std::string_view("GET") : std::string_view(request.method);
    const std::string_view target =
        request.target.empty() ? std::string_view("/") : std::string_view(request.target);

    std::string host(options.host);
    if (host.empty())
    {
        const std::string *existing = request.headers.Get("host");
        if (existing != nullptr) host = *existing;
    }

    std::string out;
    out.reserve(256 + request.body.size());

    out.append(method.data(), method.size());
    out.push_back(' ');
    out.append(target.data(), target.size());
    out.push_back(' ');
    out.append(ToString(request.version));
    out += "\r\n";

    if (!host.empty())
    {
        out += "Host: ";
        out += host;
        out += "\r\n";
    }

    for (const Header &header : request.headers.All())
    {
        if (IsManagedRequestHeader(header.name)) continue;

        out.append(header.name);
        out += ": ";
        out.append(header.value);
        out += "\r\n";
    }

    out += "Content-Length: ";
    out += std::to_string(request.body.size());
    out += "\r\n";

    out += options.keep_alive ? "Connection: keep-alive\r\n" : "Connection: close\r\n";
    out += "\r\n";
    out.append(request.body);

    return out;
}

} // namespace http

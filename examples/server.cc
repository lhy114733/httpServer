#include "core/http/server.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace
{

http::Response NotFound(const http::Request &request)
{
    http::Response response = http::Response::Status(
        404, "not found: " + std::string(request.Path()) + "\n");
    response.Set("Content-Type", "text/plain; charset=utf-8");
    return response;
}

} // namespace

int main(int argc, char *argv[])
{
    std::uint16_t port = 8080;
    int threads = 2;
    if (argc > 1) port = static_cast<std::uint16_t>(std::atoi(argv[1]));
    if (argc > 2) threads = std::atoi(argv[2]);

    http::Server server(port, threads);
    server.SetHandler([](const http::Request &request,
                         std::shared_ptr<http::ResponseWriter> writer,
                         Eventloop *loop) -> http::CancelCallback {
        if (request.Path() == "/healthz")
        {
            writer->Write(http::Response::Json(R"({"ok":true})"));
            return {};
        }

        if (request.Path() == "/echo" && request.method == "POST")
        {
            http::Response response = http::Response::Text(
                request.body,
                request.HeaderOr("content-type", "application/octet-stream"));
            writer->Write(response);
            return {};
        }

        if (request.Path() == "/async")
        {
            loop->QueueInLoop([writer]() {
                http::HeaderMap headers;
                headers.Add("Content-Type", "text/plain; charset=utf-8");
                writer->WriteHeader(200, "OK", headers, http::BodyMode::kChunked);
                writer->WriteChunk("later\n", 6);
                writer->Finish();
            });
            return [] {};
        }

        if (request.Path() == "/stream")
        {
            http::HeaderMap headers;
            headers.Add("Content-Type", "text/plain; charset=utf-8");
            writer->WriteHeader(200, "OK", headers, http::BodyMode::kChunked);
            writer->WriteChunk("hello\n", 6);
            writer->WriteChunk("world\n", 6);
            writer->Finish();
            return {};
        }

        writer->Write(NotFound(request));
        return {};
    });

    std::printf("HTTP server listening on 0.0.0.0:%u, threads=%d\n", port, threads);
    server.Start();
    return 0;
}

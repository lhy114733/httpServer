#include "core/http/client.hpp"
#include "core/net/eventloop.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

int main(int argc, char *argv[])
{
    const std::string host = argc > 1 ? argv[1] : "127.0.0.1";
    const std::uint16_t port = argc > 2 ? static_cast<std::uint16_t>(std::atoi(argv[2])) : 8080;
    const std::string path = argc > 3 ? argv[3] : "/healthz";

    Eventloop loop;
    http::Client client(&loop, host, port, host, port);

    http::ClientHandler handler;
    handler.on_complete = [](http::Outcome outcome) {
        if (!outcome)
        {
            std::fprintf(stderr, "error: %s\n", outcome.error.c_str());
            std::exit(1);
        }
        std::printf("status=%d\n%s", outcome->status, outcome->body.c_str());
        std::exit(0);
    };

    if (!client.Get(path, std::move(handler)))
    {
        std::fprintf(stderr, "failed to start request\n");
        return 2;
    }

    loop.Start();
    return 0;
}

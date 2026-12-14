#include "server.hpp"

#include <any>
#include <functional>
#include <memory>
#include <utility>

namespace http
{

Server::Server(std::uint16_t port, int threads, Limits limits)
    : _tcp(port, threads), _limits(limits)
{
    _tcp.SetConnectedCallback(std::bind(&Server::OnConnected, this, std::placeholders::_1));
    _tcp.SetMessageCallback(std::bind(&Server::OnMessage, this,
                                       std::placeholders::_1, std::placeholders::_2));
    _tcp.SetClosedCallback(std::bind(&Server::OnClosed, this, std::placeholders::_1));
}

void Server::SetHandler(Handler handler)
{
    _handler = std::move(handler);
}

void Server::Start()
{
    _tcp.Start();
}

void Server::OnConnected(const std::shared_ptr<Connection> &conn)
{
    auto session = std::make_shared<ServerSession>(conn, _handler, _limits);
    conn->SetContext(std::any(session));
}

void Server::OnMessage(const std::shared_ptr<Connection> &conn, Buffer *in)
{
    auto *slot = std::any_cast<std::shared_ptr<ServerSession>>(&conn->GetContext());
    if (slot == nullptr || !*slot)
    {
        conn->Shutdown();
        return;
    }
    (*slot)->OnData(in);
}

void Server::OnClosed(const std::shared_ptr<Connection> &conn)
{
    auto *slot = std::any_cast<std::shared_ptr<ServerSession>>(&conn->GetContext());
    if (slot != nullptr && *slot)
    {
        (*slot)->OnClosed();
    }
    conn->SetContext(std::any{});
}

} // namespace http

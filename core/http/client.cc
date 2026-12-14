#include "client.hpp"

#include "request_encoder.hpp"
#include "response_decoder.hpp"
#include "../net/TcpClient.hpp"

#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace http
{

struct Client::Impl : public std::enable_shared_from_this<Client::Impl>
{
    enum class State
    {
        kIdle,
        kConnecting,
        kSending,
        kReceiving,
        kDone
    };

    Impl(Eventloop *loop,
         std::string host, std::uint16_t host_port,
         std::string connect_ip, std::uint16_t connect_port,
         Limits limits)
        : host_header(std::move(host)),
          client(loop, connect_port, connect_ip.empty() ? host_header : connect_ip),
          decoder(limits)
    {
        if (host_port != 80 && host_port != 443)
        {
            host_header += ":";
            host_header += std::to_string(host_port);
        }

    }

    ~Impl()
    {
        if (state != State::kDone) client.Abort();
    }

    void BindCallbacks(const std::weak_ptr<Impl> &weak)
    {
        client.SetConnectedCallback([weak](const std::shared_ptr<Connection> &conn) {
            if (auto self = weak.lock()) self->HandleConnected(conn);
        });
        client.SetMessageCallback([weak](const std::shared_ptr<Connection> &,
                                         Buffer *buffer) {
            if (auto self = weak.lock()) self->HandleMessage(buffer);
        });
        client.SetClosedCallback([weak](const std::shared_ptr<Connection> &) {
            if (auto self = weak.lock()) self->HandleClosed();
        });
        client.SetConnectErrorCallback([weak](int err) {
            if (auto self = weak.lock())
            {
                self->Fail(std::string("connect failed: ") + std::strerror(err));
            }
        });
    }

    void HandleConnected(const std::shared_ptr<Connection> &)
    {
        if (state != State::kConnecting) return;
        state = State::kSending;

        const std::string wire = RequestEncoder::Encode(
            request, RequestEncodeOptions{host_header, false});

        if (!client.Send(wire.data(), wire.size()))
        {
            Fail("send failed");
            return;
        }
        state = State::kReceiving;
    }

    void HandleMessage(Buffer *buffer)
    {
        if (state != State::kReceiving) return;

        const std::string_view view(buffer->ReadPositon(),
                                    static_cast<std::size_t>(buffer->AbleReadSpace()));
        std::size_t used = 0;
        const ParseStatus status = decoder.Parse(view, used);
        buffer->MoveReadIdx(used);

        if (status == ParseStatus::kNeedMore) return;

        if (status == ParseStatus::kError)
        {
            Fail(std::string(ToString(decoder.error())));
            return;
        }

        Finish(false);
    }

    void HandleClosed()
    {
        if (state == State::kReceiving)
        {
            const ParseStatus status = decoder.OnEof();
            if (status == ParseStatus::kComplete)
            {
                Finish(true);
            }
            else if (status == ParseStatus::kError)
            {
                Fail(std::string(ToString(decoder.error())));
            }
            else
            {
                Fail("connection closed before response");
            }
        }
        else if (state == State::kConnecting || state == State::kSending)
        {
            Fail("connection closed before response");
        }
    }

    void Finish(bool from_eof)
    {
        if (state == State::kDone) return;
        state = State::kDone;

        if (!from_eof) client.Abort();

        Outcome outcome;
        outcome.ok = true;
        outcome.response = decoder.TakeResponse();
        Complete(std::move(outcome));
    }

    void Fail(std::string message)
    {
        if (state == State::kDone) return;
        state = State::kDone;
        client.Abort();

        Outcome outcome;
        outcome.ok = false;
        outcome.error = std::move(message);
        Complete(std::move(outcome));
    }

    void Complete(Outcome outcome)
    {
        auto self = shared_from_this();
        ClientHandler completed = std::move(handler);
        handler = {};
        if (completed.on_complete) completed.on_complete(std::move(outcome));
    }

    bool Start(const Request &new_request, ClientHandler new_handler, int timeout_sec)
    {
        if (state != State::kIdle) return false;
        if (!new_handler.on_complete) return false;

        request = new_request;
        handler = std::move(new_handler);
        decoder.Reset();
        decoder.SetExpectNoBody(request.method == "HEAD");

        if (handler.on_headers)
        {
            decoder.SetHeadersSink([this](const Response &response) {
                if (handler.on_headers) handler.on_headers(response);
            });
        }
        else
        {
            decoder.SetHeadersSink({});
        }

        if (handler.on_body)
        {
            decoder.SetBodySink([this](const char *data, std::size_t len) {
                if (handler.on_body) handler.on_body(data, len);
            });
        }
        else
        {
            decoder.SetBodySink({});
        }

        state = State::kConnecting;
        client.Connect(timeout_sec);
        return true;
    }

    std::string host_header;
    TcpClient client;
    ResponseDecoder decoder;
    Request request;
    ClientHandler handler;
    State state = State::kIdle;
};

Client::Client(Eventloop *loop,
               std::string host, std::uint16_t host_port,
               std::string connect_ip, std::uint16_t connect_port,
               Limits limits)
{
    auto impl = std::make_shared<Impl>(loop, std::move(host), host_port,
                                       std::move(connect_ip), connect_port, limits);
    impl->BindCallbacks(impl);
    _impl = std::move(impl);
}

Client::~Client() = default;

bool Client::Send(const Request &request, ClientHandler handler, int timeout_sec)
{
    return _impl->Start(request, std::move(handler), timeout_sec);
}

bool Client::Get(std::string_view path, ClientHandler handler)
{
    Request request;
    request.method = "GET";
    request.target = std::string(path);
    return Send(request, std::move(handler));
}

bool Client::Head(std::string_view path, ClientHandler handler)
{
    Request request;
    request.method = "HEAD";
    request.target = std::string(path);
    return Send(request, std::move(handler));
}

bool Client::Post(std::string_view path, std::string body,
                  std::string_view content_type, ClientHandler handler)
{
    Request request;
    request.method = "POST";
    request.target = std::string(path);
    request.body = std::move(body);
    if (!content_type.empty()) request.headers.Set("Content-Type", content_type);
    return Send(request, std::move(handler));
}

void Client::Cancel()
{
    if (_impl->state == Impl::State::kDone) return;
    _impl->state = Impl::State::kDone;
    _impl->handler = {};
    _impl->client.Abort();
}

} // namespace http

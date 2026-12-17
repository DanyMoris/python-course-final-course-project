#include "http_server.h"

#include <boost/asio/dispatch.hpp>

#include <utility>

namespace http_server
{
    void ReportError(beast::error_code ec, std::string_view what)
    {
        server_logging::LogNetworkError(ec.value(), ec.message(), what);
    }

    SessionBase::~SessionBase() = default;

    SessionBase::SessionBase(tcp::socket&& socket)
        : stream_(std::move(socket))
        , client_ip_(ExtractClientIp(stream_.socket()))
    {
    }

    std::string_view SessionBase::GetClientIp() const noexcept
    {
        return client_ip_;
    }

    void SessionBase::Write(HttpResponse&& response)
    {
        auto safe_response = std::make_shared<HttpResponse>(std::move(response));
        auto self = GetSharedThis();

        net::dispatch(stream_.get_executor(), [safe_response, self]()
        {
            std::visit([safe_response, self](auto& response)
            {
                http::async_write(self->stream_, response,
                    [safe_response, self, response_ptr = &response]
                    (beast::error_code ec, std::size_t bytes_written)
                    {
                        self->OnWrite(response_ptr->need_eof(), ec, bytes_written);
                    });
            }, *safe_response);
        });
    }

    std::string SessionBase::ExtractClientIp(const tcp::socket& socket)
    {
        sys::error_code ec;
        const auto endpoint = socket.remote_endpoint(ec);
        if (ec)
        {
            return {};
        }
        return endpoint.address().to_string();
    }

    void SessionBase::Read()
    {
        using namespace std::literals;
        request_ = {};
        stream_.expires_after(30s);
        http::async_read(stream_, buffer_, request_,
            beast::bind_front_handler(&SessionBase::OnRead, GetSharedThis()));
    }

    void SessionBase::OnRead(beast::error_code ec, [[maybe_unused]] std::size_t bytes_read)
    {
        if (ec == http::error::end_of_stream)
        {
            return Close();
        }
        if (ec)
        {
            return ReportError(ec, "read");
        }
        HandleRequest(std::move(request_));
    }

    void SessionBase::OnWrite(bool close, beast::error_code ec, [[maybe_unused]] std::size_t bytes_written)
    {
        if (ec)
        {
            return ReportError(ec, "write");
        }
        if (close)
        {
            return Close();
        }

        Read();
    }

    void SessionBase::Close()
    {
        beast::error_code ec;
        stream_.socket().shutdown(tcp::socket::shutdown_send, ec);
        if (ec)
        {
            ReportError(ec, "Error occurred closing a socket");
        }
    }

    void SessionBase::Run()
    {
        net::dispatch(stream_.get_executor(), beast::bind_front_handler(&SessionBase::Read, GetSharedThis()));
    }

    Session::Session(tcp::socket&& socket, RequestHandler request_handler)
        : SessionBase(std::move(socket))
        , request_handler_(std::move(request_handler))
    {
    }

    std::shared_ptr<SessionBase> Session::GetSharedThis()
    {
        return shared_from_this();
    }

    void Session::HandleRequest(HttpRequest&& request)
    {
        request_handler_(GetClientIp(), std::move(request), [self = shared_from_this()](HttpResponse&& response)
        {
            self->Write(std::move(response));
        });
    }

    Listener::Listener(net::io_context& ioc, const tcp::endpoint& endpoint, RequestHandler request_handler)
        : ioc_(ioc)
        , acceptor_(net::make_strand(ioc))
        , request_handler_(std::move(request_handler))
    {
        acceptor_.open(endpoint.protocol());
        acceptor_.set_option(net::socket_base::reuse_address(true));
        acceptor_.bind(endpoint);
        acceptor_.listen(net::socket_base::max_listen_connections);
    }

    void Listener::Run()
    {
        DoAccept();
    }

    void Listener::DoAccept()
    {
        acceptor_.async_accept(
            net::make_strand(ioc_), beast::bind_front_handler(&Listener::OnAccept, shared_from_this()));
    }

    void Listener::OnAccept(sys::error_code ec, tcp::socket socket)
    {
        if (ec)
        {
            return ReportError(ec, "accept");
        }

        AsyncRunSession(std::move(socket));
        DoAccept();
    }

    void Listener::AsyncRunSession(tcp::socket&& socket)
    {
        std::make_shared<Session>(std::move(socket), request_handler_)->Run();
    }

    void ServeHttp(net::io_context& ioc, const tcp::endpoint& endpoint, RequestHandler handler)
    {
        std::make_shared<Listener>(ioc, endpoint, std::move(handler))->Run();
    }
}  // namespace http_server

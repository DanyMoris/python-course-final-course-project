#pragma once
#include "sdk.h"
// boost.beast будет использовать std::string_view вместо boost::string_view
#define BOOST_BEAST_USE_STD_STRING_VIEW

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include "logger.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

namespace http_server {

namespace net = boost::asio;
using tcp = net::ip::tcp;
namespace beast = boost::beast;
namespace http = beast::http;
namespace sys = boost::system;

using HttpRequest = http::request<http::string_body>;
using HttpResponse = std::variant<http::response<http::empty_body>,
    http::response<http::string_body>, http::response<http::file_body>>;
using ResponseSender = std::function<void(HttpResponse)>;
using RequestHandler = std::function<void(std::string_view, HttpRequest&&, ResponseSender)>;

void ReportError(beast::error_code ec, std::string_view what);

class SessionBase {
protected:
    ~SessionBase();
    explicit SessionBase(tcp::socket&& socket);

    std::string_view GetClientIp() const noexcept;
    void Write(HttpResponse&& response);

    virtual void HandleRequest(HttpRequest&& request) = 0;
    virtual std::shared_ptr<SessionBase> GetSharedThis() = 0;

private:
    beast::tcp_stream stream_;
    beast::flat_buffer buffer_;
    HttpRequest request_;
    std::string client_ip_;

    static std::string ExtractClientIp(const tcp::socket& socket);

    void Read();
    void OnRead(beast::error_code ec, [[maybe_unused]] std::size_t bytes_read);
    void OnWrite(bool close, beast::error_code ec, [[maybe_unused]] std::size_t bytes_written);
    void Close();

public:
    SessionBase(const SessionBase&) = delete;
    SessionBase& operator=(const SessionBase&) = delete;

    void Run();
};

class Session : public SessionBase, public std::enable_shared_from_this<Session> {
private:
    RequestHandler request_handler_;

    std::shared_ptr<SessionBase> GetSharedThis() override;
    void HandleRequest(HttpRequest&& request) override;

public:
    Session(tcp::socket&& socket, RequestHandler request_handler);
};

class Listener : public std::enable_shared_from_this<Listener> {
public:
    Listener(net::io_context& ioc, const tcp::endpoint& endpoint, RequestHandler request_handler);
    void Run();

private:
    net::io_context& ioc_;
    tcp::acceptor acceptor_;
    RequestHandler request_handler_;

    void DoAccept();
    void OnAccept(sys::error_code ec, tcp::socket socket);
    void AsyncRunSession(tcp::socket&& socket);
};

void ServeHttp(net::io_context& ioc, const tcp::endpoint& endpoint, RequestHandler handler);

}  // namespace http_server

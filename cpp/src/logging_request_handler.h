#pragma once

#define BOOST_BEAST_USE_STD_STRING_VIEW

#include "logger.h"
#include <utility>
#include <chrono>
#include <boost/beast/http.hpp>

namespace http_handler
{
    namespace beast = boost::beast;
    namespace http = beast::http;

    template <typename RequestHandler>
    class LoggingRequestHandler
    {
    public:
        explicit LoggingRequestHandler(RequestHandler& decorated) : decorated_{decorated} {}

        LoggingRequestHandler(const LoggingRequestHandler&) = delete;
        LoggingRequestHandler& operator=(const LoggingRequestHandler&) = delete;

        template <typename Body, typename Allocator, typename Send>
        void operator()(std::string_view client_ip, http::request<Body, http::basic_fields<Allocator>>&& req,
            Send&& send)
        {
            const std::string uri(req.target());
            const std::string method(req.method_string());
            const std::string ip(client_ip);

            server_logging::LogRequestReceived(ip, uri, method);
            const auto start_time = std::chrono::steady_clock::now();

            decorated_(std::forward<decltype(req)>(req),
                [this, ip, start_time, send = std::forward<Send>(send)](auto&& response) mutable {
                const auto elapsed_ms  = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - start_time).count();

                    const int status_code = response.result_int();
                    const auto ct_it = response.find(http::field::content_type);
                    const bool has_ct = (ct_it != response.end());
                    const std::string content_type = has_ct ? std::string(ct_it->value()) : std::string{};

                    server_logging::LogResponseSent(ip, elapsed_ms, status_code, content_type, has_ct);

                    send(std::move(response));
            });
        }

    private:
        RequestHandler& decorated_;
    };
}

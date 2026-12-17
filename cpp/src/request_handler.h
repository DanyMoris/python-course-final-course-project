#pragma once

#include "api_handler.h"
#include "http_server.h"

#include <filesystem>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <utility>

namespace http_handler {
    namespace net = boost::asio;
    namespace http = boost::beast::http;
    namespace fs = std::filesystem;

    class RequestHandler : public std::enable_shared_from_this<RequestHandler> {
    public:
        using Strand = net::strand<net::io_context::executor_type>;
        using StringRequest = http::request<http::string_body>;
        using StringResponse = http::response<http::string_body>;
        using FileResponse = http::response<http::file_body>;
        using EmptyResponse = http::response<http::empty_body>;

        explicit RequestHandler(model::Game& game, Strand api_strand, fs::path static_root = "static",
            bool randomize_spawn_points = false, bool automatic_tick_enabled = false,
            fs::path state_file = "game_state.json");

        RequestHandler(const RequestHandler&) = delete;
        RequestHandler& operator=(const RequestHandler&) = delete;

        void Tick(std::chrono::milliseconds delta);

        template <typename Send>
        void operator()(StringRequest&& req, Send&& send) {
            ResponseSender response_sender = [send = std::forward<Send>(send)](Response response) mutable {
                std::visit([&send](auto&& result) {
                    send(std::forward<decltype(result)>(result));
                }, std::move(response));
            };
            HandleRequest(std::move(req), std::move(response_sender));
        }

    private:
        using Response = std::variant<EmptyResponse, StringResponse, FileResponse>;
        using ResponseSender = std::function<void(Response)>;

        fs::path static_root_;
        Strand api_strand_;
        ApiHandler api_handler_;

        void HandleRequest(StringRequest&& req, ResponseSender send);
        [[nodiscard]] Response HandleFileRequest(const StringRequest& req) const;

        static bool IsApiPath(std::string_view path) noexcept;
        static std::string_view StripQuery(std::string_view target) noexcept;
        static std::optional<std::string> UrlDecode(std::string_view encoded);
        static bool IsWithinRoot(const fs::path& candidate, const fs::path& root);
        static std::string_view GetMimeType(const fs::path& file_path);
        static StringResponse MakeTextResponse(http::status status, std::string_view text,
            unsigned http_version, bool keep_alive, std::optional<std::string_view> allow = std::nullopt);
        static StringResponse ReportServerError(unsigned version, bool keep_alive);
    };
}  // namespace http_handler

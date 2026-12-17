#include "request_handler.h"

#include <boost/asio/dispatch.hpp>
#include <boost/json.hpp>

#include <algorithm>
#include <cassert>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <optional>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace http_handler {
    namespace beast = boost::beast;
    namespace http = beast::http;
    namespace sys = boost::system;
    namespace json = boost::json;

    namespace {
        using namespace std::literals::string_view_literals;

        constexpr std::string_view TEXT_PLAIN = "text/plain"sv;
        constexpr std::string_view JSON_CONTENT_TYPE = "application/json"sv;

        RequestHandler::StringResponse MakeJsonErrorResponse(http::status status, std::string_view code,
            std::string_view message, unsigned version, bool keep_alive) {
            RequestHandler::StringResponse response(status, version);
            response.set(http::field::content_type, JSON_CONTENT_TYPE);
            response.body() = json::serialize(json::object{{"code", code}, {"message", message}});
            response.content_length(response.body().size());
            response.keep_alive(keep_alive);
            return response;
        }

        std::string_view ToLowerAscii(std::string_view value, std::string& buffer) {
            buffer.assign(value.begin(), value.end());
            for (char& ch : buffer) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            return buffer;
        }
    }  // namespace

    RequestHandler::RequestHandler(model::Game& game, Strand api_strand, fs::path static_root,
        bool randomize_spawn_points, bool automatic_tick_enabled, fs::path state_file)
        : static_root_{fs::weakly_canonical(std::move(static_root))}
        , api_strand_{std::move(api_strand)}
        , api_handler_{game, randomize_spawn_points, automatic_tick_enabled, std::move(state_file)} {
    }

    void RequestHandler::Tick(std::chrono::milliseconds delta) {
        assert(api_strand_.running_in_this_thread());
        api_handler_.Tick(delta);
    }

    void RequestHandler::HandleRequest(StringRequest&& req, ResponseSender send) {
        const auto version = req.version();
        const auto keep_alive = req.keep_alive();
        const auto path = StripQuery(req.target());

        if (IsApiPath(path)) {
            auto api_handle = [self = shared_from_this(), send = std::move(send), req = std::move(req)]() mutable {
                try {
                    assert(self->api_strand_.running_in_this_thread());
                    send(self->api_handler_.HandleRequest(req));
                } catch (...) {
                    send(self->ReportServerError(req.version(), req.keep_alive()));
                }
            };
            net::dispatch(api_strand_, std::move(api_handle));
            return;
        }

        if (req.method() == http::verb::get || req.method() == http::verb::head) {
            try {
                send(HandleFileRequest(req));
            } catch (...) {
                send(ReportServerError(version, keep_alive));
            }
            return;
        }

        send(MakeTextResponse(http::status::method_not_allowed, "Invalid method",
            version, keep_alive, "GET, HEAD"sv));
    }

    RequestHandler::Response RequestHandler::HandleFileRequest(const StringRequest& req) const {
        const auto method = req.method();
        const auto raw_path = StripQuery(req.target());
        const auto http_version = req.version();
        const auto keep_alive = req.keep_alive();

        const auto decoded_path = UrlDecode(raw_path);
        if (!decoded_path) {
            return MakeTextResponse(http::status::bad_request, "Bad request", http_version, keep_alive);
        }

        std::string_view relative_path = *decoded_path;
        while (!relative_path.empty() && relative_path.front() == '/') {
            relative_path.remove_prefix(1);
        }

        const fs::path candidate = static_root_ / fs::path(relative_path);
        const fs::path resolved = fs::weakly_canonical(candidate);
        if (!IsWithinRoot(resolved, static_root_)) {
            return MakeTextResponse(http::status::bad_request, "Bad request: path outside static root",
                http_version, keep_alive);
        }

        std::error_code file_error;
        fs::path final_path = resolved;
        if (fs::is_directory(final_path, file_error)) {
            final_path = fs::weakly_canonical(final_path / "index.html", file_error);
            if (file_error || !IsWithinRoot(final_path, static_root_)) {
                return MakeTextResponse(http::status::bad_request, "Bad request", http_version, keep_alive);
            }
        }

        if (!fs::exists(final_path, file_error) || !fs::is_regular_file(final_path, file_error)) {
            return MakeTextResponse(http::status::not_found, "File not found", http_version, keep_alive);
        }

        const auto file_size = fs::file_size(final_path, file_error);
        if (file_error) {
            return MakeTextResponse(http::status::not_found, "File not found", http_version, keep_alive);
        }

        const auto mime_type = GetMimeType(final_path);
        if (method == http::verb::head) {
            EmptyResponse response{http::status::ok, http_version};
            response.set(http::field::content_type, mime_type);
            response.content_length(file_size);
            response.keep_alive(keep_alive);
            return response;
        }

        sys::error_code open_error;
        http::file_body::value_type file_body;
        file_body.open(final_path.string().c_str(), beast::file_mode::scan, open_error);
        if (open_error) {
            return MakeTextResponse(http::status::not_found, "File not found", http_version, keep_alive);
        }

        FileResponse response{
            std::piecewise_construct,
            std::make_tuple(std::move(file_body)),
            std::make_tuple(http::status::ok, http_version)
        };
        response.set(http::field::content_type, mime_type);
        response.content_length(file_size);
        response.keep_alive(keep_alive);
        return response;
    }

    bool RequestHandler::IsApiPath(std::string_view path) noexcept {
        return path == "/api"sv || path.starts_with("/api/"sv);
    }

    std::string_view RequestHandler::StripQuery(std::string_view target) noexcept {
        const auto query_position = target.find('?');
        return query_position == std::string_view::npos ? target : target.substr(0, query_position);
    }

    std::optional<std::string> RequestHandler::UrlDecode(std::string_view encoded) {
        std::string result;
        result.reserve(encoded.size());
        for (std::size_t i = 0; i < encoded.size(); ++i) {
            if (encoded[i] != '%') {
                result.push_back(encoded[i]);
                continue;
            }

            if (i + 2 >= encoded.size()) {
                return std::nullopt;
            }
            unsigned int hex_value = 0;
            const auto [end, error] = std::from_chars(encoded.data() + i + 1,
                encoded.data() + i + 3, hex_value, 16);
            if (error != std::errc{} || end != encoded.data() + i + 3) {
                return std::nullopt;
            }
            result.push_back(static_cast<char>(hex_value));
            i += 2;
        }
        return result;
    }

    bool RequestHandler::IsWithinRoot(const fs::path& candidate, const fs::path& root) {
        return std::mismatch(root.begin(), root.end(), candidate.begin(), candidate.end()).first == root.end();
    }

    std::string_view RequestHandler::GetMimeType(const fs::path& file_path) {
        if (!file_path.has_extension()) {
            return "application/octet-stream"sv;
        }

        std::string extension_buffer;
        const auto extension = ToLowerAscii(file_path.extension().string(), extension_buffer);
        static const std::unordered_map<std::string_view, std::string_view> mime_types{
            {".htm"sv, "text/html"sv}, {".html"sv, "text/html"sv},
            {".css"sv, "text/css"sv}, {".txt"sv, TEXT_PLAIN},
            {".js"sv, "text/javascript"sv}, {".json"sv, JSON_CONTENT_TYPE},
            {".xml"sv, "application/xml"sv}, {".png"sv, "image/png"sv},
            {".jpg"sv, "image/jpeg"sv}, {".jpe"sv, "image/jpeg"sv},
            {".jpeg"sv, "image/jpeg"sv}, {".gif"sv, "image/gif"sv},
            {".bmp"sv, "image/bmp"sv}, {".ico"sv, "image/vnd.microsoft.icon"sv},
            {".tiff"sv, "image/tiff"sv}, {".tif"sv, "image/tiff"sv},
            {".svg"sv, "image/svg+xml"sv}, {".svgz"sv, "image/svg+xml"sv},
            {".mp3"sv, "audio/mpeg"sv}
        };
        const auto it = mime_types.find(extension);
        return it == mime_types.end() ? "application/octet-stream"sv : it->second;
    }

    RequestHandler::StringResponse RequestHandler::MakeTextResponse(http::status status,
        std::string_view text, unsigned http_version, bool keep_alive,
        std::optional<std::string_view> allow) {
        StringResponse response(status, http_version);
        response.set(http::field::content_type, TEXT_PLAIN);
        response.body() = text;
        response.content_length(text.size());
        response.keep_alive(keep_alive);
        if (allow) {
            response.set(http::field::allow, *allow);
        }
        return response;
    }

    RequestHandler::StringResponse RequestHandler::ReportServerError(unsigned version, bool keep_alive) {
        return MakeJsonErrorResponse(http::status::internal_server_error,
            "internalError", "Internal server error", version, keep_alive);
    }
}  // namespace http_handler

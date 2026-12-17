#pragma once

#include "application.h"
#include "http_server.h"
#include "model.h"

#include <functional>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace http_handler {
    namespace http = boost::beast::http;

    class ApiHandler {
    public:
        using StringRequest = http::request<http::string_body>;
        using StringResponse = http::response<http::string_body>;

        explicit ApiHandler(model::Game& game, bool randomize_spawn_points = false,
            bool automatic_tick_enabled = false, std::filesystem::path state_file = "game_state.json");

        [[nodiscard]] StringResponse HandleRequest(const StringRequest& req) const;
        void Tick(std::chrono::milliseconds delta) const;

    private:
        using RouteHandler = std::function<StringResponse(const StringRequest&, std::string_view)>;

        struct Route {
            std::string path;
            bool exact_match;
            RouteHandler handler;
        };

        model::Game& game_;
        std::vector<Route> routes_;
        app::Application application_;
        bool automatic_tick_enabled_;

        void RegisterRoutes();
        void RegisterMapRoutes();
        void RegisterGameRoutes();
        void RegisterGamePlayerAction();
        void RegisterGameTick();

        static std::optional<std::string_view> TryExtractToken(const StringRequest& request);

        template<typename Fn>
        StringResponse ExecuteAuthorized(Fn&& action, const StringRequest& request, bool head_only = false) const;

        [[nodiscard]] StringResponse HandleMapsRequest(const StringRequest& req) const;
        [[nodiscard]] StringResponse HandleMapRequest(const StringRequest& req, std::string_view map_id) const;
        [[nodiscard]] StringResponse HandleJoinGameRequest(const StringRequest& req);
        [[nodiscard]] StringResponse HandlePlayersGameRequest(const StringRequest& req) const;
        [[nodiscard]] StringResponse HandleGameStateRequest(const StringRequest& req) const;
        [[nodiscard]] StringResponse HandlePlayerAction(const StringRequest& req) const;
        [[nodiscard]] StringResponse HandleGameTickRequest(const StringRequest& req) const;
    };
}  // namespace http_handler
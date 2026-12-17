#include "api_handler.h"

#include <boost/json.hpp>

#include <iomanip>
#include <optional>
#include <random>
#include <sstream>

namespace http_handler {
    namespace json = boost::json;

    namespace {
        using namespace std::literals::string_view_literals;

        constexpr std::string_view JSON_CONTENT_TYPE = "application/json"sv;
        constexpr std::string_view TEXT_CONTENT_TYPE = "text/plain"sv;

        using StringResponse = ApiHandler::StringResponse;

        StringResponse MakeStringResponse(http::status status, std::string_view body, unsigned http_version,
            bool keep_alive, std::string_view content_type, std::optional<std::string_view> allow = std::nullopt) {
            StringResponse response(status, http_version);
            response.set(http::field::content_type, content_type);
            response.body() = body;
            response.content_length(body.size());
            response.keep_alive(keep_alive);
            response.set(http::field::cache_control, "no-cache"sv);
            if (allow) {
                response.set(http::field::allow, *allow);
            }
            return response;
        }

        StringResponse MakeTextResponse(http::status status, std::string_view text, unsigned http_version,
            bool keep_alive, std::optional<std::string_view> allow = std::nullopt) {
            return MakeStringResponse(status, text, http_version, keep_alive, TEXT_CONTENT_TYPE, allow);
        }



        StringResponse MakeJsonResponse(http::status status, std::string_view body, unsigned http_version,
            bool keep_alive, bool head_only = false) {
            return MakeStringResponse(status, head_only ? std::string_view{} : body, http_version,
                keep_alive, JSON_CONTENT_TYPE);
        }



        std::string MakeJsonError(std::string_view code, std::string_view message) {
            return json::serialize(json::object{{"code", code}, {"message", message}});
        }

        StringResponse MakeJsonErrorResponse(http::status status, std::string_view code,
            std::string_view message, unsigned http_version, bool keep_alive,
            std::optional<std::string_view> allow = std::nullopt, bool head_only = false) {
            const auto body = MakeJsonError(code, message);
            auto response = MakeStringResponse(status, head_only ? std::string_view{} : body,
                http_version, keep_alive, JSON_CONTENT_TYPE, allow);
            if (head_only) {
                response.content_length(body.size());
            }
            return response;
        }

        StringResponse MakeResponse(http::status status, const json::value& body,
            unsigned http_version, bool keep_alive, std::optional<std::string_view> allow = std::nullopt,
            bool head_only = false) {
            const auto serialized_body = json::serialize(body);
            auto response = MakeStringResponse(status, head_only ? std::string_view{} : serialized_body,
                http_version, keep_alive, JSON_CONTENT_TYPE, allow);
            if (head_only) {
                response.content_length(serialized_body.size());
            }
            response.set(http::field::cache_control, "no-cache"sv);
            return response;
        }

        StringResponse MakeErrorResponse(http::status status, unsigned http_version, std::string_view code, std::string_view message,
            bool keep_alive, std::optional<std::string_view> allow = std::nullopt, bool head_only = false) {
            auto response = MakeJsonErrorResponse(status,
                code, message, http_version, keep_alive, allow, head_only);
            response.set(http::field::cache_control, "no-cache"sv);
            return response;
        }

        StringResponse MakeInvalidMethodError(unsigned version, bool keep_alive, std::string_view allow)
        {
            return MakeErrorResponse(http::status::method_not_allowed, version, "invalidMethod",
                "Invalid method", keep_alive, allow);
        }

        std::string SerializeMaps(const model::Game& game) {
            json::array maps;
            const auto& game_maps = game.GetMaps();
            maps.reserve(game_maps.size());
            for (const auto& map : game_maps) {
                maps.push_back(json::object{{"id", *map.GetId()}, {"name", map.GetName()}});
            }
            return json::serialize(maps);
        }

        std::optional<std::string> SerializeMapConfig(const model::Game& game, std::string_view id) {
            const model::Map* map = game.FindMap(model::Map::Id{std::string(id)});
            if (!map) {
                return std::nullopt;
            }

            json::object root;
            root["id"] = *map->GetId();
            root["name"] = map->GetName();

            json::array roads;
            const auto& map_roads = map->GetRoads();
            roads.reserve(map_roads.size());
            for (const auto& road : map_roads) {
                json::object road_data;
                const auto start = road.GetStart();
                const auto end = road.GetEnd();
                road_data["x0"] = start.x;
                road_data["y0"] = start.y;
                if (road.IsHorizontal()) {
                    road_data["x1"] = end.x;
                } else {
                    road_data["y1"] = end.y;
                }
                roads.push_back(std::move(road_data));
            }
            root["roads"] = std::move(roads);

            json::array buildings;
            const auto& map_buildings = map->GetBuildings();
            buildings.reserve(map_buildings.size());
            for (const auto& building : map_buildings) {
                const auto& bounds = building.GetBounds();
                buildings.push_back(json::object{
                    {"x", bounds.position.x}, {"y", bounds.position.y},
                    {"w", bounds.size.width}, {"h", bounds.size.height}
                });
            }
            root["buildings"] = std::move(buildings);

            json::array offices;
            const auto& map_offices = map->GetOffices();
            offices.reserve(map_offices.size());
            for (const auto& office : map_offices) {
                const auto position = office.GetPosition();
                const auto offset = office.GetOffset();
                offices.push_back(json::object{
                    {"id", *office.GetId()}, {"x", position.x}, {"y", position.y},
                    {"offsetX", offset.dx}, {"offsetY", offset.dy}
                });
            }
            root["offices"] = std::move(offices);

            return json::serialize(root);
        }

        std::string_view StripQuery(std::string_view target) {
            const auto query_position = target.find('?');
            return query_position == std::string_view::npos ? target : target.substr(0, query_position);
        }

        app::Coordinates ToSpeedVector(app::Speed speed, app::Direction direction) {
            if (speed == 0.0) {
                return {};
            }
            switch (direction) {
                case app::Direction::NORTH:
                    return {0.0, -speed};
                case app::Direction::SOUTH:
                    return {0.0, speed};
                case app::Direction::WEST:
                    return {-speed, 0.0};
                case app::Direction::EAST:
                    return {speed, 0.0};
            }
            return {};
        }

        char ToApiDirection(app::Direction direction) {
            switch (direction) {
                case app::Direction::NORTH:
                    return 'U';
                case app::Direction::SOUTH:
                    return 'D';
                case app::Direction::WEST:
                    return 'L';
                case app::Direction::EAST:
                    return 'R';
            }
            return 'U';
        }
    }  // namespace

    ApiHandler::ApiHandler(model::Game& game, bool randomize_spawn_points, bool automatic_tick_enabled,
        std::filesystem::path state_file)
        : game_{game}
        , application_{game, randomize_spawn_points, std::move(state_file)}
        , automatic_tick_enabled_{automatic_tick_enabled} {
        RegisterRoutes();
    }

    void ApiHandler::RegisterRoutes() {
        routes_.clear();
        RegisterMapRoutes();
        RegisterGameRoutes();
    }

    void ApiHandler::RegisterMapRoutes() {
        routes_.push_back(Route{
            "/api/v1/maps", true,
            [this](const StringRequest& req, std::string_view) {
                return HandleMapsRequest(req);
            }
        });
        routes_.push_back(Route{
            "/api/v1/maps/", false,
            [this](const StringRequest& req, std::string_view map_id) {
                return HandleMapRequest(req, map_id);
            }
        });
    }

    void ApiHandler::RegisterGameRoutes() {
        routes_.push_back(Route{
            "/api/v1/game/join", true,
            [this](const StringRequest& req, std::string_view) {
                return HandleJoinGameRequest(req);
            }
        });

        routes_.push_back(Route{
            "/api/v1/game/players", true,
            [this](const StringRequest& req, std::string_view) {
                return HandlePlayersGameRequest(req);
            }
        });

        routes_.push_back(Route{
            "/api/v1/game/state", true,
            [this](const StringRequest& req, std::string_view) {
                return HandleGameStateRequest(req);
            }
        });
        RegisterGamePlayerAction();
        if (!automatic_tick_enabled_) {
            RegisterGameTick();
        }
    }

    void ApiHandler::RegisterGamePlayerAction() {
        const auto handler = [this](const StringRequest& req, std::string_view) {
            return HandlePlayerAction(req);
        };
        routes_.push_back(Route{"/api/v1/game/player/action", true, handler});
    }

    void ApiHandler::RegisterGameTick() {
        routes_.push_back(Route{
            "/api/v1/game/tick", true,
            [this](const StringRequest& req, std::string_view) {
                return HandleGameTickRequest(req);
            }
        });
    }

    ApiHandler::StringResponse ApiHandler::HandleRequest(const StringRequest& req) const {
        const auto path = StripQuery(req.target());
        for (const auto& route : routes_) {
            if (route.exact_match) {
                if (path == route.path) {
                    return route.handler(req, {});
                }
            } else if (path.starts_with(route.path)) {
                return route.handler(req, path.substr(route.path.size()));
            }
        }

        return MakeErrorResponse(http::status::bad_request, req.version(), "badRequest", "Invalid endpoint",
            req.keep_alive());
    }

    void ApiHandler::Tick(std::chrono::milliseconds delta) const {
        app::ApplicationRequest application_request;
        application_request.time_delta_ms = static_cast<std::uint64_t>(delta.count());
        application_.Route(app::TargetApi::TICK, std::move(application_request));
    }

    std::optional<std::string_view> ApiHandler::TryExtractToken(const StringRequest& req)
    {
        constexpr std::string_view bearer_prefix = "Bearer ";

        const auto authorization = req.find(http::field::authorization);
        if (authorization == req.end())
        {
            return std::nullopt;
        }

        const std::string_view authorization_value{authorization->value().data(), authorization->value().size()};
        if (!authorization_value.starts_with(bearer_prefix))
        {
            return std::nullopt;
        }

        const auto token = authorization_value.substr(bearer_prefix.size());
        if (token.empty() || token.find_first_of(" \t\r\n") != std::string_view::npos)
        {
            return std::nullopt;
        }

        return token;
     }

    template <typename Fn>
    StringResponse ApiHandler::ExecuteAuthorized(Fn&& action, const StringRequest& request, bool head_only) const
    {
        if (request.find(http::field::authorization) == request.end()) {
            return MakeErrorResponse(http::status::unauthorized, request.version(), "invalidToken",
                "Authorization header is required", request.keep_alive(), std::nullopt, head_only);
        }

        const auto token = TryExtractToken(request);
        if (!token) {
            return MakeErrorResponse(http::status::unauthorized, request.version(), "invalidToken",
                "Authorization header is invalid", request.keep_alive(), std::nullopt, head_only);
        }

        return action(std::string_view{*token}, request, head_only);
    }

    StringResponse ApiHandler::HandlePlayerAction(const StringRequest& req) const {
        const auto method = req.method();
        if (method != http::verb::post) {
            return MakeInvalidMethodError(req.version(), req.keep_alive(), "POST");
        }

        const auto content_type = req.find(http::field::content_type);
        if (content_type == req.end() || content_type->value() != JSON_CONTENT_TYPE) {
            return MakeErrorResponse(http::status::bad_request, req.version(), "invalidArgument",
                "Invalid content type", req.keep_alive());
        }

        return ExecuteAuthorized([this](std::string_view token, const StringRequest& request, bool head_only) {
            boost::system::error_code error;
            const auto body = json::parse(request.body(), error);
            if (error || !body.is_object()) {
                return MakeErrorResponse(http::status::bad_request, request.version(), "invalidArgument",
                    "Failed to parse action", request.keep_alive(), std::nullopt, head_only);
            }

            const auto* move_field = body.as_object().if_contains("move");
            if (!move_field || !move_field->is_string()) {
                return MakeErrorResponse(http::status::bad_request, request.version(), "invalidArgument",
                    "Failed to parse action", request.keep_alive(), std::nullopt, head_only);
            }

            const auto& move_json = move_field->as_string();
            const std::string_view move{move_json.data(), move_json.size()};
            app::ApplicationRequest application_request;
            application_request.token = std::string(token);
            if (move == "L") {
                application_request.direction = model::Direction::WEST;
            } else if (move == "R") {
                application_request.direction = model::Direction::EAST;
            } else if (move == "U") {
                application_request.direction = model::Direction::NORTH;
            } else if (move == "D") {
                application_request.direction = model::Direction::SOUTH;
            } else if (!move.empty()) {
                return MakeErrorResponse(http::status::bad_request, request.version(), "invalidArgument",
                    "Failed to parse action", request.keep_alive(), std::nullopt, head_only);
            }

            const auto result = application_.Route(app::TargetApi::ACTION, std::move(application_request));
            if (!std::holds_alternative<app::PlayerActionResult>(result)) {
                return MakeErrorResponse(http::status::unauthorized, request.version(), "unknownToken",
                    "Player token has not been found", request.keep_alive(), std::nullopt, head_only);
            }
            return MakeResponse(http::status::ok, json::object{}, request.version(), request.keep_alive(),
                std::nullopt, head_only);
        }, req);
    }

    StringResponse ApiHandler::HandleGameTickRequest(const StringRequest& req) const {
        if (req.method() != http::verb::post) {
            return MakeInvalidMethodError(req.version(), req.keep_alive(), "POST");
        }

        const auto content_type = req.find(http::field::content_type);
        if (content_type == req.end() || content_type->value() != JSON_CONTENT_TYPE) {
            return MakeErrorResponse(http::status::bad_request, req.version(), "invalidArgument",
                "Invalid content type", req.keep_alive());
        }

        boost::system::error_code error;
        const auto parsed = json::parse(req.body(), error);
        if (error || !parsed.is_object()) {
            return MakeErrorResponse(http::status::bad_request, req.version(), "invalidArgument",
                "Failed to parse tick request JSON", req.keep_alive());
        }

        const auto* time_delta_value = parsed.as_object().if_contains("timeDelta");
        if (!time_delta_value || (!time_delta_value->is_int64() && !time_delta_value->is_uint64())) {
            return MakeErrorResponse(http::status::bad_request, req.version(), "invalidArgument",
                "Failed to parse tick request JSON", req.keep_alive());
        }

        std::uint64_t time_delta_ms = 0;
        if (time_delta_value->is_int64()) {
            const auto signed_time_delta = time_delta_value->as_int64();
            if (signed_time_delta < 0) {
                return MakeErrorResponse(http::status::bad_request, req.version(), "invalidArgument",
                    "Failed to parse tick request JSON", req.keep_alive());
            }
            time_delta_ms = static_cast<std::uint64_t>(signed_time_delta);
        } else {
            time_delta_ms = time_delta_value->as_uint64();
        }

        app::ApplicationRequest application_request;
        application_request.time_delta_ms = time_delta_ms;
        const auto result = application_.Route(app::TargetApi::TICK, std::move(application_request));
        if (!std::holds_alternative<app::TickResult>(result)) {
            return MakeErrorResponse(http::status::bad_request, req.version(), "invalidArgument",
                "Failed to parse tick request JSON", req.keep_alive());
        }
        return MakeResponse(http::status::ok, json::object{}, req.version(), req.keep_alive());
    }

    StringResponse ApiHandler::HandlePlayersGameRequest(const StringRequest& req) const {
        const auto method = req.method();
        const bool head_only = method == http::verb::head;
        if (method != http::verb::get && !head_only) {
            return MakeInvalidMethodError(req.version(), req.keep_alive(), "GET, HEAD"sv);
        }

        return ExecuteAuthorized([this](std::string_view token, const StringRequest& req, bool head_only) {
            app::ApplicationRequest application_request;
            application_request.token = std::string(token);
            const auto result = application_.Route(app::TargetApi::LIST_PLAYERS, std::move(application_request));
            const auto* players_on_map = std::get_if<app::PlayerList>(&result);
            if (!players_on_map) {
                return MakeErrorResponse(http::status::unauthorized, req.version(), "unknownToken",
                    "Player token has not been found", req.keep_alive(), std::nullopt, head_only);
            }

            json::object response_body;
            for (const app::Player* player : *players_on_map) {
                response_body[std::to_string(player->GetId())] = json::object{{"name", player->GetName()}};
            }
            return MakeResponse(http::status::ok, response_body, req.version(), req.keep_alive(),
                std::nullopt, head_only);
        }, req, head_only);
    }

    StringResponse ApiHandler::HandleGameStateRequest(const StringRequest& req) const {
        const auto method = req.method();
        const bool head_only = method == http::verb::head;
        if (method != http::verb::get && !head_only) {
            return MakeInvalidMethodError(req.version(), req.keep_alive(), "GET, HEAD"sv);
        }

        return ExecuteAuthorized([this](std::string_view token, const StringRequest& req, bool head_only) {
            app::ApplicationRequest application_request;
            application_request.token = std::string(token);
            const auto result = application_.Route(app::TargetApi::GAME_STATE, std::move(application_request));
            const auto* players = std::get_if<app::PlayerList>(&result);
            if (!players) {
                return MakeErrorResponse(http::status::unauthorized, req.version(), "unknownToken",
                    "Player token has not been found", req.keep_alive(), std::nullopt, head_only);
            }

            json::object response_body;
            for (const app::Player* player : *players) {
                const auto& dog = player->GetDog();
                const auto position = dog.GetPosition();
                const auto speed = ToSpeedVector(dog.GetSpeed(), dog.GetDirection());
                response_body[std::to_string(player->GetId())] = json::object{
                    {"pos", json::array{position.x, position.y}},
                    {"speed", json::array{speed.x, speed.y}},
                    {"dir", std::string(1, ToApiDirection(dog.GetDirection()))}
                };
            }
            return MakeResponse(http::status::ok, json::object{{"players", std::move(response_body)}},
                req.version(), req.keep_alive(), std::nullopt, head_only);
        }, req, head_only);
    }

    ApiHandler::StringResponse ApiHandler::HandleMapsRequest(const StringRequest& req) const {
        const auto method = req.method();
        if (method != http::verb::get && method != http::verb::head) {
            return MakeInvalidMethodError(req.version(), req.keep_alive(), "GET, HEAD");
        }

        return MakeJsonResponse(http::status::ok, SerializeMaps(game_), req.version(),
            req.keep_alive(), method == http::verb::head);
    }

    ApiHandler::StringResponse ApiHandler::HandleMapRequest(const StringRequest& req,
        std::string_view map_id) const {
        const auto method = req.method();
        if (method != http::verb::get && method != http::verb::head) {
            return MakeInvalidMethodError(req.version(), req.keep_alive(), "GET, HEAD");
        }
        if (map_id.empty() || map_id.find('/') != std::string_view::npos) {
            return MakeJsonErrorResponse(http::status::bad_request, "badRequest", "Bad request",
                req.version(), req.keep_alive());
        }

        const auto map_config = SerializeMapConfig(game_, map_id);
        if (!map_config) {
            return MakeJsonErrorResponse(http::status::not_found, "mapNotFound", "Map Not Found",
                req.version(), req.keep_alive());
        }
        return MakeJsonResponse(http::status::ok, *map_config, req.version(), req.keep_alive(),
            method == http::verb::head);
    }

    ApiHandler::StringResponse ApiHandler::HandleJoinGameRequest(const StringRequest& req) {
        const auto version = req.version();
        const auto keep_alive = req.keep_alive();
        if (req.method() != http::verb::post) {
            return MakeInvalidMethodError(req.version(), req.keep_alive(), "POST");
        }

        const auto content_type = req.find(http::field::content_type);
        if (content_type == req.end() || content_type->value() != JSON_CONTENT_TYPE) {
            return MakeErrorResponse(http::status::bad_request, version, "InvalidArgument",
                "Inappropriate content type", keep_alive);
        }

        boost::system::error_code error;
        const auto parsed = json::parse(req.body(), error);
        if (error || !parsed.is_object()) {
            return MakeErrorResponse(http::status::bad_request, version, "InvalidArgument",
                "Join game request parse error", keep_alive);
        }

        const auto& request_data = parsed.as_object();
        const auto* name_value = request_data.if_contains("userName");
        const auto* map_value = request_data.if_contains("mapId");
        if (!name_value || !name_value->is_string() || !map_value || !map_value->is_string()) {
            return MakeResponse(http::status::bad_request,
                json::object{{"code", "invalidArgument"}, {"message", "Join game request parse error"}},
                version, keep_alive);
        }

        const std::string_view user_name = name_value->as_string();
        const std::string_view map_id = map_value->as_string();
        if (user_name.empty()) {
            return MakeResponse(http::status::bad_request,
                json::object{{"code", "invalidArgument"}, {"message", "Invalid name"}},
                version, keep_alive);
        }

        model::Map::Id target_map_id{std::string(map_id)};
        app::ApplicationRequest application_request;
        application_request.player_name = user_name;
        application_request.map_id = std::move(target_map_id);
        const auto result = application_.Route(app::TargetApi::JOIN_GAME, std::move(application_request));
        const auto* joined = std::get_if<app::JoinGameResult>(&result);
        if (!joined) {
            return MakeResponse(http::status::not_found,
                json::object{{"code", "mapNotFound"}, {"message", "Map not found"}},
                version, keep_alive);
        }

        return MakeResponse(http::status::ok,
            json::object{{"authToken", joined->auth_token}, {"playerId", joined->player_id}},
            version, keep_alive);
    }
}  // namespace http_handler
#include "application.h"

#include <boost/json.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace app {
    namespace {
        namespace json = boost::json;

        constexpr double ROAD_HALF_WIDTH = 0.4;

        double ReadNumber(const json::value& value) {
            if (value.is_double()) {
                return value.as_double();
            }
            if (value.is_int64()) {
                return static_cast<double>(value.as_int64());
            }
            if (value.is_uint64()) {
                return static_cast<double>(value.as_uint64());
            }
            throw std::runtime_error("Invalid numeric value in game state");
        }

        std::int64_t ReadInteger(const json::value& value) {
            if (value.is_int64()) {
                return value.as_int64();
            }
            if (value.is_uint64() && value.as_uint64() <=
                static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
                return static_cast<std::int64_t>(value.as_uint64());
            }
            throw std::runtime_error("Invalid integer value in game state");
        }

        const json::value& RequireField(const json::object& object, std::string_view name) {
            const auto* value = object.if_contains(json::string_view{name.data(), name.size()});
            if (!value) {
                throw std::runtime_error("Missing field in game state: " + std::string(name));
            }
            return *value;
        }

        char ToStateDirection(Direction direction) {
            switch (direction) {
                case Direction::NORTH: return 'U';
                case Direction::SOUTH: return 'D';
                case Direction::WEST: return 'L';
                case Direction::EAST: return 'R';
            }
            throw std::runtime_error("Unknown player direction");
        }

        Direction ParseStateDirection(const json::value& value) {
            if (!value.is_string() || value.as_string().size() != 1) {
                throw std::runtime_error("Invalid player direction in game state");
            }
            switch (value.as_string().front()) {
                case 'U': return Direction::NORTH;
                case 'D': return Direction::SOUTH;
                case 'L': return Direction::WEST;
                case 'R': return Direction::EAST;
            }
            throw std::runtime_error("Invalid player direction in game state");
        }

        std::mt19937_64& GetRandomGenerator() {
            static thread_local std::mt19937_64 generator([] {
                std::random_device random_device;
                std::seed_seq seeds{random_device(), random_device(), random_device(), random_device()};
                return std::mt19937_64{seeds};
            }());
            return generator;
        }

        std::optional<double> FindRoadBoundary(const model::Map& map, Position position,
            bool horizontal_movement, bool positive_direction) {
            const double coordinate = horizontal_movement ? position.x : position.y;
            std::vector<std::pair<double, double>> intervals;
            for (const auto& road : map.GetRoads()) {
                const auto start = road.GetStart();
                const auto end = road.GetEnd();
                const double min_x = std::min(start.x, end.x) - ROAD_HALF_WIDTH;
                const double max_x = std::max(start.x, end.x) + ROAD_HALF_WIDTH;
                const double min_y = std::min(start.y, end.y) - ROAD_HALF_WIDTH;
                const double max_y = std::max(start.y, end.y) + ROAD_HALF_WIDTH;

                if (horizontal_movement && position.y >= min_y && position.y <= max_y) {
                    intervals.emplace_back(min_x, max_x);
                } else if (!horizontal_movement && position.x >= min_x && position.x <= max_x) {
                    intervals.emplace_back(min_y, max_y);
                }
            }

            std::sort(intervals.begin(), intervals.end());
            constexpr double EPSILON = 1e-9;
            std::vector<std::pair<double, double>> components;
            for (const auto& [start, end] : intervals) {
                if (components.empty() || start > components.back().second + EPSILON) {
                    components.emplace_back(start, end);
                } else {
                    components.back().second = std::max(components.back().second, end);
                }
            }

            for (const auto& [start, end] : components) {
                if (coordinate >= start - EPSILON && coordinate <= end + EPSILON) {
                    return positive_direction ? end : start;
                }
            }
            return std::nullopt;
        }

        void AdvanceDog(Dog& dog, const model::Map& map, double elapsed_seconds) {
            const double speed = dog.GetSpeed();
            if (speed <= 0.0 || elapsed_seconds <= 0.0) {
                return;
            }

            const Direction direction = dog.GetDirection();
            const bool horizontal = direction == Direction::EAST || direction == Direction::WEST;
            const bool positive = direction == Direction::EAST || direction == Direction::SOUTH;
            const Position position = dog.GetPosition();
            const auto boundary = FindRoadBoundary(map, position, horizontal, positive);
            if (!boundary) {
                dog.SetSpeed(0.0);
                return;
            }

            const double current = horizontal ? position.x : position.y;
            const double distance = speed * elapsed_seconds;
            const double destination = positive ? current + distance : current - distance;
            if ((positive && destination >= *boundary) || (!positive && destination <= *boundary)) {
                Position stopped_position = position;
                if (horizontal) {
                    stopped_position.x = *boundary;
                } else {
                    stopped_position.y = *boundary;
                }
                dog.SetPosition(stopped_position);
                dog.SetSpeed(0.0);
                return;
            }

            Position moved_position = position;
            if (horizontal) {
                moved_position.x = destination;
            } else {
                moved_position.y = destination;
            }
            dog.SetPosition(moved_position);
        }
    }  // namespace

    Player::Player(int id, std::string name, model::Map::Id map_id, Dog dog)
        : id_{id}
        , name_{std::move(name)}
        , map_id_{std::move(map_id)}
        , dog_{std::move(dog)} {
    }

    int Player::GetId() const noexcept {
        return id_;
    }

    const std::string& Player::GetName() const noexcept {
        return name_;
    }

    const model::Map::Id& Player::GetMapId() const noexcept {
        return map_id_;
    }

    const Dog& Player::GetDog() const noexcept {
        return dog_;
    }

    Dog& Player::GetDog() noexcept {
        return dog_;
    }

    ApplicationUseCase::~ApplicationUseCase() = default;

    GameSession::GameSession(const model::Map& map) noexcept
        : map_{&map} {
    }

    const model::Map& GameSession::GetMap() const noexcept {
        return *map_;
    }

    void GameSession::AddPlayer(Player& player) {
        players_.push_back(&player);
    }

    const std::vector<Player*>& GameSession::GetPlayers() const noexcept {
        return players_;
    }

    Players::Registration Players::AddPlayer(std::string name, model::Map::Id map_id, Position position) {
        if (next_player_id_ == std::numeric_limits<int>::max()) {
            throw std::overflow_error("Maximum number of players reached");
        }
        const int player_id = next_player_id_;
        auto player = std::make_unique<Player>(player_id, std::move(name), std::move(map_id),
            Dog{std::to_string(player_id), position});
        Player* player_ptr = player.get();

        Token player_token;
        bool token_inserted = false;
        try {
            do {
                player_token = GenerateAuthToken();
                token_inserted = token_to_player_.emplace(player_token, player_ptr).second;
            } while (!token_inserted);
            players_.push_back(std::move(player));
        } catch (...) {
            if (token_inserted) {
                token_to_player_.erase(player_token);
            }
            throw;
        }

        ++next_player_id_;
        return {player_ptr, std::move(player_token)};
    }

    Player& Players::RestorePlayer(int id, Token token, std::string name, model::Map::Id map_id, Dog dog) {
        if (id < 0 || token.empty() || FindByToken(token) != nullptr) {
            throw std::runtime_error("Invalid or duplicate player in game state");
        }
        for (const auto& player : players_) {
            if (player->GetId() == id) {
                throw std::runtime_error("Duplicate player id in game state");
            }
        }

        auto restored_player = std::make_unique<Player>(id, std::move(name), std::move(map_id), std::move(dog));
        Player* player_ptr = restored_player.get();
        const auto [token_it, inserted] = token_to_player_.emplace(std::move(token), player_ptr);
        if (!inserted) {
            throw std::runtime_error("Duplicate player token in game state");
        }
        try {
            players_.push_back(std::move(restored_player));
        } catch (...) {
            token_to_player_.erase(token_it);
            throw;
        }
        next_player_id_ = std::max(next_player_id_, id + 1);
        return *player_ptr;
    }

    void Players::RemovePlayer(const Player* player) noexcept {
        for (auto it = token_to_player_.begin(); it != token_to_player_.end();) {
            if (it->second == player) {
                it = token_to_player_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = players_.begin(); it != players_.end(); ++it) {
            if (it->get() == player) {
                players_.erase(it);
                return;
            }
        }
    }

    const Player* Players::FindByToken(const Token& token) const noexcept {
        const auto player = token_to_player_.find(token);
        return player == token_to_player_.end() ? nullptr : player->second;
    }

    Player* Players::FindByToken(const Token& token) noexcept {
        const auto player = token_to_player_.find(token);
        return player == token_to_player_.end() ? nullptr : player->second;
    }

    const std::unordered_map<Token, Player*>& Players::GetPlayersByToken() const noexcept {
        return token_to_player_;
    }

    Token Players::GenerateAuthToken() {
        std::uniform_int_distribution<std::uint64_t> distribution;
        std::ostringstream stream;
        stream << std::hex << std::setfill('0')
               << std::setw(16) << distribution(GetRandomGenerator())
               << std::setw(16) << distribution(GetRandomGenerator());
        return stream.str();
    }

    JoinGameUseCase::JoinGameUseCase(const model::Game& game, Players& players, Sessions& sessions,
        bool randomize_spawn_points) noexcept
        : game_{game}
        , players_{players}
        , sessions_{sessions}
        , randomize_spawn_points_{randomize_spawn_points} {
    }

    ApplicationResult JoinGameUseCase::Execute(const ApplicationRequest& request) {
        if (!request.map_id) {
            return std::monostate{};
        }
        auto result = Join(request.player_name, *request.map_id);
        return result ? ApplicationResult{std::move(*result)} : ApplicationResult{std::monostate{}};
    }

    std::optional<JoinGameResult> JoinGameUseCase::Join(std::string name, model::Map::Id map_id) const {
        const model::Map* map = game_.FindMap(map_id);
        if (!map) {
            return std::nullopt;
        }

        const auto session_it = sessions_.find(map_id);
        if (session_it == sessions_.end()) {
            return std::nullopt;
        }

        Position position{};
        if (!map->GetRoads().empty()) {
            if (randomize_spawn_points_) {
                position = SelectRandomPosition(*map);
            } else {
                const auto start = map->GetRoads().front().GetStart();
                position = {static_cast<double>(start.x), static_cast<double>(start.y)};
            }
        }
        auto registration = players_.AddPlayer(std::move(name), map_id, position);
        try {
            session_it->second.AddPlayer(*registration.player);
        } catch (...) {
            players_.RemovePlayer(registration.player);
            throw;
        }
        return JoinGameResult{std::move(registration.auth_token), registration.player->GetId()};
    }

    Position JoinGameUseCase::SelectRandomPosition(const model::Map& map) {
        const auto& roads = map.GetRoads();
        if (roads.empty()) {
            return {};
        }

        std::uniform_int_distribution<std::size_t> road_distribution(0, roads.size() - 1);
        std::uniform_real_distribution<double> point_distribution(0.0, 1.0);
        const auto& road = roads[road_distribution(GetRandomGenerator())];
        const auto start = road.GetStart();
        const auto end = road.GetEnd();
        const double point = point_distribution(GetRandomGenerator());
        return {
            start.x + (end.x - start.x) * point,
            start.y + (end.y - start.y) * point
        };
    }

    PlayerActionUseCase::PlayerActionUseCase(const model::Game& game, Players& players) noexcept
        : game_{game}
        , players_{players} {
    }

    ApplicationResult PlayerActionUseCase::Execute(const ApplicationRequest& request) {
        Player* player = players_.FindByToken(request.token);
        if (!player) {
            return std::monostate{};
        }

        Dog& dog = player->GetDog();
        if (!request.direction) {
            dog.SetSpeed(0.0);
            return PlayerActionResult{};
        }

        const model::Map* map = game_.FindMap(player->GetMapId());
        if (!map) {
            return std::monostate{};
        }

        dog.SetDirection(*request.direction);
        dog.SetSpeed(map->GetDogSpeed());
        return PlayerActionResult{};
    }

    TickGameUseCase::TickGameUseCase(Sessions& sessions) noexcept
        : sessions_{sessions} {
    }

    ApplicationResult TickGameUseCase::Execute(const ApplicationRequest& request) {
        if (!request.time_delta_ms) {
            return std::monostate{};
        }
        const double elapsed_seconds = static_cast<double>(*request.time_delta_ms) / SEC_IN_MSEC;
        for (auto& [map_id, session] : sessions_) {
            (void)map_id;
            const model::Map& map = session.GetMap();
            for (Player* player : session.GetPlayers()) {
                AdvanceDog(player->GetDog(), map, elapsed_seconds);
            }
        }
        return TickResult{};
    }

    ListPlayersUseCase::ListPlayersUseCase(const Players& players, const Sessions& sessions) noexcept
        : players_{players}
        , sessions_{sessions} {
    }

    ApplicationResult ListPlayersUseCase::Execute(const ApplicationRequest& request) {
        const Player* player = players_.FindByToken(request.token);
        if (!player) {
            return std::monostate{};
        }
        const auto session_it = sessions_.find(player->GetMapId());
        if (session_it == sessions_.end()) {
            return std::monostate{};
        }
        const auto& session_players = session_it->second.GetPlayers();
        return PlayerList{session_players.begin(), session_players.end()};
    }

    ListGameStateUseCase::ListGameStateUseCase(const Players& players, const Sessions& sessions) noexcept
        : list_players_use_case_{players, sessions} {
    }

    ApplicationResult ListGameStateUseCase::Execute(const ApplicationRequest& request) {
        return list_players_use_case_.Execute(request);
    }

    Application::Application(const model::Game& game, bool randomize_spawn_points,
        std::filesystem::path state_file)
        : game_{game}
        , state_file_{std::move(state_file)} {
        for (const auto& map : game_.GetMaps()) {
            sessions_.try_emplace(map.GetId(), map);
        }
        LoadState();

        use_cases_.emplace(TargetApi::JOIN_GAME,
            std::make_unique<JoinGameUseCase>(game_, players_, sessions_, randomize_spawn_points));
        use_cases_.emplace(TargetApi::LIST_PLAYERS,
            std::make_unique<ListPlayersUseCase>(players_, sessions_));
        use_cases_.emplace(TargetApi::GAME_STATE,
            std::make_unique<ListGameStateUseCase>(players_, sessions_));
        use_cases_.emplace(TargetApi::ACTION,
            std::make_unique<PlayerActionUseCase>(game_, players_));
        use_cases_.emplace(TargetApi::TICK,
            std::make_unique<TickGameUseCase>(sessions_));
    }

    ApplicationResult Application::Route(TargetApi target, ApplicationRequest request) const {
        const auto use_case = use_cases_.find(target);
        if (use_case == use_cases_.end()) {
            return std::monostate{};
        }
        auto result = use_case->second->Execute(request);
        if (target == TargetApi::JOIN_GAME || target == TargetApi::ACTION || target == TargetApi::TICK) {
            SaveState();
        }
        return result;
    }

    void Application::LoadState() {
        std::error_code filesystem_error;
        if (!std::filesystem::exists(state_file_, filesystem_error)) {
            if (filesystem_error) {
                throw std::filesystem::filesystem_error("Failed to check game state file", state_file_,
                    filesystem_error);
            }
            return;
        }

        std::ifstream input{state_file_, std::ios::binary};
        if (!input) {
            throw std::runtime_error("Failed to open game state file: " + state_file_.string());
        }
        const std::string contents{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
        if (input.bad()) {
            throw std::runtime_error("Failed to read game state file: " + state_file_.string());
        }
        if (contents.empty()) {
            return;
        }

        boost::system::error_code parse_error;
        const auto parsed = json::parse(contents, parse_error);
        if (parse_error || !parsed.is_object()) {
            throw std::runtime_error("Invalid game state file: " + state_file_.string());
        }

        const auto& root = parsed.as_object();
        if (ReadInteger(RequireField(root, "version")) != 1) {
            throw std::runtime_error("Unsupported game state file version: " + state_file_.string());
        }
        const auto& players_value = RequireField(root, "players");
        if (!players_value.is_array()) {
            throw std::runtime_error("Invalid players collection in game state");
        }

        for (const auto& player_value : players_value.as_array()) {
            if (!player_value.is_object()) {
                throw std::runtime_error("Invalid player record in game state");
            }
            const auto& record = player_value.as_object();
            const auto player_id_value = ReadInteger(RequireField(record, "id"));
            if (player_id_value < 0 || player_id_value >= std::numeric_limits<int>::max()) {
                throw std::runtime_error("Invalid player id in game state");
            }
            const auto& name_value = RequireField(record, "name");
            const auto& map_value = RequireField(record, "mapId");
            const auto& token_value = RequireField(record, "token");
            const auto& position_value = RequireField(record, "pos");
            const auto& speed_value = RequireField(record, "speed");
            const auto& direction_value = RequireField(record, "dir");
            if (!name_value.is_string() || !map_value.is_string() || !token_value.is_string() ||
                !position_value.is_array() || position_value.as_array().size() != 2) {
                throw std::runtime_error("Invalid player fields in game state");
            }

            const int player_id = static_cast<int>(player_id_value);
            const auto& name_json = name_value.as_string();
            std::string name{name_json.data(), name_json.size()};
            const auto& map_json = map_value.as_string();
            model::Map::Id map_id{std::string{map_json.data(), map_json.size()}};
            const auto& token_json = token_value.as_string();
            Token token{token_json.data(), token_json.size()};

            if (!game_.FindMap(map_id)) {
                continue;
            }
            const auto session = sessions_.find(map_id);
            if (session == sessions_.end()) {
                continue;
            }

            const auto& position = position_value.as_array();
            Dog dog{std::to_string(player_id), {ReadNumber(position[0]), ReadNumber(position[1])}};
            dog.SetSpeed(ReadNumber(speed_value));
            dog.SetDirection(ParseStateDirection(direction_value));
            Player& restored_player = players_.RestorePlayer(player_id, std::move(token), std::move(name),
                std::move(map_id), std::move(dog));
            session->second.AddPlayer(restored_player);
        }
    }

    void Application::SaveState() const {
        json::array serialized_players;
        for (const auto& [token, player_ptr] : players_.GetPlayersByToken()) {
            const Player& player = *player_ptr;
            const Dog& dog = player.GetDog();
            const Position position = dog.GetPosition();
            serialized_players.emplace_back(json::object{
                {"id", player.GetId()},
                {"name", player.GetName()},
                {"mapId", *player.GetMapId()},
                {"token", token},
                {"pos", json::array{position.x, position.y}},
                {"speed", dog.GetSpeed()},
                {"dir", std::string(1, ToStateDirection(dog.GetDirection()))}
            });
        }

        const auto serialized_state = json::serialize(json::object{
            {"version", 1},
            {"players", std::move(serialized_players)}
        });
        const std::filesystem::path temporary_file = state_file_.string() + ".tmp";
        if (state_file_.has_parent_path()) {
            std::filesystem::create_directories(state_file_.parent_path());
        }
        {
            std::ofstream output{temporary_file, std::ios::binary | std::ios::trunc};
            if (!output) {
                throw std::runtime_error("Failed to write game state file: " + temporary_file.string());
            }
            output << serialized_state;
            output.flush();
            if (!output) {
                throw std::runtime_error("Failed to write game state file: " + temporary_file.string());
            }
        }
        std::filesystem::permissions(temporary_file,
            std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace);
        std::filesystem::rename(temporary_file, state_file_);
    }
}  // namespace app
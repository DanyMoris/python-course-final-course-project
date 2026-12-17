#pragma once

#include "model.h"
#include "tagged.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace app {
    using Token = std::string;

    constexpr double SEC_IN_MSEC = 1000.0;

    using namespace model;

    enum class TargetApi {
        JOIN_GAME,
        LIST_PLAYERS,
        GAME_STATE,
        ACTION,
        TICK,
    };

    struct JoinGameResult {
        Token auth_token;
        int player_id = 0;
    };
    class Player {
    public:
        Player(int id, std::string name, model::Map::Id map_id, Dog dog);

        int GetId() const noexcept;
        const std::string& GetName() const noexcept;
        const model::Map::Id& GetMapId() const noexcept;
        const Dog& GetDog() const noexcept;
        Dog& GetDog() noexcept;

    private:
        int id_ = 0;
        std::string name_;
        model::Map::Id map_id_;
        Dog dog_;
    };

    using PlayerList = std::vector<const Player*>;

    struct ApplicationRequest {
        Token token;
        std::string player_name;
        std::optional<model::Map::Id> map_id;
        std::optional<Direction> direction;
        std::optional<std::uint64_t> time_delta_ms;
    };

    struct PlayerActionResult {};
    struct TickResult {};

    using ApplicationResult = std::variant<std::monostate, JoinGameResult, PlayerList, PlayerActionResult, TickResult>;

    class ApplicationUseCase {
    public:
        virtual ~ApplicationUseCase();
        virtual ApplicationResult Execute(const ApplicationRequest& request) = 0;
    };

    class GameSession {
    public:
        explicit GameSession(const model::Map& map) noexcept;

        const model::Map& GetMap() const noexcept;
        void AddPlayer(Player& player);
        const std::vector<Player*>& GetPlayers() const noexcept;

    private:
        const model::Map* map_;
        std::vector<Player*> players_;
    };

    class Players {
    public:
        struct Registration {
            Player* player;
            Token auth_token;
        };

        Registration AddPlayer(std::string name, model::Map::Id map_id, Position position);
        Player& RestorePlayer(int id, Token token, std::string name, model::Map::Id map_id, Dog dog);
        void RemovePlayer(const Player* player) noexcept;
        const Player* FindByToken(const Token& token) const noexcept;
        Player* FindByToken(const Token& token) noexcept;
        const std::unordered_map<Token, Player*>& GetPlayersByToken() const noexcept;

    private:
        static Token GenerateAuthToken();

        std::vector<std::unique_ptr<Player>> players_;
        std::unordered_map<Token, Player*> token_to_player_;
        int next_player_id_ = 0;
    };

    using Sessions = std::unordered_map<model::Map::Id, GameSession,
        util::TaggedHasher<model::Map::Id>>;

    class JoinGameUseCase : public ApplicationUseCase {
    public:
        JoinGameUseCase(const model::Game& game, Players& players, Sessions& sessions,
            bool randomize_spawn_points) noexcept;
        [[nodiscard]] ApplicationResult Execute(const ApplicationRequest& request) override;

    private:
        [[nodiscard]] std::optional<JoinGameResult> Join(std::string name, model::Map::Id map_id) const;
        static Position SelectRandomPosition(const model::Map& map);

        const model::Game& game_;
        Players& players_;
        Sessions& sessions_;
        bool randomize_spawn_points_;
    };

    class PlayerActionUseCase : public ApplicationUseCase {
    public:
        PlayerActionUseCase(const model::Game& game, Players& players) noexcept;
        ApplicationResult Execute(const ApplicationRequest& request) override;

    private:
        const model::Game& game_;
        Players& players_;
    };

    class TickGameUseCase : public ApplicationUseCase {
    public:
        explicit TickGameUseCase(Sessions& sessions) noexcept;
        ApplicationResult Execute(const ApplicationRequest& request) override;

    private:
        Sessions& sessions_;
    };

    class ListPlayersUseCase : public ApplicationUseCase {
    public:
        ListPlayersUseCase(const Players& players, const Sessions& sessions) noexcept;
        [[nodiscard]] ApplicationResult Execute(const ApplicationRequest& request) override;

    private:
        const Players& players_;
        const Sessions& sessions_;
    };

    class ListGameStateUseCase : public ApplicationUseCase {
    public:
        ListGameStateUseCase(const Players& players, const Sessions& sessions) noexcept;
        [[nodiscard]] ApplicationResult Execute(const ApplicationRequest& request) override;

    private:
        ListPlayersUseCase list_players_use_case_;
    };

    class Application {
    public:
        explicit Application(const model::Game& game, bool randomize_spawn_points = false,
            std::filesystem::path state_file = "game_state.json");
        ApplicationResult Route(TargetApi target, ApplicationRequest request) const;

    private:
        const model::Game& game_;
        Players players_;
        Sessions sessions_;
        std::filesystem::path state_file_;
        std::unordered_map<TargetApi, std::unique_ptr<ApplicationUseCase>> use_cases_;

        void LoadState();
        void SaveState() const;
    };
}  // namespace app

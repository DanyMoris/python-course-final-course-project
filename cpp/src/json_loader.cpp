#include "json_loader.h"


namespace json_loader {
    namespace json = boost::json;

    std::optional<json::value> try_parse(std::string&& config)
    {
        json::error_code ec;
        json::value jv = json::parse(config, ec);
        if (ec)
        {
            std::cerr << "JSON parse error: " << ec.message() << std::endl;
            return std::nullopt;
        }
        return jv;
    }

    void add_roads(const json::array* roads, model::Map& game_map, bool& error_occurred)
    {
        for (const json::value& road_val : *roads)
        {
            auto road = road_val.if_object();
            if (!road) {error_occurred = true; return; }

            bool vertical = false;
            auto x0_val = road->if_contains("x0");
            auto y0_val = road->if_contains("y0");
            auto x1_val = road->if_contains("x1");
            auto y1_val = road->if_contains("y1");
            if (!x0_val || !y0_val || (!x1_val && !y1_val)) {error_occurred = true; return; }
            if (y1_val) vertical = true;

            if (!x0_val->if_int64() || !y0_val->if_int64() ||
                (vertical ? !y1_val->if_int64() : !x1_val->if_int64())) { error_occurred = true; return; }

            if (vertical)
            {
                auto x0 = x0_val->if_int64();
                auto y0 = y0_val->if_int64();
                auto y1 = y1_val->if_int64();
                if (!x0 || !y0 || !y1) {error_occurred = true; return; }

                model::Road map_road(model::Road::VERTICAL, model::Point{(int)*x0, (int)*y0}, (int)*y1);
                game_map.AddRoad(map_road);
                continue;
            } else
            {
                auto x0 = x0_val->if_int64();
                auto y0 = y0_val->if_int64();
                auto x1 = x1_val->if_int64();
                if (!x0 || !y0 || !x1) {error_occurred = true; return; }

                model::Road map_road(model::Road::HORIZONTAL, model::Point{(int)*x0, (int)*y0}, (int)*x1);
                game_map.AddRoad(map_road);
                continue;
            }
        }
    }

    void add_buildings(const json::array* buildings, model::Map& game_map, bool& error_occurred )
    {
        for (const json::value& building_val : *buildings)
        {
            auto building = building_val.if_object();
            if (!building) {error_occurred = true; return; }

            auto x_val = building->if_contains("x");
            auto y_val = building->if_contains("y");
            auto w_val = building->if_contains("w");
            auto h_val = building->if_contains("h");
            if (!x_val || !y_val || !w_val || !h_val) {error_occurred = true; return; }

            auto x = x_val->if_int64();
            auto y = y_val->if_int64();
            auto w = w_val->if_int64();
            auto h = h_val->if_int64();
            if (!x || !y || !w || !h) {error_occurred = true; return; }

            model::Building map_building(model::Rectangle(model::Point(static_cast<int>(*x),
                static_cast<int>(*y)), model::Size(static_cast<int>(*w), static_cast<int>(*h))));
            game_map.AddBuilding(map_building);
        }
    }

    void add_offices(const json::array* offices, model::Map& game_map, bool& error_occurred)
    {
        for (const json::value& office_val : *offices)
        {
            auto office = office_val.if_object();
            if (!office) {error_occurred = true; return; }

            auto id_val = office->if_contains("id");
            auto x_val = office->if_contains("x");
            auto y_val = office->if_contains("y");
            auto offsetX_val = office->if_contains("offsetX");
            auto offsetY_val = office->if_contains("offsetY");
            if (!id_val || !x_val || !y_val || !offsetX_val || !offsetY_val) {error_occurred = true; return; }

            auto id = id_val->if_string();
            auto x = x_val->if_int64();
            auto y = y_val->if_int64();
            auto offsetX = offsetX_val->if_int64();
            auto offsetY = offsetY_val->if_int64();
            if (!id || !x || !y || !offsetX || !offsetY) {error_occurred = true; return;}

            auto id_tagged = util::Tagged<std::string, model::Office>(std::string(id->c_str()));
            model::Office map_office(id_tagged, model::Point{static_cast<int>(*x), static_cast<int>(*y)},
                model::Offset{static_cast<int>(*offsetX), static_cast<int>(*offsetY)});
            game_map.AddOffice(map_office);
        }
    }

    bool assemble_model(json::value& config, model::Game& game)
    {
        const json::object* root = config.if_object();
        if (!root) return false;

        model::Speed default_speed = 1;

        const json::value* default_speed_val = root->if_contains("defaultDogSpeed");
        if (default_speed_val)
        {
            default_speed = default_speed_val->as_double(); // default speed was specified
        }

        game.SetDefaultSpeed(default_speed);

        const json::value* maps_val = root->if_contains("maps");
        if (!maps_val) return false;
        const json::array* maps = maps_val->if_array();
        if (!maps) return false;

        for (const json::value& map_val : *maps)
        {
            auto map = map_val.if_object();
            if (!map) return false;

            double dog_speed = default_speed;
            auto dog_speed_val = map->if_contains("dogSpeed");
            if (dog_speed_val)
            {
                dog_speed = dog_speed_val->as_double(); // dog speed was specified for this map
            }

            auto id_val = map->if_contains("id");
            auto name_val = map->if_contains("name");
            if (!id_val || !name_val) return false;

            json::string const* id = id_val->if_string();
            json::string const* name = name_val->if_string();
            if (!id || !name) return false;

            auto id_tagged = util::Tagged<std::string, model::Map>(std::string(id->c_str()));
            model::Map game_map(id_tagged, name->c_str());
            game_map.SetDogSpeed(dog_speed);

            const json::value* roads_val = map->if_contains("roads");
            if (!roads_val) return false;
            const json::array* roads = roads_val->if_array();
            if (!roads) return false;

            bool roads_error = false;
            add_roads(roads, game_map, roads_error);
            if (roads_error) return false;

            const json::value* buildings_val = map->if_contains("buildings");
            if (!buildings_val) return false;
            const json::array* buildings = buildings_val->if_array();
            if (!buildings) return false;

            bool buildings_error = false;
            add_buildings(buildings, game_map, buildings_error);
            if (buildings_error) return false;

            const json::value* offices_val = map->if_contains("offices");
            if (!offices_val) return false;
            const json::array* offices = offices_val->if_array();
            if (!offices) return false;

            bool office_error = false;
            add_offices(offices, game_map, office_error);
            if (office_error) return false;


            game.AddMap(game_map);
        }
        return true;
    }

model::Game LoadGame(const std::filesystem::path& json_path) {
    // Загрузить содержимое файла json_path, например, в виде строки
    // Распарсить строку как JSON, используя boost::json::parse
    // Загрузить модель игры из файла
    std::ifstream in(json_path);
    if (!in.is_open())
    {
        throw std::runtime_error("Cannot open file");
    }

    auto config = try_parse(std::move(std::string(std::istreambuf_iterator<char>(in),
        std::istreambuf_iterator<char>())));
    if (!config.has_value())
    {
        throw std::runtime_error("Cannot parse config file");
    }

    model::Game game;
    bool success_flag = assemble_model(*config,  game);
    if (success_flag == false)
    {
        throw std::runtime_error("Cannot assemble game model");
    }
    return game;
}

}  // namespace json_loader

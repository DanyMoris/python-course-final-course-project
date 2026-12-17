#pragma once

#include <filesystem>
#include <boost/json.hpp>
#include <fstream>
#include <iostream>
#include "tagged.h"
#include <optional>
#include "model.h"

namespace json_loader {
    namespace json = boost::json;


    model::Game LoadGame(const std::filesystem::path& json_path);
    std::optional<json::value> try_parse(std::string& config);

}  // namespace json_loader

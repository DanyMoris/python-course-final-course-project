#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/program_options.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <optional>
#include <thread>
#include <vector>

#include "logger.h"
#include "json_loader.h"
#include "logging_request_handler.h"
#include "request_handler.h"
#include "ticker.h"

using namespace std::literals;
namespace net = boost::asio;
namespace sys = boost::system;
namespace fs = std::filesystem;
namespace po = boost::program_options;

namespace {

// Запускает функцию fn на n потоках, включая текущий
template <typename Fn>
void RunWorkers(unsigned n, const Fn& fn) {
    n = std::max(1u, n);
    std::vector<std::jthread> workers;
    workers.reserve(n - 1);
    // Запускаем n-1 рабочих потоков, выполняющих функцию fn
    while (--n) {
        workers.emplace_back(fn);
    }
    fn();
}

}  // namespace

int main(int argc, const char* argv[]) {
    po::options_description options("Allowed options");
    options.add_options()
        ("help,h", "produce help message")
        ("tick-period,t", po::value<long long>()->value_name("milliseconds"), "set tick period")
        ("config-file,c", po::value<std::string>()->required()->value_name("file"), "set config file path")
        ("www-root,w", po::value<std::string>()->required()->value_name("dir"), "set static files root")
        ("state-file", po::value<std::string>()->default_value("game_state.json")->value_name("file"),
            "set game state file path")
        ("randomize-spawn-points", po::bool_switch(), "spawn dogs at random positions");

    po::positional_options_description positional_options;
    positional_options.add("config-file", 1).add("www-root", 1);
    po::variables_map variables;
    try {
        po::store(po::command_line_parser(argc, argv).options(options)
            .positional(positional_options).run(), variables);
        if (variables.count("help")) {
            std::cout << options << std::endl;
            return EXIT_SUCCESS;
        }
        po::notify(variables);
    } catch (const po::error& ex) {
        std::cerr << ex.what() << '\n' << options << std::endl;
        return EXIT_FAILURE;
    }

    std::optional<std::chrono::milliseconds> tick_period;
    if (variables.count("tick-period")) {
        const auto period = variables["tick-period"].as<long long>();
        if (period <= 0 || period > std::chrono::milliseconds::max().count()) {
            std::cerr << "--tick-period must be a positive number of milliseconds" << std::endl;
            return EXIT_FAILURE;
        }
        tick_period = std::chrono::milliseconds{period};
    }
    const fs::path config_file = variables["config-file"].as<std::string>();
    const fs::path www_root = variables["www-root"].as<std::string>();
    const fs::path state_file = variables["state-file"].as<std::string>();
    const bool randomize_spawn_points = variables["randomize-spawn-points"].as<bool>();

    try {
        server_logging::InitLogger();
        // 1. Загружаем карту из файла и построить модель игры
        model::Game game = json_loader::LoadGame(config_file);

        // 2. Инициализируем io_context
        const unsigned num_threads = std::thread::hardware_concurrency();
        net::io_context ioc(num_threads);

        // 3. Добавляем асинхронный обработчик сигналов SIGINT и SIGTERM
        net::signal_set signals(ioc, SIGINT, SIGTERM);
        signals.async_wait([&ioc](const sys::error_code& ec, [[maybe_unused]] int signal_number) {
            if (!ec) {
                ioc.stop();
            }
        });

        auto api_strand = net::make_strand(ioc);
        auto handler = std::make_shared<http_handler::RequestHandler>(game, api_strand, www_root,
            randomize_spawn_points, tick_period.has_value(), state_file);
        http_handler::LoggingRequestHandler logging_handler{*handler};

        if (tick_period) {
            auto ticker = std::make_shared<Ticker>(api_strand, *tick_period,
                [handler](std::chrono::milliseconds delta) { handler->Tick(delta); });
            ticker->Start();
        }

        // 5. Запустить обработчик HTTP-запросов, делегируя их обработчику запросов
        auto address = boost::asio::ip::make_address("0.0.0.0");
        auto port = boost::asio::ip::port_type(8080);
        http_server::ServeHttp(ioc, {address, port}, [&logging_handler](std::string_view ip, auto&& req, auto&& send) {
            logging_handler(ip, std::forward<decltype(req)>(req), std::forward<decltype(send)>(send));
        });

        server_logging::LogServerStarted(address.to_string(), port);

        // 6. Запускаем обработку асинхронных операций
        RunWorkers(std::max(1u, num_threads), [&ioc] {
            ioc.run();
        });

        server_logging::LogServerExited(0);
        return EXIT_SUCCESS;
    } catch (const std::exception& ex) {
        server_logging::LogServerExited(EXIT_FAILURE, ex.what());
        return EXIT_FAILURE;
    }
}

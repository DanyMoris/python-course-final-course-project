cmake_minimum_required(VERSION 3.11)

project(game_server CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Boost 1.78.0 REQUIRED COMPONENTS log log_setup program_options)

if(Boost_FOUND)
  include_directories(${Boost_INCLUDE_DIRS})
endif()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

add_executable(game_server
	src/main.cpp
	src/http_server.cpp
	src/http_server.h
	src/sdk.h
	src/model.h
	src/model.cpp
	src/tagged.h
	src/boost_json.cpp
	src/json_loader.h
	src/json_loader.cpp
	src/request_handler.cpp
	src/request_handler.h
	src/api_handler.cpp
	src/api_handler.h
	src/application.cpp
		src/logger.h
		src/logger.cpp
		src/logging_request_handler.h
		src/application.h
		src/ticker.h
)
target_link_libraries(game_server PRIVATE Boost::log Boost::log_setup Boost::program_options Threads::Threads)

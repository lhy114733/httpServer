cmake_minimum_required(VERSION 3.16)
project(http_server LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(pico STATIC
    core/http/third_party/picohttpparser.c
)
target_include_directories(pico PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/core/http/third_party
)
set_target_properties(pico PROPERTIES C_STANDARD 99)

add_library(http STATIC
    core/http/request_decoder.cc
    core/http/response_decoder.cc
    core/http/request_encoder.cc
    core/http/response_writer.cc
    core/http/detail/server_session.cc
    core/http/server.cc
    core/http/client.cc
)
target_include_directories(http PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)
target_include_directories(http PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/core/http
)
target_link_libraries(http PUBLIC pico Threads::Threads)
target_compile_options(http PRIVATE
    -Wall
    -Wextra
)

add_executable(server_example examples/server.cc)
target_link_libraries(server_example PRIVATE http)

add_executable(client_example examples/client.cc)
target_link_libraries(client_example PRIVATE http)

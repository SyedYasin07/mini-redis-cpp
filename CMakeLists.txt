cmake_minimum_required(VERSION 3.20)
project(MiniRedis VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_library(miniredis_core
    src/kv_store.cpp
    src/command_dispatcher.cpp
    src/resp.cpp
    src/tcp_server.cpp
)

target_include_directories(miniredis_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(miniredis_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if (WIN32)
    target_link_libraries(miniredis_core PUBLIC ws2_32)
endif()

add_executable(miniredis_repl
    src/main_repl.cpp
)
target_link_libraries(miniredis_repl PRIVATE miniredis_core)

add_executable(miniredis_server
    src/main_server.cpp
)
target_link_libraries(miniredis_server PRIVATE miniredis_core)

add_executable(miniredis_tests
    tests/test_main.cpp
    tests/test_store.cpp
    tests/test_ttl_lru.cpp
    tests/test_resp.cpp
    tests/test_tcp.cpp
)
target_link_libraries(miniredis_tests PRIVATE miniredis_core)

add_test(NAME MiniRedisTests COMMAND miniredis_tests)

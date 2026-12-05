cmake_minimum_required(VERSION 3.20)
project(breakstorm CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(BS_SANITIZE "Build with address and undefined behaviour sanitizers" OFF)

add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
if(BS_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

add_library(bscore STATIC
  src/json/json.cc
  src/http/parser.cc
  src/http/server.cc
  src/http/loop.cc
  src/http/client.cc
  src/catalog/catalog.cc
  src/freq/freq_store.cc
  src/decision/request.cc
  src/decision/pod_builder.cc
  src/decision/engine.cc
  src/decision/vast.cc
  src/decision/demand.cc
  src/metrics/metrics.cc
  src/service.cc
)
target_include_directories(bscore PUBLIC src)
target_link_libraries(bscore PUBLIC Threads::Threads)

add_executable(breakstorm src/main.cc)
target_link_libraries(breakstorm PRIVATE bscore)

add_executable(bsload tools/loadgen.cc)
target_link_libraries(bsload PRIVATE bscore)

add_executable(bsdemand tools/demand.cc)
target_link_libraries(bsdemand PRIVATE bscore)

add_executable(bsbench bench/pod_bench.cc)
target_link_libraries(bsbench PRIVATE bscore)

enable_testing()
add_executable(bstests
  tests/main.cc
  tests/json_test.cc
  tests/http_parser_test.cc
  tests/freq_test.cc
  tests/pod_builder_test.cc
  tests/engine_test.cc
  tests/server_test.cc
  tests/client_test.cc
  tests/demand_test.cc
)
target_link_libraries(bstests PRIVATE bscore)
add_test(NAME bstests COMMAND bstests WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

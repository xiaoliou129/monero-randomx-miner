cmake_minimum_required(VERSION 3.16)
project(wakuang VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(WAKUANG_TLS "Enable TLS support via OpenSSL" ON)

# RandomX (Monero PoW) is built as a static library from the vendored source.
add_subdirectory(third_party/RandomX-1.2.1 EXCLUDE_FROM_ALL)

find_package(Threads REQUIRED)

add_executable(wakuang
    src/main.cpp
    src/app.cpp
    src/config.cpp
    src/miner.cpp
    src/stratum.cpp
    src/selftest.cpp
    src/util.cpp
)

target_include_directories(wakuang PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/RandomX-1.2.1/src
)

target_compile_definitions(wakuang PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0601
)

target_link_libraries(wakuang PRIVATE randomx Threads::Threads ws2_32)

if(WAKUANG_TLS)
    find_package(OpenSSL REQUIRED)
    target_link_libraries(wakuang PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(wakuang PRIVATE WAKUANG_TLS=1)
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(wakuang PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

cmake_minimum_required(VERSION 3.16)
project(wakuang VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(WAKUANG_TLS "Enable TLS support via OpenSSL" ON)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "wakuang 仅支持 64 位构建（RandomX x86-64 JIT）")
endif()

# RandomX 1.2.1 (Monero PoW) is integrated directly into the project.
# Only the x86-64 sources, headers, JIT assembly snippets and license are kept.
set(RANDOMX_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/randomx)
set(RANDOMX_SOURCES
    ${RANDOMX_DIR}/aes_hash.cpp
    ${RANDOMX_DIR}/argon2_ref.c
    ${RANDOMX_DIR}/argon2_ssse3.c
    ${RANDOMX_DIR}/argon2_avx2.c
    ${RANDOMX_DIR}/bytecode_machine.cpp
    ${RANDOMX_DIR}/cpu.cpp
    ${RANDOMX_DIR}/dataset.cpp
    ${RANDOMX_DIR}/soft_aes.cpp
    ${RANDOMX_DIR}/virtual_memory.c
    ${RANDOMX_DIR}/vm_interpreted.cpp
    ${RANDOMX_DIR}/allocator.cpp
    ${RANDOMX_DIR}/assembly_generator_x86.cpp
    ${RANDOMX_DIR}/instruction.cpp
    ${RANDOMX_DIR}/randomx.cpp
    ${RANDOMX_DIR}/superscalar.cpp
    ${RANDOMX_DIR}/vm_compiled.cpp
    ${RANDOMX_DIR}/vm_interpreted_light.cpp
    ${RANDOMX_DIR}/argon2_core.c
    ${RANDOMX_DIR}/blake2_generator.cpp
    ${RANDOMX_DIR}/instructions_portable.cpp
    ${RANDOMX_DIR}/reciprocal.c
    ${RANDOMX_DIR}/virtual_machine.cpp
    ${RANDOMX_DIR}/vm_compiled_light.cpp
    ${RANDOMX_DIR}/blake2/blake2b.c
    ${RANDOMX_DIR}/jit_compiler_x86.cpp
    ${RANDOMX_DIR}/jit_compiler_x86_static.S
)

add_library(randomx STATIC ${RANDOMX_SOURCES})
target_include_directories(randomx PUBLIC ${RANDOMX_DIR})
set_target_properties(randomx PROPERTIES
    CXX_STANDARD 11
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)

if(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    include(CheckCCompilerFlag)
    # Hardware AES is enabled by default; software AES can still be selected at runtime.
    target_compile_options(randomx PRIVATE -maes)
    check_c_compiler_flag(-mssse3 HAVE_SSSE3)
    if(HAVE_SSSE3)
        set_source_files_properties(${RANDOMX_DIR}/argon2_ssse3.c PROPERTIES COMPILE_OPTIONS "-mssse3")
    endif()
    check_c_compiler_flag(-mavx2 HAVE_AVX2)
    if(HAVE_AVX2)
        set_source_files_properties(${RANDOMX_DIR}/argon2_avx2.c PROPERTIES COMPILE_OPTIONS "-mavx2")
    endif()
    set_source_files_properties(${RANDOMX_DIR}/jit_compiler_x86_static.S PROPERTIES LANGUAGE C)
endif()

find_package(Threads REQUIRED)

add_executable(wakuang
    src/main.cpp
    src/app.cpp
    src/config.cpp
    src/cpulimit.cpp
    src/miner.cpp
    src/stratum.cpp
    src/selftest.cpp
    src/util.cpp
)

target_include_directories(wakuang PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(wakuang PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0601
)

target_link_libraries(wakuang PRIVATE randomx Threads::Threads ws2_32 winmm)

if(WAKUANG_TLS)
    find_package(OpenSSL REQUIRED)
    target_link_libraries(wakuang PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    target_compile_definitions(wakuang PRIVATE WAKUANG_TLS=1)
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(wakuang PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

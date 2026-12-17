cmake_minimum_required(VERSION 3.24)
project(tonemap VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(TONEMAP_BUILD_HOST "Build native WebView desktop host" ON)
option(TONEMAP_BUILD_CLI "Build standalone tonemap-cli tool" ON)
option(TONEMAP_BUILD_TESTS "Build unit tests" ON)
option(TONEMAP_EMBED_WEB_DIST "Embed built web/dist frontend directly into the host binary" ON)
option(TONEMAP_STATIC_RUNTIME "Link static MSVC runtime (/MT) for single-EXE portable & MSIX builds" OFF)

if(MSVC AND TONEMAP_STATIC_RUNTIME)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Strict warnings per docs/coding-standards.md
add_library(tonemap_warnings INTERFACE)
if(MSVC)
    target_compile_options(tonemap_warnings INTERFACE /W4 /utf-8 /EHsc)
else()
    target_compile_options(tonemap_warnings INTERFACE -Wall -Wextra -Wpedantic)
endif()

add_subdirectory(core)

if(TONEMAP_BUILD_HOST)
    add_subdirectory(host)
endif()

if(TONEMAP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(core/tests)
endif()

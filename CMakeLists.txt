cmake_minimum_required(VERSION 3.24)

# Single-source-of-truth versioning:
#   1) -DTONEMAP_VERSION=... (explicit CMake cache override)
#   2) $ENV{TONEMAP_VERSION} (environment / CI tag override, optional leading 'v' stripped)
#   3) repo root VERSION file
set(_tonemap_raw_version "")
if(DEFINED TONEMAP_VERSION AND NOT "${TONEMAP_VERSION}" STREQUAL "")
    set(_tonemap_raw_version "${TONEMAP_VERSION}")
elseif(DEFINED ENV{TONEMAP_VERSION} AND NOT "$ENV{TONEMAP_VERSION}" STREQUAL "")
    set(_tonemap_raw_version "$ENV{TONEMAP_VERSION}")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" _tonemap_raw_version)
else()
    set(_tonemap_raw_version "0.1.0")
endif()
string(STRIP "${_tonemap_raw_version}" _tonemap_raw_version)
string(REGEX REPLACE "^[vV]" "" TONEMAP_VERSION_FULL "${_tonemap_raw_version}")

if(TONEMAP_VERSION_FULL MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    set(TONEMAP_VER_MAJOR "${CMAKE_MATCH_1}")
    set(TONEMAP_VER_MINOR "${CMAKE_MATCH_2}")
    set(TONEMAP_VER_PATCH "${CMAKE_MATCH_3}")
else()
    message(FATAL_ERROR "Invalid TONEMAP_VERSION '${TONEMAP_VERSION_FULL}'. Expected SemVer (e.g. 0.1.0 or 1.2.3-rc.1).")
endif()
set(TONEMAP_VERSION_NUMERIC "${TONEMAP_VER_MAJOR}.${TONEMAP_VER_MINOR}.${TONEMAP_VER_PATCH}")

project(tonemap VERSION "${TONEMAP_VERSION_NUMERIC}" LANGUAGES CXX)
message(STATUS "Tonemap version: ${TONEMAP_VERSION_FULL} (numeric: ${TONEMAP_VERSION_NUMERIC})")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(WIN32)
    option(TONEMAP_BUILD_HOST "Build native WebView desktop host" ON)
else()
    option(TONEMAP_BUILD_HOST "Build native WebView desktop host" OFF)
endif()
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

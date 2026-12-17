find_package(Catch2 3 CONFIG REQUIRED)

add_executable(tonemap_core_tests
    core_tests.cpp
)

target_link_libraries(tonemap_core_tests
    PRIVATE
        tonemap_core
        tonemap_warnings
        Catch2::Catch2WithMain
)

include(Catch)
catch_discover_tests(tonemap_core_tests)

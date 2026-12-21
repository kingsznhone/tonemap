find_package(Catch2 3 CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
add_executable(tonemap_host_tests
    serial_worker_tests.cpp
    ../src/rpc_dispatcher.cpp
)
target_link_libraries(tonemap_host_tests PRIVATE
    tonemap_core
    tonemap_warnings
    nlohmann_json::nlohmann_json
    Catch2::Catch2WithMain
)
include(Catch)
catch_discover_tests(tonemap_host_tests)

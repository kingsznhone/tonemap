add_executable(tonemap
    src/main.cpp
)

target_link_libraries(tonemap
    PRIVATE
        tonemap_core
        tonemap_warnings
)

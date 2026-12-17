add_library(tonemap_core STATIC
    src/engine.cpp
)

target_include_directories(tonemap_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_link_libraries(tonemap_core
    PRIVATE
        tonemap_warnings
)

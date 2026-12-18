find_package(FFMPEG REQUIRED)
find_package(FFTW3f CONFIG REQUIRED)
find_path(MINIAUDIO_INCLUDE_DIRS "miniaudio.h" REQUIRED)

add_library(tonemap_core STATIC
    src/audio_decoder.cpp
    src/audio_metrics.cpp
    src/dsp.cpp
    src/dsp_transforms.cpp
    src/engine.cpp
    src/playback_engine.cpp
)

target_compile_definitions(tonemap_core
    PUBLIC
        TONEMAP_VERSION_STRING="${TONEMAP_VERSION_FULL}"
)

target_include_directories(tonemap_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_include_directories(tonemap_core
    SYSTEM PRIVATE
        ${FFMPEG_INCLUDE_DIRS}
        ${MINIAUDIO_INCLUDE_DIRS}
)

target_link_directories(tonemap_core
    PUBLIC
        ${FFMPEG_LIBRARY_DIRS}
)

target_link_libraries(tonemap_core
    PRIVATE
        tonemap_warnings
        FFTW3::fftw3f
        ${FFMPEG_LIBRARIES}
)

if(UNIX AND NOT APPLE)
    target_link_libraries(tonemap_core PRIVATE dl pthread m)
elseif(APPLE)
    target_link_libraries(tonemap_core PRIVATE "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
endif()

if(TONEMAP_BUILD_CLI)
    find_package(nlohmann_json CONFIG REQUIRED)
    find_package(PNG REQUIRED)
    add_executable(tonemap-cli
        src/cli_main.cpp
        src/cli_png_render.cpp
    )
    set_target_properties(tonemap-cli PROPERTIES
        OUTPUT_NAME "tonemap"
    )
    target_link_libraries(tonemap-cli
        PRIVATE
            tonemap_core
            tonemap_warnings
            nlohmann_json::nlohmann_json
            PNG::PNG
    )
    if(WIN32)
        target_link_libraries(tonemap-cli PRIVATE shell32)
    endif()
endif()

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

target_include_directories(tonemap_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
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
    add_executable(tonemap-cli
        src/cli_main.cpp
    )
    target_link_libraries(tonemap-cli
        PRIVATE
            tonemap_core
            tonemap_warnings
    )
endif()

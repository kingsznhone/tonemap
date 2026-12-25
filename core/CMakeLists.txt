find_package(FFMPEG REQUIRED)
if(NOT APPLE)
    find_package(pffft CONFIG REQUIRED)
endif()
find_path(MINIAUDIO_INCLUDE_DIRS "miniaudio.h" REQUIRED)

set(TONEMAP_HAS_AVX2_FFT OFF)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$"
   OR (MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64)$"))
    set(TONEMAP_HAS_AVX2_FFT ON)
endif()

add_library(tonemap_core STATIC
    src/audio_decoder.cpp
    src/audio_decoder_seek.cpp
    src/metrics/audio_authenticity.cpp
    src/metrics/audio_metrics_full.cpp
    src/metrics/audio_metrics_selection.cpp
    src/dsp/dsp.cpp
    src/dsp/dsp_stft.cpp
    src/dsp/dsp_multires.cpp
    src/dsp/dsp_wavelet.cpp
    src/dsp/fft_backend.cpp
    src/engine.cpp
    src/engine_realtime.cpp
    src/playback_engine.cpp
    src/vulkan/vulkan_compute.cpp
    src/vulkan/vulkan_context.cpp
    src/vulkan/vulkan_stft.cpp
    src/vulkan/vulkan_wavelet.cpp
)

if(TONEMAP_HAS_AVX2_FFT)
    target_sources(tonemap_core PRIVATE src/dsp/fft_avx2.cpp)
    target_compile_definitions(tonemap_core PRIVATE TONEMAP_HAS_AVX2_FFT=1)
    if(MSVC)
        set_source_files_properties(src/dsp/fft_avx2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
    else()
        set_source_files_properties(src/dsp/fft_avx2.cpp PROPERTIES COMPILE_OPTIONS "-mavx2;-mfma")
    endif()
endif()

if(TONEMAP_ENABLE_VULKAN)
    find_package(VulkanHeaders CONFIG REQUIRED)
    find_package(volk CONFIG REQUIRED)
    find_package(glslang CONFIG REQUIRED)
    find_path(VKFFT_INCLUDE_DIR "VkFFT/vkFFT.h" REQUIRED)
    find_path(GLSLANG_C_INCLUDE_DIR "glslang_c_interface.h" PATH_SUFFIXES glslang/Include REQUIRED)

    set(VK_SHADER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/vulkan/shaders")
    set(EMBEDDED_VK_SHADERS_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/embedded_vk_shaders.cpp")
    set(VK_SHADER_NAMES
        stft_window_pad
        stft_mag_mel
        multires_blend
        stft_reassign_2d
        mel_finalize
        decimate2
        morlet_window
        morlet_eval
        pcm_mix_slice
    )
    set(VK_SHADER_FILES "")
    foreach(_vk_shader IN LISTS VK_SHADER_NAMES)
        list(APPEND VK_SHADER_FILES "${VK_SHADER_DIR}/${_vk_shader}.comp")
    endforeach()
    string(JOIN "," VK_SHADER_NAMES_CSV ${VK_SHADER_NAMES})
    add_custom_command(
        OUTPUT "${EMBEDDED_VK_SHADERS_CPP}"
        COMMAND ${CMAKE_COMMAND}
            "-DSHADER_DIR=${VK_SHADER_DIR}"
            "-DOUTPUT_CPP=${EMBEDDED_VK_SHADERS_CPP}"
            "-DSHADER_NAMES=${VK_SHADER_NAMES_CSV}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_shaders.cmake"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_shaders.cmake"
            ${VK_SHADER_FILES}
        COMMENT "Embedding Vulkan GLSL 450 compute shaders into tonemap_core"
    )

    target_sources(tonemap_core PRIVATE "${EMBEDDED_VK_SHADERS_CPP}")
    target_compile_definitions(tonemap_core PRIVATE TONEMAP_ENABLE_VULKAN=1)
    target_include_directories(tonemap_core SYSTEM PRIVATE
        "${VKFFT_INCLUDE_DIR}"
        "${GLSLANG_C_INCLUDE_DIR}"
    )
    target_link_libraries(tonemap_core PRIVATE
        Vulkan::Headers
        volk::volk
        glslang::glslang
        glslang::glslang-default-resource-limits
        glslang::SPIRV
    )
endif()

target_compile_definitions(tonemap_core
    PUBLIC
        TONEMAP_VERSION_STRING="${TONEMAP_VERSION_FULL}"
)

target_include_directories(tonemap_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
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
        ${FFMPEG_LIBRARIES}
)

if(APPLE)
    target_compile_definitions(tonemap_core PRIVATE TONEMAP_FFT_USE_VDSP=1)
    target_link_libraries(tonemap_core PRIVATE "-framework Accelerate")
else()
    target_compile_definitions(tonemap_core PRIVATE TONEMAP_FFT_USE_PFFFT=1)
    target_link_libraries(tonemap_core PRIVATE pffft::pffft)
endif()

if(UNIX AND NOT APPLE)
    target_link_libraries(tonemap_core PRIVATE dl pthread m)
elseif(APPLE)
    target_link_libraries(tonemap_core PRIVATE "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
endif()

if(TONEMAP_BUILD_CLI)
    find_package(nlohmann_json CONFIG REQUIRED)
    find_package(PNG REQUIRED)

    set(EMBEDDED_SKILL_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/embedded_skill_generated.cpp")
    set(SKILL_SOURCE_FILE "${CMAKE_SOURCE_DIR}/skills/tonemap/SKILL.md")
    add_custom_command(
        OUTPUT "${EMBEDDED_SKILL_CPP}"
        COMMAND ${CMAKE_COMMAND}
            "-DSKILL_FILE=${SKILL_SOURCE_FILE}"
            "-DOUTPUT_CPP=${EMBEDDED_SKILL_CPP}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_skill.cmake"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_skill.cmake"
            "${SKILL_SOURCE_FILE}"
        COMMENT "Embedding skills/tonemap/SKILL.md into tonemap CLI"
    )

    add_executable(tonemap
        src/cli/cli_main.cpp
        src/cli/cli_common.cpp
        src/cli/cli_cmd_analyze.cpp
        src/cli/cli_cmd_render.cpp
        src/cli/cli_png_render.cpp
        "${EMBEDDED_SKILL_CPP}"
    )
    target_include_directories(tonemap
        PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(tonemap
        PRIVATE
            tonemap_core
            tonemap_warnings
            nlohmann_json::nlohmann_json
            PNG::PNG
    )
    if(WIN32)
        target_link_libraries(tonemap PRIVATE shell32)
    endif()
endif()

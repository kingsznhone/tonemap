if(NOT WIN32)
    message(FATAL_ERROR "tonemap-gui native WebView host is only supported on Windows (set -DTONEMAP_BUILD_HOST=OFF on non-Windows platforms).")
endif()

find_package(nlohmann_json CONFIG REQUIRED)

set(EMBEDDED_ASSETS_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/embedded_assets_generated.cpp")
set(WEB_DIST_SOURCE_DIR "${CMAKE_SOURCE_DIR}/web/dist")

if(TONEMAP_EMBED_WEB_DIST AND EXISTS "${WEB_DIST_SOURCE_DIR}/index.html")
    file(GLOB_RECURSE WEB_DIST_FILES CONFIGURE_DEPENDS "${WEB_DIST_SOURCE_DIR}/*")
    add_custom_command(
        OUTPUT "${EMBEDDED_ASSETS_CPP}"
        COMMAND ${CMAKE_COMMAND}
            "-DWEB_DIST_DIR=${WEB_DIST_SOURCE_DIR}"
            "-DOUTPUT_CPP=${EMBEDDED_ASSETS_CPP}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_web_dist.cmake"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_web_dist.cmake"
            ${WEB_DIST_FILES}
        COMMENT "Embedding web/dist frontend bundle into native binary"
    )
else()
    add_custom_command(
        OUTPUT "${EMBEDDED_ASSETS_CPP}"
        COMMAND ${CMAKE_COMMAND}
            "-DOUTPUT_CPP=${EMBEDDED_ASSETS_CPP}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_web_dist.cmake"
        DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_web_dist.cmake"
        COMMENT "Generating empty embedded_assets stub (web/dist not embedded)"
    )
endif()

set(HOST_SOURCES
    src/main.cpp
    src/rpc_dispatcher.cpp
    "${EMBEDDED_ASSETS_CPP}"
)

if(WIN32)
    find_package(unofficial-webview2 CONFIG REQUIRED)
    find_package(wil CONFIG REQUIRED)
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/resources/tonemap.ico" TONEMAP_ICO_PATH)
    set(GENERATED_RC "${CMAKE_CURRENT_BINARY_DIR}/generated/tonemap.rc")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/tonemap.rc.in"
        "${GENERATED_RC}"
        @ONLY
    )
    list(APPEND HOST_SOURCES
        src/win32_dialogs.cpp
        src/win32_uri_router.cpp
        src/win32_webview_host.cpp
        "${GENERATED_RC}"
    )
endif()

add_executable(tonemap-gui ${HOST_SOURCES})

target_include_directories(tonemap-gui
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources"
)

target_link_libraries(tonemap-gui
    PRIVATE
        tonemap_core
        tonemap_warnings
        nlohmann_json::nlohmann_json
)

if(WIN32)
    target_compile_definitions(tonemap-gui PRIVATE UNICODE _UNICODE)
    target_link_libraries(tonemap-gui
        PRIVATE
            unofficial::webview2::webview2
            WIL::WIL
            dwmapi
            shlwapi
            ole32
            shell32
            version
            advapi32
            user32
    )
    # Keep console subsystem in Debug for diagnostics; Windows GUI subsystem in non-Debug configs
    set_target_properties(tonemap-gui PROPERTIES
        WIN32_EXECUTABLE $<NOT:$<CONFIG:Debug>>
    )
    if(MSVC)
        target_link_options(tonemap-gui PRIVATE $<$<NOT:$<CONFIG:Debug>>:/ENTRY:mainCRTStartup>)
    endif()
endif()

# Copy external web_dist beside tonemap-gui.exe only when web/dist is not embedded.
if(NOT TONEMAP_EMBED_WEB_DIST AND EXISTS "${WEB_DIST_SOURCE_DIR}/index.html")
    add_custom_command(TARGET tonemap-gui POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${WEB_DIST_SOURCE_DIR}"
            "$<TARGET_FILE_DIR:tonemap-gui>/web_dist"
        COMMENT "Copying web/dist bundle to $<TARGET_FILE_DIR:tonemap-gui>/web_dist"
    )
endif()

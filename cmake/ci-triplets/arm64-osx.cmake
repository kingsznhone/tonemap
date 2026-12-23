set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
# LGPL-2.1+ compliance on macOS (DMG & Mac App Store): dynamically link FFmpeg (.dylib)
# so libav*.dylib can be placed in Tonemap.app/Contents/Frameworks/ while keeping all
# permissive dependencies static.
if(PORT MATCHES "^ffmpeg$")
    set(VCPKG_LIBRARY_LINKAGE dynamic)
endif()
set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)
set(VCPKG_BUILD_TYPE release)

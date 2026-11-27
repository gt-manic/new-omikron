# vcpkg overlay triplet (VCPKG_OVERLAY_TRIPLETS in the presets): vcpkg's own, plus the dependencies' minimum macOS version, same as the project's
# CMAKE_OSX_DEPLOYMENT_TARGET (without it, everything targets the building Mac's macOS version and does not start on older ones).
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME Darwin)
set(VCPKG_OSX_ARCHITECTURES arm64)
set(VCPKG_OSX_DEPLOYMENT_TARGET 13.0)

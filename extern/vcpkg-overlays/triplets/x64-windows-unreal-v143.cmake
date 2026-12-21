# Reuse the Unreal ABI settings and build these dependencies under a separate triplet.
# region das
include("${CMAKE_CURRENT_LIST_DIR}/x64-windows-unreal.cmake")
set(VCPKG_PLATFORM_TOOLSET "v143")
# The 14.34.31933 toolset directory contains the validated 14.34.31948 binaries.
set(VCPKG_PLATFORM_TOOLSET_VERSION "14.34.31933")
# endregion

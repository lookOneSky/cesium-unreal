# region das
cmake_minimum_required(VERSION 3.18)

set(PKG_CONFIG_ARCHIVE "${EZVCPKG_BASEDIR}/2024.11.16/downloads/msys2-mingw-w64-x86_64-pkgconf-1~2.3.0-1-any.pkg.tar.zst")
set(PKG_CONFIG_SHA512 "5373f050060678166968e09a4dd8ad30324c5dc37842c3517ebc9eb7be7e09d37d2873ff9dc4831c283556b68a0776f06fa6f91d799020b04282b4a3f378a2c4")

if(NOT EXISTS "${PKG_CONFIG_ARCHIVE}")
    get_filename_component(PKG_CONFIG_DOWNLOAD_DIR "${PKG_CONFIG_ARCHIVE}" DIRECTORY)
    file(MAKE_DIRECTORY "${PKG_CONFIG_DOWNLOAD_DIR}")
    file(DOWNLOAD
        "https://mirror.msys2.org/mingw/mingw64/mingw-w64-x86_64-pkgconf-1~2.3.0-1-any.pkg.tar.zst"
        "${PKG_CONFIG_ARCHIVE}"
        EXPECTED_HASH "SHA512=${PKG_CONFIG_SHA512}"
        TLS_VERIFY ON
    )
endif()

file(SHA512 "${PKG_CONFIG_ARCHIVE}" PKG_CONFIG_ACTUAL_SHA512)
if(NOT PKG_CONFIG_ACTUAL_SHA512 STREQUAL PKG_CONFIG_SHA512)
    message(FATAL_ERROR "pkg-config archive checksum mismatch: ${PKG_CONFIG_ARCHIVE}")
endif()

file(MAKE_DIRECTORY "${PKG_CONFIG_ROOT}")
file(ARCHIVE_EXTRACT INPUT "${PKG_CONFIG_ARCHIVE}" DESTINATION "${PKG_CONFIG_ROOT}")
# endregion

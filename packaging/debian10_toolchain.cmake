# CMake toolchain file targeting Debian 10 (buster, glibc <= 2.28, Qt 5.11.3, XCB 1.13)
# Modeled after ExeHarbor's Debian 10 cross-compatibility build scheme.

set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

if(NOT DEFINED WINEVERITY_DEBIAN10_SDK OR WINEVERITY_DEBIAN10_SDK STREQUAL "")
    if(DEFINED ENV{WINEVERITY_DEBIAN10_SDK} AND NOT "$ENV{WINEVERITY_DEBIAN10_SDK}" STREQUAL "")
        set(WINEVERITY_DEBIAN10_SDK "$ENV{WINEVERITY_DEBIAN10_SDK}")
    else()
        set(WINEVERITY_DEBIAN10_SDK "$ENV{HOME}/.cache/wineverity/debian10-sdk")
    endif()
endif()
set(WINEVERITY_DEBIAN10_SDK "${WINEVERITY_DEBIAN10_SDK}" CACHE PATH "Path to WineVerity Debian 10 (glibc 2.28) SDK")

set(_wv_tc "${WINEVERITY_DEBIAN10_SDK}/toolchain")
set(_wv_glibc_sysroot "${_wv_tc}/x86_64-conda-linux-gnu/sysroot")
set(_wv_buster "${WINEVERITY_DEBIAN10_SDK}/buster-sysroot")

if(NOT EXISTS "${_wv_tc}/bin/x86_64-conda-linux-gnu-g++")
    message(FATAL_ERROR "Debian 10 SDK toolchain not found at '${_wv_tc}'. Run packaging/prepare_debian10_sdk.sh first.")
endif()
if(NOT EXISTS "${_wv_buster}/usr/lib/x86_64-linux-gnu/cmake/Qt5/Qt5Config.cmake")
    message(FATAL_ERROR "Debian 10 buster Qt5 sysroot not found at '${_wv_buster}'. Run packaging/prepare_debian10_sdk.sh first.")
endif()

set(CMAKE_C_COMPILER "${_wv_tc}/bin/x86_64-conda-linux-gnu-gcc")
set(CMAKE_CXX_COMPILER "${_wv_tc}/bin/x86_64-conda-linux-gnu-g++")
set(CMAKE_AR "${_wv_tc}/bin/x86_64-conda-linux-gnu-ar" CACHE FILEPATH "Archiver")
set(CMAKE_RANLIB "${_wv_tc}/bin/x86_64-conda-linux-gnu-ranlib" CACHE FILEPATH "Ranlib")
set(CMAKE_STRIP "${_wv_tc}/bin/x86_64-conda-linux-gnu-strip" CACHE FILEPATH "Strip")
set(CMAKE_SYSROOT "${_wv_glibc_sysroot}")

# Direct pkg-config exclusively at Debian 10 buster .pc files (avoiding conda pkg-config --define-prefix)
if(EXISTS "${WINEVERITY_DEBIAN10_SDK}/bin/pkg-config-debian10")
    set(PKG_CONFIG_EXECUTABLE "${WINEVERITY_DEBIAN10_SDK}/bin/pkg-config-debian10" CACHE FILEPATH "pkg-config")
elseif(EXISTS "/usr/bin/pkg-config")
    set(PKG_CONFIG_EXECUTABLE "/usr/bin/pkg-config" CACHE FILEPATH "pkg-config")
endif()
set(ENV{PKG_CONFIG_SYSROOT_DIR} "")
set(ENV{PKG_CONFIG_LIBDIR} "${_wv_buster}/usr/lib/x86_64-linux-gnu/pkgconfig:${_wv_buster}/usr/share/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")

set(CMAKE_FIND_ROOT_PATH "${_wv_buster}" "${_wv_glibc_sysroot}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

list(PREPEND CMAKE_PREFIX_PATH
    "${_wv_buster}/usr"
    "${_wv_buster}/usr/lib/x86_64-linux-gnu/cmake"
)
set(Qt5_DIR "${_wv_buster}/usr/lib/x86_64-linux-gnu/cmake/Qt5" CACHE PATH "Debian 10 Qt 5.11.3 CMake dir")

# Ensure GCC C++17 & glibc 2.28 headers come first, while Debian 10 XCB/X11/GL headers resolve via -idirafter
set(_wv_inc_flags "-idirafter ${_wv_buster}/usr/include -idirafter ${_wv_buster}/usr/include/x86_64-linux-gnu")
set(CMAKE_C_FLAGS_INIT "${_wv_inc_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_wv_inc_flags}")

# Link exclusively against glibc 2.28 sysroot + Debian 10 Qt5/XCB libs; drop unused DT_NEEDED entries
set(_wv_ld_flags "-Wl,--as-needed -L${_wv_buster}/usr/lib/x86_64-linux-gnu -L${_wv_buster}/lib/x86_64-linux-gnu -Wl,-rpath-link,${_wv_buster}/usr/lib/x86_64-linux-gnu -Wl,-rpath-link,${_wv_buster}/lib/x86_64-linux-gnu -Wl,-rpath-link,${_wv_tc}/lib")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_wv_ld_flags}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_wv_ld_flags}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_wv_ld_flags}")

# Record target ABI metadata for downstream packaging scripts
set(WINEVERITY_TARGET_ABI "debian10" CACHE STRING "Target compatibility ABI")

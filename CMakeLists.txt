cmake_minimum_required(VERSION 3.16)
project(WineVerity VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

include(GNUInstallDirs)
include(CTest)

option(WINEVERITY_BUILD_GUI "Build Qt5 Widgets desktop workbench" ON)
option(WINEVERITY_ENABLE_XCB "Enable XCB/XTest/EWMH display driver" ON)

find_package(Qt5 5.11 REQUIRED COMPONENTS Core Gui Network)

if(WINEVERITY_BUILD_GUI)
    find_package(Qt5 5.11 REQUIRED COMPONENTS Widgets Concurrent)
    find_package(Qt5 5.11 QUIET COMPONENTS LinguistTools)
endif()

if(WINEVERITY_ENABLE_XCB)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(XCB_DEPS REQUIRED IMPORTED_TARGET xcb xcb-xtest xcb-ewmh xcb-image)
endif()

add_subdirectory(src/core)
add_subdirectory(src/drivers)
add_subdirectory(src/cli)

if(WINEVERITY_BUILD_GUI)
    add_subdirectory(src/gui)
endif()

# Install frozen v0.2 profile templates and ActionRegistry alongside binaries (T9)
install(DIRECTORY ${CMAKE_SOURCE_DIR}/profiles/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/wineverity/profiles
        FILES_MATCHING PATTERN "*.json")

# Optionally install cross-compiled Win32/MSAA probe executables if present (M2)
install(FILES
        ${CMAKE_SOURCE_DIR}/build/fixtures/wv-win32-probe-x86.exe
        ${CMAKE_SOURCE_DIR}/build/fixtures/wv-win32-probe-x64.exe
        DESTINATION ${CMAKE_INSTALL_DATADIR}/wineverity/probes
        OPTIONAL)

if(BUILD_TESTING)
    find_package(Qt5 5.11 REQUIRED COMPONENTS Test)
    add_subdirectory(tests/unit)
    if(WINEVERITY_BUILD_GUI)
        add_subdirectory(tests/gui)
    endif()
endif()

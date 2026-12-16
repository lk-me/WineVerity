add_library(wineverity-drivers STATIC
    display/display_driver.h
    display/xvfb_display_driver.h
    display/xvfb_display_driver.cpp
    display/xephyr_display_driver.h
    display/xephyr_display_driver.cpp
)

target_include_directories(wineverity-drivers PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(wineverity-drivers PUBLIC
    Qt5::Core
    Qt5::Gui
    PkgConfig::XCB_DEPS
)

target_compile_options(wineverity-drivers PRIVATE -Wall -Wextra)

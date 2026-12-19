add_library(wineverity-drivers STATIC
    display/display_driver.h
    display/xvfb_display_driver.h
    display/xvfb_display_driver.cpp
    display/xephyr_display_driver.h
    display/xephyr_display_driver.cpp
    vnc/rfb_client.h
    vnc/rfb_client.cpp
)

target_include_directories(wineverity-drivers PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(wineverity-drivers PUBLIC
    Qt5::Core
    Qt5::Gui
    Qt5::Network
)

if(WINEVERITY_ENABLE_XCB)
    target_link_libraries(wineverity-drivers PUBLIC PkgConfig::XCB_DEPS)
    target_compile_definitions(wineverity-drivers PUBLIC WINEVERITY_HAS_XCB=1)
else()
    target_compile_definitions(wineverity-drivers PUBLIC WINEVERITY_HAS_XCB=0)
endif()

target_compile_options(wineverity-drivers PRIVATE -Wall -Wextra)

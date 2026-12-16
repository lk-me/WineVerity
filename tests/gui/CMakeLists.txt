add_executable(test_gui_workbench test_gui_workbench.cpp)
target_link_libraries(test_gui_workbench PRIVATE wineverity-gui-lib Qt5::Test)
target_compile_definitions(test_gui_workbench PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_gui_workbench COMMAND test_gui_workbench)
set_tests_properties(test_gui_workbench PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

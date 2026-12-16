add_executable(test_analyzer test_analyzer.cpp)
target_link_libraries(test_analyzer PRIVATE wineverity-core Qt5::Test)
target_compile_definitions(test_analyzer PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_analyzer COMMAND test_analyzer)

add_executable(test_plan_and_report test_plan_and_report.cpp)
target_link_libraries(test_plan_and_report PRIVATE wineverity-core Qt5::Test)
target_compile_definitions(test_plan_and_report PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_plan_and_report COMMAND test_plan_and_report)

add_executable(test_telemetry_and_display test_telemetry_and_display.cpp)
target_link_libraries(test_telemetry_and_display PRIVATE wineverity-core wineverity-drivers Qt5::Test)
add_test(NAME test_telemetry_and_display COMMAND test_telemetry_and_display)

add_executable(test_parity_and_compare test_parity_and_compare.cpp)
target_link_libraries(test_parity_and_compare PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_parity_and_compare PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_parity_and_compare COMMAND test_parity_and_compare)

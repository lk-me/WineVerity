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

add_executable(test_m1c_g1_g3 test_m1c_g1_g3.cpp)
target_link_libraries(test_m1c_g1_g3 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
add_dependencies(test_m1c_g1_g3 wineverity-cli)
target_compile_definitions(test_m1c_g1_g3 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_m1c_g1_g3 COMMAND test_m1c_g1_g3)

add_executable(test_m1c_review_r1_r5 test_m1c_review_r1_r5.cpp)
target_link_libraries(test_m1c_review_r1_r5 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
add_dependencies(test_m1c_review_r1_r5 wineverity-cli)
target_compile_definitions(test_m1c_review_r1_r5 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_m1c_review_r1_r5 COMMAND test_m1c_review_r1_r5)

add_executable(test_m1c_review_round3 test_m1c_review_round3.cpp)
target_link_libraries(test_m1c_review_round3 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
add_dependencies(test_m1c_review_round3 wineverity-cli)
target_compile_definitions(test_m1c_review_round3 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_m1c_review_round3 COMMAND test_m1c_review_round3)

add_executable(test_m1b_domain_actions test_m1b_domain_actions.cpp)
target_link_libraries(test_m1b_domain_actions PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_m1b_domain_actions PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_m1b_domain_actions COMMAND test_m1b_domain_actions)

add_executable(test_m2_probe_ai_takeover test_m2_probe_ai_takeover.cpp)
target_link_libraries(test_m2_probe_ai_takeover PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_m2_probe_ai_takeover PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_m2_probe_ai_takeover COMMAND test_m2_probe_ai_takeover)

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

add_executable(test_round4_f1_f5_t3_t4_t7 test_round4_f1_f5_t3_t4_t7.cpp)
target_link_libraries(test_round4_f1_f5_t3_t4_t7 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_round4_f1_f5_t3_t4_t7 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_round4_f1_f5_t3_t4_t7 COMMAND test_round4_f1_f5_t3_t4_t7)

add_executable(test_phase2_requirements_spec test_phase2_requirements_spec.cpp)
target_link_libraries(test_phase2_requirements_spec PRIVATE wineverity-core Qt5::Test)
target_compile_definitions(test_phase2_requirements_spec PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_phase2_requirements_spec COMMAND test_phase2_requirements_spec)

add_executable(test_phase3_regression_pack test_phase3_regression_pack.cpp)
target_link_libraries(test_phase3_regression_pack PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_phase3_regression_pack PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_phase3_regression_pack COMMAND test_phase3_regression_pack)

add_executable(test_phase4_wine_index test_phase4_wine_index.cpp)
target_link_libraries(test_phase4_wine_index PRIVATE wineverity-core Qt5::Test)
target_compile_definitions(test_phase4_wine_index PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_phase4_wine_index COMMAND test_phase4_wine_index)

add_executable(test_round5_r1_r4 test_round5_r1_r4.cpp)
target_link_libraries(test_round5_r1_r4 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_round5_r1_r4 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_round5_r1_r4 COMMAND test_round5_r1_r4)

add_executable(test_round5_r5_r9 test_round5_r5_r9.cpp)
target_link_libraries(test_round5_r5_r9 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_round5_r5_r9 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_round5_r5_r9 COMMAND test_round5_r5_r9)

add_executable(test_round6_batch1 test_round6_batch1.cpp)
target_link_libraries(test_round6_batch1 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_round6_batch1 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_round6_batch1 COMMAND test_round6_batch1)

add_executable(test_round6_batch2 test_round6_batch2.cpp)
target_link_libraries(test_round6_batch2 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_round6_batch2 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_round6_batch2 COMMAND test_round6_batch2)

add_executable(test_ai_doc_and_deep_crawl test_ai_doc_and_deep_crawl.cpp)
target_link_libraries(test_ai_doc_and_deep_crawl PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_ai_doc_and_deep_crawl PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_ai_doc_and_deep_crawl COMMAND test_ai_doc_and_deep_crawl)

add_executable(test_review7_batch0 test_review7_batch0.cpp)
target_link_libraries(test_review7_batch0 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_review7_batch0 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_review7_batch0 COMMAND test_review7_batch0)

add_executable(test_review7_batch1 test_review7_batch1.cpp)
target_link_libraries(test_review7_batch1 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_review7_batch1 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_review7_batch1 COMMAND test_review7_batch1)

add_executable(test_review7_batch2 test_review7_batch2.cpp)
target_link_libraries(test_review7_batch2 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_review7_batch2 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_review7_batch2 COMMAND test_review7_batch2)

add_executable(test_review7_followup test_review7_followup.cpp)
target_link_libraries(test_review7_followup PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_review7_followup PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_review7_followup COMMAND test_review7_followup)

add_executable(test_m3_windows_parity test_m3_windows_parity.cpp)
target_link_libraries(test_m3_windows_parity PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_m3_windows_parity PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_m3_windows_parity COMMAND test_m3_windows_parity)

add_executable(test_progress_ai_office_exec test_progress_ai_office_exec.cpp)
target_link_libraries(test_progress_ai_office_exec PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_progress_ai_office_exec PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_progress_ai_office_exec COMMAND test_progress_ai_office_exec)

add_executable(test_universal_u1_u5 test_universal_u1_u5.cpp)
target_link_libraries(test_universal_u1_u5 PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_universal_u1_u5 PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_universal_u1_u5 COMMAND test_universal_u1_u5)

add_executable(test_tutorial_ingestor test_tutorial_ingestor.cpp)
target_link_libraries(test_tutorial_ingestor PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_tutorial_ingestor PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_tutorial_ingestor COMMAND test_tutorial_ingestor)

add_executable(test_dark_ocr_vision_and_pruning test_dark_ocr_vision_and_pruning.cpp)
target_link_libraries(test_dark_ocr_vision_and_pruning PRIVATE wineverity-core wineverity-drivers Qt5::Test)
target_compile_definitions(test_dark_ocr_vision_and_pruning PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_dark_ocr_vision_and_pruning COMMAND test_dark_ocr_vision_and_pruning)

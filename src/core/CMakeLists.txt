find_package(Threads REQUIRED)

add_library(wineverity-core STATIC
    util/qt_compat.h
    model/types.h
    model/types.cpp
    arch/arch_probe.h
    arch/arch_probe.cpp
    analyzer/pe_inspector.h
    analyzer/pe_inspector.cpp
    analyzer/registry_inspector.h
    analyzer/registry_inspector.cpp
    analyzer/desktop_parser.h
    analyzer/desktop_parser.cpp
    analyzer/package_analyzer.h
    analyzer/package_analyzer.cpp
    plan/action_registry.h
    plan/action_registry.cpp
    plan/plan_compiler.h
    plan/plan_compiler.cpp
    spec/requirements_spec.h
    spec/requirements_spec.cpp
    regression/regression_pack.h
    regression/regression_pack.cpp
    wine_trace/wine_call_index.h
    wine_trace/wine_call_index.cpp
    report/archive_validator.h
    report/archive_validator.cpp
    report/result_aggregator.h
    report/result_aggregator.cpp
    report/run_result_loader.h
    report/run_result_loader.cpp
    report/report_writer.h
    report/report_writer.cpp
    monitor/telemetry_monitor.h
    monitor/telemetry_monitor.cpp
    sandbox/l1_sandbox.h
    sandbox/l1_sandbox.cpp
    sandbox/prepared_package.h
    sandbox/prepared_package.cpp
    engine/display_driver_base.cpp
    engine/mock_http_server.h
    engine/mock_http_server.cpp
    engine/step_result.h
    engine/failure_attributor.h
    engine/failure_attributor.cpp
    engine/run_health_monitor.h
    engine/run_health_monitor.cpp
    engine/state_keeper.h
    engine/state_keeper.cpp
    engine/run_session.h
    engine/run_session.cpp
    engine/run_recorder.h
    engine/run_recorder.cpp
    engine/run_finalizer.h
    engine/run_finalizer.cpp
    engine/step_executor.h
    engine/step_executor.cpp
    engine/gui_lifecycle.h
    engine/gui_lifecycle.cpp
    engine/lifecycle_strategy.h
    engine/lifecycle_strategy.cpp
    engine/ui_actions.h
    engine/ui_actions.cpp
    engine/document_actions.h
    engine/document_actions.cpp
    engine/network_actions.h
    engine/network_actions.cpp
    engine/stress_actions.h
    engine/stress_actions.cpp
    engine/high_explorer.h
    engine/high_explorer.cpp
    engine/deep_ui_crawler.h
    engine/deep_ui_crawler.cpp
    engine/vnc_takeover.h
    engine/vnc_takeover.cpp
    engine/telemetry_actions.h
    engine/telemetry_actions.cpp
    engine/case_executor.h
    engine/case_executor.cpp
    engine/test_runner.h
    engine/test_runner.cpp
    probe/control_probe.h
    probe/control_probe.cpp
    probe/capability_probe.h
    probe/capability_probe.cpp
    probe/som_annotator.h
    probe/som_annotator.cpp
    ai/privacy_guard.h
    ai/privacy_guard.cpp
    ai/ai_gateway.h
    ai/ai_gateway.cpp
    ai/app_case_author.h
    ai/app_case_author.cpp
    parity/image_diff.h
    parity/image_diff.cpp
    parity/parity_comparator.h
    parity/parity_comparator.cpp
)

target_include_directories(wineverity-core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/src/drivers
)

target_link_libraries(wineverity-core PUBLIC
    Qt5::Core
    Qt5::Gui
    Qt5::Network
    Threads::Threads
)

target_compile_definitions(wineverity-core PRIVATE
    WV_DEFAULT_PROFILES_DIR="${CMAKE_SOURCE_DIR}/profiles"
)

target_compile_options(wineverity-core PRIVATE -Wall -Wextra)

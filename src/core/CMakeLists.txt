add_library(wineverity-core STATIC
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
    report/archive_validator.h
    report/archive_validator.cpp
    report/result_aggregator.h
    report/result_aggregator.cpp
    report/report_writer.h
    report/report_writer.cpp
    monitor/telemetry_monitor.h
    monitor/telemetry_monitor.cpp
    sandbox/l1_sandbox.h
    sandbox/l1_sandbox.cpp
    engine/display_driver_base.cpp
    engine/step_result.h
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
    engine/ui_actions.h
    engine/ui_actions.cpp
    engine/telemetry_actions.h
    engine/telemetry_actions.cpp
    engine/case_executor.h
    engine/case_executor.cpp
    engine/test_runner.h
    engine/test_runner.cpp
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
)

target_compile_definitions(wineverity-core PRIVATE
    WV_DEFAULT_PROFILES_DIR="${CMAKE_SOURCE_DIR}/profiles"
)

target_compile_options(wineverity-core PRIVATE -Wall -Wextra)

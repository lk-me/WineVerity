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
    plan/plan_compiler.h
    plan/plan_compiler.cpp
    report/result_aggregator.h
    report/result_aggregator.cpp
    report/report_writer.h
    report/report_writer.cpp
    monitor/telemetry_monitor.h
    monitor/telemetry_monitor.cpp
    sandbox/l1_sandbox.h
    sandbox/l1_sandbox.cpp
    engine/display_driver_base.cpp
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

target_compile_options(wineverity-core PRIVATE -Wall -Wextra)

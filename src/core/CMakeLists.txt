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
)

target_include_directories(wineverity-core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(wineverity-core PUBLIC
    Qt5::Core
    Qt5::Gui
    Qt5::Network
)

target_compile_options(wineverity-core PRIVATE -Wall -Wextra)

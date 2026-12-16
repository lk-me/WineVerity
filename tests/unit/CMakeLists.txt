add_executable(test_analyzer test_analyzer.cpp)
target_link_libraries(test_analyzer PRIVATE wineverity-core Qt5::Test)
target_compile_definitions(test_analyzer PRIVATE
    WV_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    WV_BUILD_DIR="${CMAKE_BINARY_DIR}"
)
add_test(NAME test_analyzer COMMAND test_analyzer)

add_executable(wineverity-cli
    main.cpp
)

target_link_libraries(wineverity-cli PRIVATE
    wineverity-core
    wineverity-drivers
)

target_compile_definitions(wineverity-cli PRIVATE
    WV_DEFAULT_PROFILES_DIR="${CMAKE_SOURCE_DIR}/profiles"
)

target_compile_options(wineverity-cli PRIVATE -Wall -Wextra)

install(TARGETS wineverity-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

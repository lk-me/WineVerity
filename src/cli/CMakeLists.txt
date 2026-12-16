add_executable(wineverity-cli
    main.cpp
)

target_link_libraries(wineverity-cli PRIVATE
    wineverity-core
)

target_compile_options(wineverity-cli PRIVATE -Wall -Wextra)

install(TARGETS wineverity-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

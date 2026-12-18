set(CMAKE_AUTORCC ON)

add_library(wineverity-gui-lib STATIC
    i18n/i18n.h
    i18n/i18n.cpp
    models/case_tree_model.h
    models/case_tree_model.cpp
    models/run_document.h
    models/run_document.cpp
    resources/icons.qrc
    theme/app_icon.h
    theme/app_icon.cpp
    theme/apple_theme.h
    theme/apple_theme.cpp
    widgets/apple_widgets.h
    widgets/apple_widgets.cpp
    widgets/ai_case_studio_widget.h
    widgets/ai_case_studio_widget.cpp
    widgets/hud_preview_widget.h
    widgets/hud_preview_widget.cpp
    widgets/parity_compare_widget.h
    widgets/parity_compare_widget.cpp
    widgets/regression_spec_widget.h
    widgets/regression_spec_widget.cpp
    main_window.h
    main_window.cpp
)

target_include_directories(wineverity-gui-lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(wineverity-gui-lib PUBLIC
    wineverity-core
    wineverity-drivers
    Qt5::Widgets
    Qt5::Concurrent
)

target_compile_definitions(wineverity-gui-lib PRIVATE
    WV_GUI_DEFAULT_PROFILES_DIR="${CMAKE_SOURCE_DIR}/profiles"
)

target_compile_options(wineverity-gui-lib PRIVATE -Wall -Wextra)

add_executable(wineverity
    main.cpp
)

target_link_libraries(wineverity PRIVATE
    wineverity-gui-lib
)

target_compile_options(wineverity PRIVATE -Wall -Wextra)

# Compile Qt .ts translation catalogs to .qm when LinguistTools (lrelease) is available
if(Qt5LinguistTools_FOUND)
    set(WV_TS_FILES
        ${CMAKE_SOURCE_DIR}/translations/wineverity_zh_CN.ts
        ${CMAKE_SOURCE_DIR}/translations/wineverity_en_US.ts
    )
    qt5_add_translation(WV_QM_FILES ${WV_TS_FILES})
    add_custom_target(wineverity_translations ALL DEPENDS ${WV_QM_FILES})
    add_dependencies(wineverity wineverity_translations)
    install(FILES ${WV_QM_FILES} DESTINATION ${CMAKE_INSTALL_DATADIR}/wineverity/translations)
endif()

install(TARGETS wineverity RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

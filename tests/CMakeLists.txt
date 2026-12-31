enable_testing()

# Non-GUI core compiled once and shared by the deterministic tests
add_library(UmlCore STATIC
    ../src/CommandBuilder.cpp
    ../src/ProgressParser.cpp
    ../src/DownloadProgressAggregator.cpp
    ../src/ProcessRunner.cpp
    ../src/EngineUpdater.cpp
    ../src/EmbeddedToolsManager.cpp
    ../include/CommandBuilder.h
    ../include/ProgressParser.h
    ../include/DownloadProgressAggregator.h
    ../include/ProcessRunner.h
    ../include/EngineUpdater.h
    ../include/EmbeddedToolsManager.h
)
target_link_libraries(UmlCore PUBLIC Qt6::Core Qt6::Gui Qt6::Network)
target_compile_definitions(UmlCore PUBLIC UML_ALLOW_TEST_OVERRIDES=1)

# Stand-in for yt-dlp.exe used by the offline cleanup test (never touches the network)
add_executable(FakeYtDlp fake_ytdlp.cpp)
target_link_libraries(FakeYtDlp PRIVATE shell32)

add_executable(TestCleanupSafety test_cleanup_safety.cpp)
target_link_libraries(TestCleanupSafety PRIVATE UmlCore)
add_dependencies(TestCleanupSafety FakeYtDlp)
add_test(NAME CleanupSafety COMMAND TestCleanupSafety $<TARGET_FILE:FakeYtDlp>)
set_tests_properties(CleanupSafety PROPERTIES
    ENVIRONMENT "QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestH1FileSafety test_h1_file_safety.cpp)
target_link_libraries(TestH1FileSafety PRIVATE UmlCore)
add_dependencies(TestH1FileSafety FakeYtDlp)
add_test(NAME H1FileSafety COMMAND TestH1FileSafety $<TARGET_FILE:FakeYtDlp>)
set_tests_properties(H1FileSafety PROPERTIES
    ENVIRONMENT "QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestH2ProcessLifecycle test_h2_process_lifecycle.cpp)
target_link_libraries(TestH2ProcessLifecycle PRIVATE UmlCore)
add_dependencies(TestH2ProcessLifecycle FakeYtDlp)
add_test(NAME H2ProcessLifecycle COMMAND TestH2ProcessLifecycle $<TARGET_FILE:FakeYtDlp>)
set_tests_properties(H2ProcessLifecycle PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestH2Ui
    test_h2_ui.cpp
    ../src/MainWindow.cpp
    ../src/SidebarWidget.cpp
    ../src/ToggleSwitch.cpp
    ../src/MainPanel.cpp
    ../include/MainWindow.h
    ../include/SidebarWidget.h
    ../include/ToggleSwitch.h
    ../include/MainPanel.h
    ../resources/resources.qrc
)
target_link_libraries(TestH2Ui PRIVATE UmlCore Qt6::Widgets Qt6::Network)
add_test(NAME H2Ui COMMAND TestH2Ui)
set_tests_properties(H2Ui PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestH3CommandAndCap
    test_h3_command_and_cap.cpp
    ../src/MainWindow.cpp
    ../src/SidebarWidget.cpp
    ../src/ToggleSwitch.cpp
    ../src/MainPanel.cpp
    ../include/MainWindow.h
    ../include/SidebarWidget.h
    ../include/ToggleSwitch.h
    ../include/MainPanel.h
    ../resources/resources.qrc
)
target_link_libraries(TestH3CommandAndCap PRIVATE UmlCore Qt6::Widgets Qt6::Network)
add_dependencies(TestH3CommandAndCap FakeYtDlp)
add_test(NAME H3CommandAndCap COMMAND TestH3CommandAndCap $<TARGET_FILE:FakeYtDlp>)
set_tests_properties(H3CommandAndCap PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestH3Trim test_h3_trim.cpp)
target_link_libraries(TestH3Trim PRIVATE UmlCore)
add_dependencies(TestH3Trim FakeYtDlp UniversalMediaLoader)
add_test(NAME H3Trim COMMAND TestH3Trim $<TARGET_FILE:FakeYtDlp>)
set_tests_properties(H3Trim PROPERTIES
    ENVIRONMENT "QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestProgressPassthrough test_progress_passthrough.cpp)
target_link_libraries(TestProgressPassthrough PRIVATE UmlCore)
add_dependencies(TestProgressPassthrough FakeYtDlp)
add_test(NAME ProgressPassthrough COMMAND TestProgressPassthrough $<TARGET_FILE:FakeYtDlp>)
set_tests_properties(ProgressPassthrough PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestProgressMonotonicity test_progress_monotonicity.cpp)
target_link_libraries(TestProgressMonotonicity PRIVATE UmlCore)
add_test(NAME ProgressMonotonicity COMMAND TestProgressMonotonicity)
set_tests_properties(ProgressMonotonicity PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestProgressFixtures test_progress_fixtures.cpp)
target_link_libraries(TestProgressFixtures PRIVATE UmlCore)
add_test(NAME ProgressFixtures COMMAND TestProgressFixtures "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/progress")
set_tests_properties(ProgressFixtures PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestCommandBuilderArgs test_command_builder_args.cpp)
target_link_libraries(TestCommandBuilderArgs PRIVATE UmlCore)
add_dependencies(TestCommandBuilderArgs FakeYtDlp)
add_test(NAME CommandBuilderArgs COMMAND TestCommandBuilderArgs $<TARGET_FILE:FakeYtDlp>)
set_tests_properties(CommandBuilderArgs PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

# Pure Win32 stand-in for yt-dlp.exe used by the offline EngineUpdater safety test
add_executable(FakeEngineBinary fake_engine_binary.cpp)

add_executable(TestEngineUpdaterSafety test_engine_updater_safety.cpp)
target_link_libraries(TestEngineUpdaterSafety PRIVATE UmlCore)
add_dependencies(TestEngineUpdaterSafety FakeEngineBinary)
add_test(NAME EngineUpdaterSafety COMMAND TestEngineUpdaterSafety $<TARGET_FILE:FakeEngineBinary>)
set_tests_properties(EngineUpdaterSafety PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestUiButtonGuards
    test_ui_button_guards.cpp
    ../src/MainWindow.cpp
    ../src/SidebarWidget.cpp
    ../src/ToggleSwitch.cpp
    ../src/MainPanel.cpp
    ../include/MainWindow.h
    ../include/SidebarWidget.h
    ../include/ToggleSwitch.h
    ../include/MainPanel.h
    ../resources/resources.qrc
)
target_link_libraries(TestUiButtonGuards PRIVATE UmlCore Qt6::Widgets Qt6::Network)
add_test(NAME UiButtonGuards COMMAND TestUiButtonGuards)
set_tests_properties(UiButtonGuards PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestThemeConfigSafety
    test_theme_config_safety.cpp
    ../src/MainWindow.cpp
    ../src/SidebarWidget.cpp
    ../src/ToggleSwitch.cpp
    ../src/MainPanel.cpp
    ../include/MainWindow.h
    ../include/SidebarWidget.h
    ../include/ToggleSwitch.h
    ../include/MainPanel.h
    ../resources/resources.qrc
)
target_link_libraries(TestThemeConfigSafety PRIVATE UmlCore Qt6::Widgets Qt6::Network)
add_test(NAME ThemeConfigSafety COMMAND TestThemeConfigSafety)
set_tests_properties(ThemeConfigSafety PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestQualitySelectorUi
    test_quality_selector_ui.cpp
    ../src/MainWindow.cpp
    ../src/SidebarWidget.cpp
    ../src/ToggleSwitch.cpp
    ../src/MainPanel.cpp
    ../include/MainWindow.h
    ../include/SidebarWidget.h
    ../include/ToggleSwitch.h
    ../include/MainPanel.h
    ../resources/resources.qrc
)
target_link_libraries(TestQualitySelectorUi PRIVATE UmlCore Qt6::Widgets Qt6::Network)
add_test(NAME QualitySelectorUi COMMAND TestQualitySelectorUi)
set_tests_properties(QualitySelectorUi PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_PLUGIN_PATH=$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

add_executable(TestStartupToolsExtraction
    test_startup_tools_extraction.cpp
    fake_embedded_tools.rc
)
target_link_libraries(TestStartupToolsExtraction PRIVATE UmlCore)
add_test(NAME StartupToolsExtraction COMMAND TestStartupToolsExtraction)
set_tests_properties(StartupToolsExtraction PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>"
)

option(BUILD_NETWORK_TESTS "Build tools/tests that need the network or real URLs" OFF)
if(BUILD_NETWORK_TESTS)
    add_executable(ManualRealCleanupRun manual_real_cleanup_run.cpp)
    target_link_libraries(ManualRealCleanupRun PRIVATE UmlCore)

    set(TEST_COMMON_SOURCES
        ../src/MainWindow.cpp
        ../src/SidebarWidget.cpp
        ../src/ToggleSwitch.cpp
        ../src/MainPanel.cpp
        ../src/CommandBuilder.cpp
        ../src/ProgressParser.cpp
        ../src/DownloadProgressAggregator.cpp
        ../src/ProcessRunner.cpp
        ../src/EngineUpdater.cpp
        ../src/EmbeddedToolsManager.cpp
        ../resources/resources.qrc
    )

    set(TEST_COMMON_HEADERS
        ../include/MainWindow.h
        ../include/SidebarWidget.h
        ../include/ToggleSwitch.h
        ../include/MainPanel.h
        ../include/CommandBuilder.h
        ../include/ProgressParser.h
        ../include/DownloadProgressAggregator.h
        ../include/ProcessRunner.h
        ../include/EngineUpdater.h
        ../include/EmbeddedToolsManager.h
    )

    add_executable(TestPlaylistCancelSpec
        test_playlist_cancel_spec.cpp
        ${TEST_COMMON_SOURCES}
        ${TEST_COMMON_HEADERS}
    )
    target_link_libraries(TestPlaylistCancelSpec PRIVATE Qt6::Widgets Qt6::Network)
    target_compile_definitions(TestPlaylistCancelSpec PRIVATE UML_ALLOW_TEST_OVERRIDES=1)

    add_executable(TestTwitchErrorSpec
        test_twitch_error_spec.cpp
        ${TEST_COMMON_SOURCES}
        ${TEST_COMMON_HEADERS}
    )
    target_link_libraries(TestTwitchErrorSpec PRIVATE Qt6::Widgets Qt6::Network)
    target_compile_definitions(TestTwitchErrorSpec PRIVATE UML_ALLOW_TEST_OVERRIDES=1)
endif()

if(MSVC)
    target_compile_options(FakeYtDlp PRIVATE /utf-8)
    target_compile_options(TestCleanupSafety PRIVATE /utf-8)
    target_compile_options(TestH1FileSafety PRIVATE /utf-8)
    target_compile_options(TestH2ProcessLifecycle PRIVATE /utf-8)
    target_compile_options(TestH2Ui PRIVATE /utf-8)
    target_compile_options(TestH3CommandAndCap PRIVATE /utf-8)
    target_compile_options(TestH3Trim PRIVATE /utf-8)
    target_compile_options(TestProgressPassthrough PRIVATE /utf-8)
    target_compile_options(TestProgressMonotonicity PRIVATE /utf-8)
    target_compile_options(TestProgressFixtures PRIVATE /utf-8)
    target_compile_options(TestCommandBuilderArgs PRIVATE /utf-8)
    target_compile_options(FakeEngineBinary PRIVATE /utf-8)
    target_compile_options(TestEngineUpdaterSafety PRIVATE /utf-8)
    target_compile_options(TestUiButtonGuards PRIVATE /utf-8)
    target_compile_options(TestThemeConfigSafety PRIVATE /utf-8)
    target_compile_options(TestStartupToolsExtraction PRIVATE /utf-8)
    if(BUILD_NETWORK_TESTS)
        target_compile_options(ManualRealCleanupRun PRIVATE /utf-8)
        target_compile_options(TestPlaylistCancelSpec PRIVATE /utf-8)
        target_compile_options(TestTwitchErrorSpec PRIVATE /utf-8)
    endif()
endif()

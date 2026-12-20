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

add_executable(TestTwitchErrorSpec
    test_twitch_error_spec.cpp
    ${TEST_COMMON_SOURCES}
    ${TEST_COMMON_HEADERS}
)
target_link_libraries(TestTwitchErrorSpec PRIVATE Qt6::Widgets Qt6::Network)

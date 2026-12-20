cmake_minimum_required(VERSION 3.16)
project(UniversalMediaLoader VERSION 2.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_PREFIX_PATH)
    if(EXISTS "C:/Qt/6.8.3/msvc2022_64")
        list(APPEND CMAKE_PREFIX_PATH "C:/Qt/6.8.3/msvc2022_64")
    elseif(EXISTS "C:/Qt/6.7.0/msvc2019_64")
        list(APPEND CMAKE_PREFIX_PATH "C:/Qt/6.7.0/msvc2019_64")
    endif()
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 COMPONENTS Widgets Network REQUIRED)

set(_UML_HAS_LOCAL_FFMPEG FALSE)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ffmpeg/ffmpeg.exe" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ffmpeg/ffprobe.exe")
    set(_UML_HAS_LOCAL_FFMPEG TRUE)
endif()
option(UML_EMBED_FFMPEG "Embed ffmpeg.exe and ffprobe.exe into UniversalMediaLoader.exe via app.rc" ${_UML_HAS_LOCAL_FFMPEG})
if(UML_EMBED_FFMPEG AND NOT _UML_HAS_LOCAL_FFMPEG)
    message(FATAL_ERROR
        "UML_EMBED_FFMPEG=ON requires ffmpeg/ffmpeg.exe and ffmpeg/ffprobe.exe. "
        "Place them under ffmpeg/ or configure with -DUML_EMBED_FFMPEG=OFF.")
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/include/AppVersion.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/AppVersion.h"
    @ONLY
)

include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)

set(SOURCES
    src/main.cpp
    src/MainWindow.cpp
    src/SidebarWidget.cpp
    src/ToggleSwitch.cpp
    src/MainPanel.cpp
    src/CommandBuilder.cpp
    src/ProgressParser.cpp
    src/DownloadProgressAggregator.cpp
    src/ProcessRunner.cpp
    src/EngineUpdater.cpp
    src/EmbeddedToolsManager.cpp
)

set(HEADERS
    include/MainWindow.h
    include/SidebarWidget.h
    include/ToggleSwitch.h
    include/MainPanel.h
    include/CommandBuilder.h
    include/ProgressParser.h
    include/DownloadProgressAggregator.h
    include/ProcessRunner.h
    include/EngineUpdater.h
    include/EmbeddedToolsManager.h
)

set(RESOURCES
    resources/resources.qrc
    resources/app.rc
)

add_executable(UniversalMediaLoader WIN32
    ${SOURCES}
    ${HEADERS}
    ${RESOURCES}
)
target_link_libraries(UniversalMediaLoader PRIVATE Qt6::Widgets Qt6::Network)

option(BUILD_TESTS "Build unit/integration tests" OFF)
if(BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(WIN32)
    get_filename_component(_UML_QT_BIN_DIR "${Qt6_DIR}/../../../bin" ABSOLUTE)
    find_program(WINDEPLOYQT_EXECUTABLE windeployqt
        HINTS "${_UML_QT_BIN_DIR}" "C:/Qt/6.8.3/msvc2022_64/bin" "C:/Qt/6.7.0/msvc2019_64/bin"
    )
    if(WINDEPLOYQT_EXECUTABLE)
        add_custom_command(TARGET UniversalMediaLoader POST_BUILD
            COMMAND ${WINDEPLOYQT_EXECUTABLE}
                --dir $<TARGET_FILE_DIR:UniversalMediaLoader>
                $<TARGET_FILE:UniversalMediaLoader>
            COMMENT "Running windeployqt for UniversalMediaLoader..."
        )
    endif()
endif()

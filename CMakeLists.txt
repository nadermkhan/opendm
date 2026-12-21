cmake_minimum_required(VERSION 3.20)

# Single source of truth for versioning: VERSION file
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" OPENDM_VERSION_RAW)
string(STRIP "${OPENDM_VERSION_RAW}" OPENDM_VERSION_STR)
if(OPENDM_VERSION_STR MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    set(OPENDM_VERSION_MAJOR "${CMAKE_MATCH_1}")
    set(OPENDM_VERSION_MINOR "${CMAKE_MATCH_2}")
    set(OPENDM_VERSION_PATCH "${CMAKE_MATCH_3}")
else()
    message(FATAL_ERROR "Invalid VERSION file contents: '${OPENDM_VERSION_STR}'")
endif()

set(OPENDM_BUILD_COMMIT "")
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE OPENDM_BUILD_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
endif()

project(OpenDM VERSION "${OPENDM_VERSION_MAJOR}.${OPENDM_VERSION_MINOR}.${OPENDM_VERSION_PATCH}" LANGUAGES C CXX)

file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/generated")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/version.hpp.in"
    "${CMAKE_BINARY_DIR}/generated/opendm_version.hpp"
    @ONLY
)

# Bundle CHANGELOG.md for offline "What's New" display
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.md")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/CHANGELOG.md" OPENDM_CHANGELOG_CONTENT)
else()
    set(OPENDM_CHANGELOG_CONTENT "")
endif()
file(WRITE "${CMAKE_BINARY_DIR}/generated/opendm_whats_new.hpp"
"#pragma once\n\nnamespace opendm {\ninline constexpr const char* OPENDM_BUNDLED_CHANGELOG = R\"OPENDM_CL(${OPENDM_CHANGELOG_CONTENT})OPENDM_CL\";\n} // namespace opendm\n"
)

if(WIN32)
    enable_language(RC)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Threads REQUIRED)
find_package(CURL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    find_path(NLOHMANN_JSON_INCLUDE_DIR nlohmann/json.hpp REQUIRED)
endif()

if(WIN32)
    set(OPENDM_WIN32_LIBS
        comctl32
        gdi32
        gdiplus
        user32
        kernel32
        shell32
        shlwapi
        ole32
        uxtheme
        ws2_32
    )
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4)
endif()

include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
    ${CURL_INCLUDE_DIRS}
    ${ZLIB_INCLUDE_DIRS}
)
if(NLOHMANN_JSON_INCLUDE_DIR)
    include_directories(${NLOHMANN_JSON_INCLUDE_DIR})
endif()

# Core engine library
add_library(opendm_core STATIC
    src/core/win32_unicode.cpp
    src/core/curl_utils.cpp
    src/core/chunk_manager.cpp
    src/core/speed_limiter.cpp
    src/core/download_session.cpp
    src/core/download_queue.cpp
    src/core/zip_previewer.cpp
    src/core/site_grabber.cpp
    src/core/site_logon.cpp
    src/core/batch_importer.cpp
    src/core/media_muxer.cpp
    src/core/dash_parser.cpp
    src/core/hls_parser.cpp
    src/core/update_checker.cpp
    src/core/youtube_engine.cpp
    src/core/post_download.cpp
    src/core/native_host_setup.cpp
    src/cli/cli_parser.cpp
    src/ipc/ipc_server.cpp
)

target_link_libraries(opendm_core PUBLIC
    CURL::libcurl
    ZLIB::ZLIB
    Threads::Threads
)
if(TARGET nlohmann_json::nlohmann_json)
    target_link_libraries(opendm_core PUBLIC nlohmann_json::nlohmann_json)
endif()

if(WIN32)
    target_link_libraries(opendm_core PUBLIC ws2_32 shlwapi ole32 advapi32 oleaut32 uuid)
endif()

# Main executable
if(WIN32)
    add_executable(opendm WIN32
        src/ui_win32/dpi_helper.cpp
        src/ui_win32/win32_assets.cpp
        src/ui_win32/win32_dialogs_common.cpp
        src/ui_win32/win32_add_url_dialog.cpp
        src/ui_win32/win32_download_info_dialog.cpp
        src/ui_win32/win32_download_complete_dialog.cpp
        src/ui_win32/win32_progress_dialog.cpp
        src/ui_win32/win32_options_dialog.cpp
        src/ui_win32/win32_about_dialog.cpp
        src/ui_win32/win32_update_dialog.cpp
        src/ui_win32/win32_whats_new_dialog.cpp
        src/ui_win32/win32_properties_dialog.cpp
        src/ui_win32/win32_zip_preview_dialog.cpp
        src/ui_win32/win32_youtube_format_dialog.cpp
        src/ui_win32/win32_youtube_playlist_dialog.cpp
        src/ui_win32/win32_grabber_dialog.cpp
        src/ui_win32/win32_main_window.cpp
        src/ui_win32/opendm.rc
        src/main.cpp
    )

    target_link_libraries(opendm PRIVATE
        opendm_core
        ${OPENDM_WIN32_LIBS}
    )

    if(MSVC)
        set_target_properties(opendm PROPERTIES LINK_FLAGS "/ENTRY:mainCRTStartup")
    endif()

    # Copy data directory into build directory for easy local running
    add_custom_command(TARGET opendm POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/data
            $<TARGET_FILE_DIR:opendm>/data
    )
else()
    add_executable(opendm
        src/ui/ui_assets.cpp
        src/ui/add_url_dialog.cpp
        src/ui/download_info_dialog.cpp
        src/ui/options_dialog.cpp
        src/ui/about_dialog.cpp
        src/ui/update_dialog.cpp
        src/ui/whats_new_dialog.cpp
        src/ui/progress_dialog.cpp
        src/ui/download_complete_dialog.cpp
        src/ui/properties_dialog.cpp
        src/ui/zip_preview_dialog.cpp
        src/ui/youtube_format_dialog.cpp
        src/ui/youtube_playlist_dialog.cpp
        src/ui/grabber_dialog.cpp
        src/ui/linux_tray_icon.cpp
        src/ui/main_window.cpp
        src/main.cpp
    )

    target_link_libraries(opendm PRIVATE
        opendm_core
        PkgConfig::GTK4
    )
endif()

# Native Messaging Host for Chrome / Firefox WebExtension
add_executable(opendm-native-host
    src/ipc/native_msg_host.cpp
)

target_link_libraries(opendm-native-host PRIVATE
    opendm_core
)
if(WIN32)
    target_link_libraries(opendm-native-host PRIVATE shlwapi ws2_32 user32)
endif()

# Test suite
enable_testing()

add_executable(test_chunk_manager
    tests/test_chunk_manager.cpp
)
target_link_libraries(test_chunk_manager PRIVATE
    opendm_core
)
add_test(NAME ChunkManagerTest COMMAND test_chunk_manager)

add_executable(test_zip_previewer
    tests/test_zip_previewer.cpp
)
target_link_libraries(test_zip_previewer PRIVATE
    opendm_core
)
add_test(NAME ZipPreviewerTest COMMAND test_zip_previewer)

add_executable(test_media_muxer
    tests/test_media_muxer.cpp
)
target_link_libraries(test_media_muxer PRIVATE
    opendm_core
)
add_test(NAME MediaMuxerTest COMMAND test_media_muxer)

add_executable(test_integration
    tests/test_integration.cpp
)
target_link_libraries(test_integration PRIVATE
    opendm_core
)
add_test(NAME IntegrationTest COMMAND test_integration)

add_executable(test_dash_parser
    tests/test_dash_parser.cpp
)
target_link_libraries(test_dash_parser PRIVATE
    opendm_core
)
add_test(NAME DashParserTest COMMAND test_dash_parser)

add_executable(test_hls_parser
    tests/test_hls_parser.cpp
)
target_link_libraries(test_hls_parser PRIVATE
    opendm_core
)
add_test(NAME HlsParserTest COMMAND test_hls_parser)

add_executable(test_update_checker
    tests/test_update_checker.cpp
)
target_link_libraries(test_update_checker PRIVATE
    opendm_core
)
add_test(NAME UpdateCheckerTest COMMAND test_update_checker)

add_executable(test_session_pause
    tests/test_session_pause.cpp
)
target_link_libraries(test_session_pause PRIVATE
    opendm_core
)
add_test(NAME SessionPauseTest COMMAND test_session_pause)

add_executable(test_youtube_engine
    tests/test_youtube_engine.cpp
)
target_link_libraries(test_youtube_engine PRIVATE
    opendm_core
)
add_test(NAME YouTubeEngineTest COMMAND test_youtube_engine)

add_executable(test_youtube_playlist
    tests/test_youtube_playlist.cpp
)
target_link_libraries(test_youtube_playlist PRIVATE
    opendm_core
)
add_test(NAME YouTubePlaylistTest COMMAND test_youtube_playlist)

if(WIN32)
    add_executable(test_completion_dialog
        tests/test_completion_dialog.cpp
        src/ui_win32/dpi_helper.cpp
        src/ui_win32/win32_assets.cpp
        src/ui_win32/win32_dialogs_common.cpp
        src/ui_win32/win32_add_url_dialog.cpp
        src/ui_win32/win32_download_info_dialog.cpp
        src/ui_win32/win32_download_complete_dialog.cpp
        src/ui_win32/win32_progress_dialog.cpp
        src/ui_win32/win32_options_dialog.cpp
        src/ui_win32/win32_about_dialog.cpp
        src/ui_win32/win32_update_dialog.cpp
        src/ui_win32/win32_whats_new_dialog.cpp
        src/ui_win32/win32_properties_dialog.cpp
        src/ui_win32/win32_zip_preview_dialog.cpp
        src/ui_win32/win32_youtube_format_dialog.cpp
        src/ui_win32/win32_youtube_playlist_dialog.cpp
        src/ui_win32/win32_grabber_dialog.cpp
        src/ui_win32/win32_main_window.cpp
        src/ui_win32/opendm.rc
    )
    target_link_libraries(test_completion_dialog PRIVATE
        opendm_core
        ${OPENDM_WIN32_LIBS}
    )
else()
    add_executable(test_completion_dialog
        tests/test_completion_dialog.cpp
    )
    target_link_libraries(test_completion_dialog PRIVATE
        opendm_core
    )
endif()
add_test(NAME CompletionDialogTest COMMAND test_completion_dialog)

# Ensure assertions remain enabled in test suites across all build types
foreach(test_tgt test_chunk_manager test_zip_previewer test_media_muxer test_integration test_dash_parser test_hls_parser test_update_checker test_session_pause test_youtube_engine test_youtube_playlist test_completion_dialog)
    target_compile_options(${test_tgt} PRIVATE -UNDEBUG)
    if(WIN32)
        target_link_libraries(${test_tgt} PRIVATE ws2_32 shlwapi)
    endif()
endforeach()

# Installation targets
if(NOT WIN32)
    include(GNUInstallDirs)
    install(TARGETS opendm opendm-native-host
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    install(DIRECTORY data/icons/hicolor/ DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor)
    install(FILES data/opendm.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES data/io.github.opendm.OpenDM.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
    install(FILES CHANGELOG.md DESTINATION ${CMAKE_INSTALL_DATADIR}/opendm)
    install(DIRECTORY data/ui_assets/ DESTINATION ${CMAKE_INSTALL_DATADIR}/opendm/ui_assets)
    install(FILES src/ui/style.css DESTINATION ${CMAKE_INSTALL_DATADIR}/opendm)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dist/opendm_extension.xpi")
        install(FILES dist/opendm_extension.xpi DESTINATION ${CMAKE_INSTALL_DATADIR}/opendm)
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dist/opendm-extension-chromium.zip")
        install(FILES dist/opendm-extension-chromium.zip DESTINATION ${CMAKE_INSTALL_DATADIR}/opendm)
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dist/extension")
        install(DIRECTORY dist/extension/ DESTINATION ${CMAKE_INSTALL_DATADIR}/opendm/extension)
    endif()

    # Browser Native Messaging Manifests
    install(FILES data/native-messaging/com.opendm.host.firefox.json
        DESTINATION lib/mozilla/native-messaging-hosts
        RENAME com.opendm.host.json
    )
    install(FILES data/native-messaging/com.opendm.host.chrome.json
        DESTINATION /etc/opt/chrome/native-messaging-hosts
        RENAME com.opendm.host.json
    )
    install(FILES data/native-messaging/com.opendm.host.chrome.json
        DESTINATION /etc/chromium/native-messaging-hosts
        RENAME com.opendm.host.json
    )
    install(FILES data/native-messaging/com.opendm.host.chrome.json
        DESTINATION /etc/opt/edge/native-messaging-hosts
        RENAME com.opendm.host.json
    )
    install(FILES data/native-messaging/com.opendm.host.chrome.json
        DESTINATION /etc/brave/native-messaging-hosts
        RENAME com.opendm.host.json
    )

    # CPack Debian Package Configuration
    set(CPACK_PACKAGE_NAME "opendm")
    set(CPACK_PACKAGE_VENDOR "OpenDM Development Team")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "High-speed dynamic multipart download manager (IDM Architecture)")
    set(CPACK_PACKAGE_VERSION_MAJOR ${OPENDM_VERSION_MAJOR})
    set(CPACK_PACKAGE_VERSION_MINOR ${OPENDM_VERSION_MINOR})
    set(CPACK_PACKAGE_VERSION_PATCH ${OPENDM_VERSION_PATCH})
    set(CPACK_PACKAGE_VERSION "${OPENDM_VERSION_STR}")
    set(CPACK_PACKAGE_CONTACT "OpenDM Development Team <contact@opendm.org>")
    set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/nadermkhan/opendm")
    set(CPACK_GENERATOR "DEB")
    set(CPACK_DEBIAN_PACKAGE_NAME "opendm")
    set(CPACK_DEBIAN_PACKAGE_SECTION "net")
    set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
    set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "OpenDM Development Team <contact@opendm.org>")
    set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/nadermkhan/opendm")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_SUGGESTS "ffmpeg")

    include(CPack)
else()
    install(TARGETS opendm opendm-native-host
        RUNTIME DESTINATION bin
    )
    install(DIRECTORY data/ DESTINATION bin/data)
    install(FILES scripts/install_native_host.ps1 DESTINATION bin)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/dist/extension")
        install(DIRECTORY dist/extension/ DESTINATION bin/extension)
    endif()
endif()

cmake_minimum_required(VERSION 3.24)
project(BiliDesktop VERSION 1.0.4 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(bili_third_party STATIC
    third_party/qrcodegen/qrcodegen.cpp
    third_party/miniz/miniz.c
)
target_include_directories(bili_third_party PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/nlohmann
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/qrcodegen
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz
)
if(MSVC)
    target_compile_options(bili_third_party PRIVATE /W0 /utf-8)
    target_compile_definitions(bili_third_party PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_library(bili_core STATIC
    src/core/utf8.cpp
    src/core/localizer.cpp
    src/core/app_settings.cpp
    src/core/credential_store.cpp
    src/core/startup_registration.cpp
    src/core/single_instance.cpp
    src/core/http_client.cpp
    src/core/sqlite_loader.cpp
    src/core/backup_store.cpp
    src/core/bili_api.cpp
    src/core/download_naming.cpp
    src/core/audio_metadata.cpp
    src/core/media_tools.cpp
    src/core/aria2_session.cpp
    src/core/ranged_download.cpp
    src/core/media_download.cpp
    src/core/download_queue.cpp
    src/core/batch_engine.cpp
    src/core/backup_engine.cpp
    src/core/keyword_engine.cpp
    src/core/live_flv.cpp
    src/core/live_hls.cpp
    src/core/live_danmaku.cpp
    src/core/live_merge.cpp
    src/core/live_replay.cpp
    src/core/live_engine.cpp
    src/core/update_checker.cpp
)
target_include_directories(bili_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/res
)
target_link_libraries(bili_core PUBLIC
    bili_third_party
    winhttp
    crypt32
    bcrypt
    shlwapi
    ole32
    uuid
    shell32
    version
    advapi32
    ws2_32
)
target_compile_definitions(bili_core PUBLIC
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A000008
)
if(MSVC)
    target_compile_options(bili_core PRIVATE /W4 /utf-8 /EHsc /wd4100 /wd4244 /wd4267)
    target_compile_definitions(bili_core PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(BiliDesktop WIN32
    src/ui/main.cpp
    src/ui/dpi_theme.cpp
    src/ui/listview_helpers.cpp
    src/ui/tray_controller.cpp
    src/ui/audio_options_panel.cpp
    src/ui/batch_view.cpp
    src/ui/parse_tab.cpp
    src/ui/search_tab.cpp
    src/ui/uploader_tab.cpp
    src/ui/favorites_tab.cpp
    src/ui/keyword_tab.cpp
    src/ui/live_tab.cpp
    src/ui/download_queue_window.cpp
    src/ui/settings_window.cpp
    src/ui/about_window.cpp
    src/ui/qr_window.cpp
    src/ui/cookie_login_window.cpp
    src/ui/live_events_window.cpp
    src/ui/live_replay_window.cpp
    src/ui/update_window.cpp
    src/ui/main_window.cpp
    res/BiliDesktop.rc
)
target_link_libraries(BiliDesktop PRIVATE
    bili_core
    comctl32
    uxtheme
    gdi32
    user32
    windowscodecs
    dwmapi
)
if(MSVC)
    target_compile_options(BiliDesktop PRIVATE /W4 /utf-8 /EHsc /wd4100 /wd4244 /wd4267)
    target_compile_definitions(BiliDesktop PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_options(BiliDesktop PRIVATE /MANIFEST:NO /SUBSYSTEM:WINDOWS)
endif()

enable_testing()
add_executable(BiliDesktopTests
    tests/bili_tests.cpp
    src/ui/dpi_theme.cpp
    res/BiliDesktop.rc
)
target_link_libraries(BiliDesktopTests PRIVATE
    bili_core
    comctl32
    uxtheme
    gdi32
    user32
    windowscodecs
)
if(MSVC)
    target_compile_options(BiliDesktopTests PRIVATE /W4 /utf-8 /EHsc /wd4100 /wd4244 /wd4267)
    target_compile_definitions(BiliDesktopTests PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_link_options(BiliDesktopTests PRIVATE /MANIFEST:NO /SUBSYSTEM:CONSOLE)
endif()
add_test(NAME BiliDesktopTests COMMAND BiliDesktopTests)

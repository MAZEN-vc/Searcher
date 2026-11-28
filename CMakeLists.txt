cmake_minimum_required(VERSION 3.20)
cmake_policy(SET CMP0091 NEW)

project(Searcher VERSION 1.0.3 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static MSVC C/C++ runtime (/MT for Release, /MTd for Debug) so Searcher.exe
# does not depend on VCRUNTIME140.dll / MSVCP140.dll at runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(APP_GITHUB_REPO "MAZEN-vc/Searcher" CACHE STRING "GitHub owner/repo for release update checks")

if(MSVC)
    add_compile_options(
        $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
        $<$<COMPILE_LANGUAGE:CXX>:/W4>
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/O2>
    )
endif()

add_compile_definitions(
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
)

find_package(Python3 COMPONENTS Interpreter REQUIRED)

# Locate Microsoft.Web.WebView2 SDK:
# 1) Explicit -DWEBVIEW2_SDK_DIR=<path>
# 2) Local NuGet cache (%USERPROFILE%\.nuget\packages\microsoft.web.webview2\<ver>)
# 3) Automatic reproducible download into ${CMAKE_BINARY_DIR}/_deps/webview2
set(WEBVIEW2_SDK_DIR "" CACHE PATH "Path to Microsoft.Web.WebView2 NuGet package or build/native directory")
set(WEBVIEW2_FALLBACK_VERSION "1.0.2903.40" CACHE STRING "Microsoft.Web.WebView2 NuGet version to download if not found locally")

set(WEBVIEW2_NATIVE_DIR "")
if(WEBVIEW2_SDK_DIR)
    file(TO_CMAKE_PATH "${WEBVIEW2_SDK_DIR}" _wv2_user_dir)
    if(EXISTS "${_wv2_user_dir}/include/WebView2.h" AND EXISTS "${_wv2_user_dir}/x64/WebView2LoaderStatic.lib")
        set(WEBVIEW2_NATIVE_DIR "${_wv2_user_dir}")
    elseif(EXISTS "${_wv2_user_dir}/build/native/include/WebView2.h" AND EXISTS "${_wv2_user_dir}/build/native/x64/WebView2LoaderStatic.lib")
        set(WEBVIEW2_NATIVE_DIR "${_wv2_user_dir}/build/native")
    endif()
else()
    if(DEFINED ENV{USERPROFILE} AND NOT "$ENV{USERPROFILE}" STREQUAL "")
        file(TO_CMAKE_PATH "$ENV{USERPROFILE}" _user_profile)
        set(_wv2_pkg_root "${_user_profile}/.nuget/packages/microsoft.web.webview2")
        if(EXISTS "${_wv2_pkg_root}")
            file(GLOB _wv2_candidates LIST_DIRECTORIES true "${_wv2_pkg_root}/*")
            set(_best_ver "")
            foreach(_cand IN LISTS _wv2_candidates)
                if(IS_DIRECTORY "${_cand}" AND
                   EXISTS "${_cand}/build/native/include/WebView2.h" AND
                   EXISTS "${_cand}/build/native/x64/WebView2LoaderStatic.lib")
                    get_filename_component(_cand_ver "${_cand}" NAME)
                    if(_cand_ver MATCHES "^[0-9]+(\\.[0-9]+)*$")
                        if("${_best_ver}" STREQUAL "" OR "${_cand_ver}" VERSION_GREATER "${_best_ver}")
                            set(_best_ver "${_cand_ver}")
                            set(WEBVIEW2_NATIVE_DIR "${_cand}/build/native")
                        endif()
                    endif()
                endif()
            endforeach()
        endif()
    endif()

    if(NOT WEBVIEW2_NATIVE_DIR)
        set(_wv2_deps_dir "${CMAKE_BINARY_DIR}/_deps/webview2")
        set(_wv2_archive "${_wv2_deps_dir}/Microsoft.Web.WebView2.${WEBVIEW2_FALLBACK_VERSION}.zip")
        if(NOT EXISTS "${_wv2_deps_dir}/build/native/include/WebView2.h" OR
           NOT EXISTS "${_wv2_deps_dir}/build/native/x64/WebView2LoaderStatic.lib")
            file(MAKE_DIRECTORY "${_wv2_deps_dir}")
            set(_wv2_url "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/${WEBVIEW2_FALLBACK_VERSION}")
            message(STATUS "Microsoft.Web.WebView2 not found locally; downloading ${WEBVIEW2_FALLBACK_VERSION} from ${_wv2_url}")
            file(DOWNLOAD "${_wv2_url}" "${_wv2_archive}"
                STATUS _wv2_dl_status
                SHOW_PROGRESS
                TLS_VERIFY ON
            )
            list(GET _wv2_dl_status 0 _wv2_dl_code)
            list(GET _wv2_dl_status 1 _wv2_dl_msg)
            if(NOT _wv2_dl_code EQUAL 0)
                file(REMOVE "${_wv2_archive}")
                message(FATAL_ERROR "Failed to download Microsoft.Web.WebView2 (${_wv2_dl_code}: ${_wv2_dl_msg}). Pass -DWEBVIEW2_SDK_DIR=<path>.")
            endif()
            file(ARCHIVE_EXTRACT INPUT "${_wv2_archive}" DESTINATION "${_wv2_deps_dir}")
        endif()
        if(EXISTS "${_wv2_deps_dir}/build/native/include/WebView2.h" AND
           EXISTS "${_wv2_deps_dir}/build/native/x64/WebView2LoaderStatic.lib")
            set(WEBVIEW2_NATIVE_DIR "${_wv2_deps_dir}/build/native")
        endif()
    endif()
endif()

if(NOT WEBVIEW2_NATIVE_DIR)
    message(FATAL_ERROR "Could not locate Microsoft.Web.WebView2 SDK (WebView2.h and x64/WebView2LoaderStatic.lib). Pass -DWEBVIEW2_SDK_DIR=<path>.")
endif()

set(WEBVIEW2_INCLUDE_DIR "${WEBVIEW2_NATIVE_DIR}/include")
set(WEBVIEW2_STATIC_LIB "${WEBVIEW2_NATIVE_DIR}/x64/WebView2LoaderStatic.lib")

if(NOT EXISTS "${WEBVIEW2_INCLUDE_DIR}/WebView2.h")
    message(FATAL_ERROR "Missing WebView2.h in ${WEBVIEW2_INCLUDE_DIR}")
endif()
if(NOT EXISTS "${WEBVIEW2_STATIC_LIB}")
    message(FATAL_ERROR "Missing x64/WebView2LoaderStatic.lib at ${WEBVIEW2_STATIC_LIB}")
endif()

message(STATUS "Using WebView2 SDK: ${WEBVIEW2_NATIVE_DIR}")

# Generated build artifacts (kept strictly inside build/ so the source tree stays clean)
set(GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GENERATED_DIR}")
file(TO_CMAKE_PATH "${GENERATED_DIR}" GENERATED_DIR_FWD)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/util/app_version.hpp.in"
    "${GENERATED_DIR}/app_version.hpp"
    @ONLY
)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.manifest.in"
    "${GENERATED_DIR}/app.manifest"
    @ONLY
)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.rc.in"
    "${GENERATED_DIR}/app.rc"
    @ONLY
)

# Core library (shared by Searcher executable and unit tests)
add_library(searcher_core STATIC
    src/app/alignment_guides.cpp
    src/app/updater.cpp
    src/util/utf8.cpp
    src/util/json.cpp
    src/util/paths.cpp
    src/config/settings.cpp
    src/config/frecency.cpp
    src/index/file_index.cpp
    src/index/exclusion_filter.cpp
    src/index/ntfs_engine.cpp
    src/index/crawler_engine.cpp
    src/index/dir_watcher.cpp
    src/index/binary_cache.cpp
    src/index/index_manager.cpp
    src/search/query_parser.cpp
    src/search/fuzzy_matcher.cpp
    src/search/search_engine.cpp
    src/shell/shell_actions.cpp
    src/shell/startup_manager.cpp
)

target_include_directories(searcher_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GENERATED_DIR}"
)

target_link_libraries(searcher_core PUBLIC
    shell32
    shlwapi
    ole32
    oleaut32
    advapi32
    user32
    taskschd
    uuid
    winhttp
    bcrypt
)

# Pack UI assets into generated C++ byte arrays
file(GLOB_RECURSE UI_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ui/*")
set(UI_ASSETS_HPP "${GENERATED_DIR}/ui_assets.hpp")
set(UI_ASSETS_CPP "${GENERATED_DIR}/ui_assets.cpp")

add_custom_command(
    OUTPUT "${UI_ASSETS_HPP}" "${UI_ASSETS_CPP}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${GENERATED_DIR}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack_ui.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/ui" "${GENERATED_DIR}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/pack_ui.py" ${UI_FILES}
    COMMENT "Packing UI assets into ${GENERATED_DIR}"
    VERBATIM
)

# Generate application icon inside build/generated (never dirties resources/)
set(APP_ICON_PATH "${GENERATED_DIR}/searcher.ico")
add_custom_command(
    OUTPUT "${APP_ICON_PATH}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${GENERATED_DIR}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_icon.py" "${APP_ICON_PATH}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_icon.py"
    COMMENT "Generating application icon ${APP_ICON_PATH}"
    VERBATIM
)

set_source_files_properties("${GENERATED_DIR}/app.rc" PROPERTIES
    OBJECT_DEPENDS "${APP_ICON_PATH};${GENERATED_DIR}/app.manifest"
)

# Main WIN32 executable
add_executable(Searcher WIN32
    src/shell/icon_cache.cpp
    src/shell/preview_provider.cpp
    src/app/alignment_guide_overlay.cpp
    src/app/tray_icon.cpp
    src/app/ipc_bridge.cpp
    src/app/window_backdrop.cpp
    src/app/widget_window.cpp
    src/app/window_manager.cpp
    src/main.cpp
    "${UI_ASSETS_CPP}"
    "${UI_ASSETS_HPP}"
    "${GENERATED_DIR}/app.rc"
    "${APP_ICON_PATH}"
)

target_include_directories(Searcher PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${GENERATED_DIR}"
    "${WEBVIEW2_INCLUDE_DIR}"
)

target_link_libraries(Searcher PRIVATE
    searcher_core
    "${WEBVIEW2_STATIC_LIB}"
    dwmapi
    shell32
    shlwapi
    ole32
    oleaut32
    windowscodecs
    comctl32
    advapi32
    user32
    gdi32
    taskschd
    comsupp
    uuid
    propsys
    version
    winhttp
    bcrypt
)

if(MSVC)
    target_link_options(Searcher PRIVATE /MANIFEST:NO)
endif()

add_custom_command(TARGET Searcher POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/dist"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:Searcher>"
        "${CMAKE_CURRENT_SOURCE_DIR}/dist/Searcher.exe"
    COMMENT "Copying Searcher.exe to dist/Searcher.exe"
    VERBATIM
)

# Unit tests
enable_testing()

set(SEARCHER_TEST_TARGETS
    test_json
    test_query_parser
    test_fuzzy_matcher
    test_file_index
    test_binary_cache
    test_settings
    test_alignment_guides
    test_security_and_updater
)

foreach(_test_name IN LISTS SEARCHER_TEST_TARGETS)
    add_executable(${_test_name} "tests/${_test_name}.cpp")
    target_include_directories(${_test_name} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${GENERATED_DIR}"
    )
    target_link_libraries(${_test_name} PRIVATE searcher_core)
    add_test(NAME ${_test_name} COMMAND ${_test_name})
endforeach()

add_custom_target(searcher_tests DEPENDS ${SEARCHER_TEST_TARGETS})

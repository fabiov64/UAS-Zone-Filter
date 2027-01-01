cmake_minimum_required(VERSION 3.21)
project(UASZoneFilter C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CORE_SRC core.c json.c gzip.c)

# ======================================================================
# Windows: Win32 + Microsoft Edge WebView2
# ======================================================================
if(WIN32)
    # ---- resolve the WebView2 SDK (NuGet package) -------------------
    # Override either value on the command line, e.g.
    #   cmake -DWEBVIEW2_SDK_DIR=C:/sdk/webview2 ...
    #   cmake -DWEBVIEW2_VERSION=1.0.2792.45 ...
    set(WEBVIEW2_VERSION "1.0.2792.45" CACHE STRING "Microsoft.Web.WebView2 NuGet version")
    set(WEBVIEW2_SDK_DIR "" CACHE PATH "Path to an already-extracted WebView2 NuGet package (optional)")

    if(NOT WEBVIEW2_SDK_DIR)
        set(_wv2_root "${CMAKE_BINARY_DIR}/_webview2")
        set(_wv2_nupkg "${_wv2_root}/webview2.zip")
        if(NOT EXISTS "${_wv2_root}/build/native/include/WebView2.h")
            message(STATUS "Downloading WebView2 SDK ${WEBVIEW2_VERSION} ...")
            file(MAKE_DIRECTORY "${_wv2_root}")
            file(DOWNLOAD
                "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/${WEBVIEW2_VERSION}"
                "${_wv2_nupkg}"
                SHOW_PROGRESS
                STATUS _dl_status)
            list(GET _dl_status 0 _dl_code)
            if(NOT _dl_code EQUAL 0)
                message(FATAL_ERROR
                    "Failed to download WebView2 SDK. Install it manually and pass "
                    "-DWEBVIEW2_SDK_DIR=<path to extracted nupkg>. Detail: ${_dl_status}")
            endif()
            file(ARCHIVE_EXTRACT INPUT "${_wv2_nupkg}" DESTINATION "${_wv2_root}")
        endif()
        set(WEBVIEW2_SDK_DIR "${_wv2_root}")
    endif()

    set(WEBVIEW2_INCLUDE "${WEBVIEW2_SDK_DIR}/build/native/include")
    if(NOT EXISTS "${WEBVIEW2_INCLUDE}/WebView2.h")
        message(FATAL_ERROR "WebView2.h not found under ${WEBVIEW2_INCLUDE}")
    endif()

    # ---- pick the loader lib for the target architecture ------------
    # Determine the real TARGET architecture.
    #  - Visual Studio generator  -> CMAKE_GENERATOR_PLATFORM (x64 / ARM64 / Win32)
    #  - Ninja / NMake with MSVC  -> CMAKE_C_COMPILER_ARCHITECTURE_ID reflects the
    #    toolchain chosen by the "x64/ARM64 Native Tools" prompt (x64 / ARM64 / X86).
    #    CMAKE_SYSTEM_PROCESSOR is the HOST, so it is wrong when cross-building
    #    (e.g. producing x64 on a Windows-on-ARM box) and is used only as last resort.
    if(CMAKE_GENERATOR_PLATFORM)
        set(_arch "${CMAKE_GENERATOR_PLATFORM}")
    elseif(CMAKE_C_COMPILER_ARCHITECTURE_ID)
        set(_arch "${CMAKE_C_COMPILER_ARCHITECTURE_ID}")
    elseif(CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
        set(_arch "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
    else()
        set(_arch "${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    string(TOLOWER "${_arch}" _arch_lc)
    if(_arch_lc MATCHES "arm64|aarch64")
        set(WEBVIEW2_LIBDIR "${WEBVIEW2_SDK_DIR}/build/native/arm64")
    elseif(_arch_lc MATCHES "x64|amd64|x86_64")
        set(WEBVIEW2_LIBDIR "${WEBVIEW2_SDK_DIR}/build/native/x64")
    else()
        set(WEBVIEW2_LIBDIR "${WEBVIEW2_SDK_DIR}/build/native/win32")
    endif()
    message(STATUS "Target arch: ${_arch}  ->  WebView2 loader: ${WEBVIEW2_LIBDIR}")

    add_executable(UASZoneFilter WIN32
        main_win.cpp
        ${CORE_SRC}
        app.manifest)

    target_include_directories(UASZoneFilter PRIVATE "${WEBVIEW2_INCLUDE}")

    # Static loader => no WebView2Loader.dll to ship. The WebView2 Runtime
    # (Evergreen) is still required on the target machine; it ships with Win11.
    target_link_libraries(UASZoneFilter PRIVATE
        "${WEBVIEW2_LIBDIR}/WebView2LoaderStatic.lib"
        ole32 oleaut32 user32 gdi32 shell32 comdlg32 version advapi32)

    target_compile_definitions(UASZoneFilter PRIVATE
        UNICODE _UNICODE
        _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)

    if(MSVC)
        target_compile_options(UASZoneFilter PRIVATE /W3)
    endif()

# ======================================================================
# macOS: Cocoa + WebKit (mirrors the Makefile)
# ======================================================================
elseif(APPLE)
    enable_language(OBJC)
    add_executable(UASZoneFilter MACOSX_BUNDLE
        main.m
        ${CORE_SRC})
    set_source_files_properties(main.m PROPERTIES COMPILE_FLAGS "-fobjc-arc")
    target_link_libraries(UASZoneFilter PRIVATE "-framework Cocoa" "-framework WebKit")
    set_target_properties(UASZoneFilter PROPERTIES
        OUTPUT_NAME "UAS Zone Filter"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/Info.plist")
    if(EXISTS "${CMAKE_SOURCE_DIR}/AppIcon.icns")
        set_source_files_properties(AppIcon.icns PROPERTIES
            MACOSX_PACKAGE_LOCATION Resources)
        target_sources(UASZoneFilter PRIVATE AppIcon.icns)
    endif()

else()
    message(FATAL_ERROR "Unsupported platform: this project targets Windows and macOS.")
endif()

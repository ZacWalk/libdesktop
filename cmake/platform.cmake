# libdesktop-platform: OS services and application-facing platform facilities.

set(libdesktop_platform_headers
    include/libdesktop/platform.h
    include/libdesktop/platform/accessibility.h
    include/libdesktop/platform/resources.h
    include/libdesktop/platform/app.h
    include/libdesktop/platform/environment.h
    include/libdesktop/platform/file.h
    include/libdesktop/platform/input.h
    include/libdesktop/platform/window.h
    include/libdesktop/platform/media.h
    include/libdesktop/platform/messages.h
    include/libdesktop/platform/system.h
    include/libdesktop/platform/locale.h
    include/libdesktop/platform/threads.h
    include/libdesktop/platform/settings.h
    include/libdesktop/platform/drives.h
    include/libdesktop/platform/clipboard.h
    include/libdesktop/platform/storage.h
    include/libdesktop/platform/crash.h
    include/libdesktop/platform/crash_send.h
    include/libdesktop/platform/tasks.h
    include/libdesktop/platform/process.h
    include/libdesktop/platform/image.h
    include/libdesktop/platform/web.h
    include/libdesktop/platform/text.h
    include/libdesktop/platform/shell.h
    include/libdesktop/platform/dialogs.h
    include/libdesktop/platform/test_support.h
)

add_library(libdesktop-platform STATIC
    ${libdesktop_platform_headers}
    src/platform/agent.h
    src/platform/agent.cpp
    src/platform/child_process.cpp
    src/platform/crash_internal.h
    src/platform/crash_reports.cpp
    src/platform/crash_send.cpp
    src/platform/dispatch.cpp
    src/platform/fetch.cpp
    src/platform/files.cpp
    src/platform/files_internal.h
    src/platform/platform_common.cpp
    src/platform/process_internal.h
    src/platform/keys.cpp
    src/platform/resources.cpp
    src/platform/crash_guards.cpp
    src/platform/settings.cpp
    src/platform/settings_internal.h
    src/platform/tasks.cpp
    src/platform/tasks_internal.h
    src/platform/terminal.cpp
    src/platform/threads_internal.h
    src/platform/workers.cpp
    src/platform/text.cpp
    src/platform/text_internal.h
    src/platform/audio_mixer.cpp)
add_library(libdesktop::platform ALIAS libdesktop-platform)

target_compile_features(libdesktop-platform PUBLIC cxx_std_23)
target_link_libraries(libdesktop-platform PUBLIC libdesktop::core)
target_include_directories(libdesktop-platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_precompile_headers(libdesktop-platform PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/platform.h")

if(MSVC)
    target_compile_options(libdesktop-platform PUBLIC /utf-8 PRIVATE /bigobj /W4 /sdl)
    libdesktop_enable_msvc_exceptions(libdesktop-platform)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(libdesktop-platform PRIVATE -Wall -Wno-unknown-pragmas -Wno-multichar)
endif()

if(LIBDESKTOP_BACKEND STREQUAL "win")
    target_sources(libdesktop-platform PRIVATE
        include/libdesktop/platform/win32.h
        src/platform/win/os.h
        src/platform/win/os_text.h
        src/platform/win/platform.cpp
        src/platform/win/files.cpp
        src/platform/win/crash.cpp
        src/platform/win/process.cpp
        src/platform/win/settings.cpp
        src/platform/win/share.cpp
        src/platform/win/web.cpp
        src/platform/win/os.cpp
        src/platform/win/os_audio.cpp
        src/platform/win/sound.cpp
        src/platform/win/movie_writer.cpp
        src/platform/win/window.cpp
        src/platform/win/app.cpp
        src/platform/win/child_process.cpp
        src/platform/win/image.cpp
        src/platform/win/compound_preview.cpp
        src/platform/win/async_web.cpp
        src/platform/win/text_encoding.cpp
        src/platform/win/shell.cpp
        src/platform/win/dialogs.cpp
        src/platform/win/system_prompts.cpp
        src/platform/win/file_io.cpp
        src/platform/win/uia_internal.h
        src/platform/win/uia.cpp
    )

    # Cursor files are application-independent platform assets. Convert them while configuring so
    # the platform archive owns their bytes rather than requiring every executable to include an RC.
    set(libdesktop_platform_cursor_cpp "${CMAKE_CURRENT_BINARY_DIR}/libdesktop_platform_cursors.cpp")
    set(libdesktop_platform_cursor_text "// Generated from src/platform/win/res by CMake. Do not edit.\n#include <cstddef>\n\n")
    foreach(pair IN ITEMS
            "color_select=color_select.cur"
            "hand=hand.cur"
            "hand_down=hand_down.cur"
            "hand_up=hand_up.cur"
            "move=move.cur"
            "select=select.cur"
            "zoom=zoom.cur")
        string(REPLACE "=" ";" pair "${pair}")
        list(GET pair 0 symbol)
        list(GET pair 1 file)
        set(path "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win/res/${file}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
        file(READ "${path}" hex HEX)
        string(REGEX REPLACE "([0-9A-Fa-f][0-9A-Fa-f])" "0x\\1," bytes "${hex}")
        string(LENGTH "${hex}" hex_length)
        math(EXPR length "${hex_length} / 2")
        string(APPEND libdesktop_platform_cursor_text
            "extern const unsigned char libdesktop_cursor_${symbol}[] = {${bytes}};\n"
            "extern const std::size_t libdesktop_cursor_${symbol}_size = ${length};\n")
    endforeach()
    file(WRITE "${libdesktop_platform_cursor_cpp}.in" "${libdesktop_platform_cursor_text}")
    configure_file("${libdesktop_platform_cursor_cpp}.in" "${libdesktop_platform_cursor_cpp}" COPYONLY)
    set_source_files_properties("${libdesktop_platform_cursor_cpp}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_sources(libdesktop-platform PRIVATE "${libdesktop_platform_cursor_cpp}")

    target_include_directories(libdesktop-platform PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core/win")
    target_compile_definitions(libdesktop-platform PRIVATE UNICODE _UNICODE)

    option(LIBDESKTOP_STORE_PACKAGE "Build libdesktop-platform for a Store package (defines WINSTORE)" OFF)
    if(LIBDESKTOP_STORE_PACKAGE)
        target_compile_definitions(libdesktop-platform PUBLIC WINSTORE)
    endif()

    target_link_libraries(libdesktop-platform PUBLIC
        user32 gdi32 shell32 comdlg32 ole32 oleaut32 wininet winhttp ws2_32 avrt
        mfplat mfreadwrite mfuuid winmm dwmapi imm32 uxtheme comctl32 wtsapi32 shlwapi shcore version)
elseif(LIBDESKTOP_SDL_POSIX)
    # What any SDL desktop shares: the event loop, windows and input, audio, the clipboard, message boxes and images.
    set(libdesktop_platform_sdl_sources
        src/platform/sdl/app.cpp
        src/platform/sdl/audio.cpp
        src/platform/sdl/audio_internal.h
        src/platform/sdl/clipboard.cpp
        src/platform/sdl/clipboard_internal.h
        src/platform/sdl/desktop.cpp
        src/platform/sdl/image.cpp
        src/platform/sdl/message_boxes.cpp
        src/platform/sdl/window.cpp
        src/platform/sdl/window_internal.h
    )
    # What any POSIX system shares: files and settings, processes, instances, launching, the web and crash reports, and
    # the seams through which these and the SDL backend ask the system for what each Unix does its own way.
    set(libdesktop_platform_posix_sources
        src/platform/posix/async_web.cpp
        src/platform/posix/child_process.cpp
        src/platform/posix/crash.cpp
        src/platform/posix/curl_internal.h
        src/platform/posix/desktop.cpp
        src/platform/posix/desktop_internal.h
        src/platform/posix/file_pickers.cpp
        src/platform/posix/files.cpp
        src/platform/posix/instance.cpp
        src/platform/posix/launch.cpp
        src/platform/posix/move_internal.h
        src/platform/posix/platform.cpp
        src/platform/posix/services.cpp
        src/platform/posix/settings.cpp
        src/platform/posix/shell.cpp
        src/platform/posix/system.h
        src/platform/posix/web.cpp
        src/platform/posix/web_internal.h
    )
    target_sources(libdesktop-platform PRIVATE include/libdesktop/platform/posix.h
        ${libdesktop_platform_sdl_sources} ${libdesktop_platform_posix_sources})
    if(LIBDESKTOP_BACKEND STREQUAL "linux")
        # What Linux alone has - the mount table and drives, the Trash, the X11 session, Linux desktop stand-ins -
        # and its answers to the seams.
        set(libdesktop_platform_linux_sources
            src/platform/linux/clipboard_formats.cpp
            src/platform/linux/clipboard_formats.h
            src/platform/linux/crash.cpp
            src/platform/linux/desktop_services.cpp
            src/platform/linux/folder_watcher.cpp
            src/platform/linux/mount_table.cpp
            src/platform/linux/mount_table.h
            src/platform/linux/mounts.cpp
            src/platform/linux/session.cpp
            src/platform/linux/storage.cpp
            src/platform/linux/system.cpp
            src/platform/linux/trash.cpp
            src/platform/linux/trash.h
            src/platform/linux/x11_guard.cpp
        )
        target_sources(libdesktop-platform PRIVATE ${libdesktop_platform_linux_sources})
    elseif(LIBDESKTOP_BACKEND STREQUAL "macos")
        set(libdesktop_platform_macos_sources
            src/platform/macos/crash.cpp
            src/platform/macos/desktop_services.mm
            src/platform/macos/folder_watcher.cpp
            src/platform/macos/image.mm
            src/platform/macos/mounts.cpp
            src/platform/macos/session.mm
            src/platform/macos/storage.cpp
            src/platform/macos/system.cpp
        )
        set_source_files_properties(
            src/platform/macos/desktop_services.mm
            src/platform/macos/image.mm
            src/platform/macos/session.mm
            PROPERTIES
                COMPILE_OPTIONS "-fobjc-arc"
                SKIP_PRECOMPILE_HEADERS ON
        )
        find_package(Iconv REQUIRED)
        target_sources(libdesktop-platform PRIVATE ${libdesktop_platform_macos_sources})
        target_link_libraries(libdesktop-platform PRIVATE
            Iconv::Iconv
            "-framework AppKit"
            "-framework CoreFoundation"
            "-framework CoreGraphics"
            "-framework CoreServices"
            "-framework Foundation"
            "-framework ImageIO"
            "-framework IOKit"
            "-framework UniformTypeIdentifiers"
        )
    endif()
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sdl3.cmake")
    target_link_libraries(libdesktop-platform PRIVATE SDL3::SDL3-static ${CMAKE_DL_LIBS})
    # The web client is the system's libcurl: TLS trusts what the system trusts, and the Flatpak runtime ships it.
    # 7.85 is where the protocol options take names.
    find_package(CURL 7.85 REQUIRED)
    target_link_libraries(libdesktop-platform PRIVATE CURL::libcurl)
    # JPEG decoding uses a caller-provided static JPEG target when LIBDESKTOP_JPEG_TARGET is set (such as
    # libfiles::jpeg), Apple ImageIO on macOS, or else the system's libjpeg-turbo loaded at run time (sdl/image.cpp).
    # PNG and BMP are decoded by SDL.
    set(LIBDESKTOP_JPEG_TARGET "" CACHE STRING
        "Optional CMake target providing static libjpeg headers and archive on Unix instead of system libjpeg")
    if(LIBDESKTOP_JPEG_TARGET)
        if(NOT TARGET "${LIBDESKTOP_JPEG_TARGET}")
            message(FATAL_ERROR "LIBDESKTOP_JPEG_TARGET '${LIBDESKTOP_JPEG_TARGET}' does not exist")
        endif()
        target_link_libraries(libdesktop-platform PRIVATE "${LIBDESKTOP_JPEG_TARGET}")
        target_compile_definitions(libdesktop-platform PRIVATE LIBDESKTOP_STATIC_JPEG=1)
    elseif(NOT APPLE)
        find_package(JPEG REQUIRED)
        target_include_directories(libdesktop-platform PRIVATE ${JPEG_INCLUDE_DIRS})
    endif()
    find_package(Threads REQUIRED)
    target_link_libraries(libdesktop-platform PUBLIC Threads::Threads)
endif()

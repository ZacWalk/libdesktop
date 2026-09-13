cmake_minimum_required(VERSION 3.21)

project(libdesktop LANGUAGES CXX VERSION 0.1.0)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Release builds are compiled for speed. A release preset that builds RelWithDebInfo for its PDBs would otherwise have
# CMake downgrade /O2's implied /Ob2 to /Ob1, limiting inlining to functions marked inline. Replaced rather than
# appended, since appending /Ob2 leaves both on the command line and makes every compile report D9025.
if(MSVC)
    foreach(lang C CXX)
        string(REPLACE "/Ob1" "/Ob2" CMAKE_${lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${lang}_FLAGS_RELWITHDEBINFO}")
    endforeach()
endif()

# The backends each system builds: Windows its own (src/<library>/win); Unix desktops share SDL + POSIX
# (LIBDESKTOP_SDL_POSIX) over a per-OS folder (src/<library>/linux on Linux, src/<library>/macos on macOS).
if(WIN32)
    set(LIBDESKTOP_BACKEND win)
    set(LIBDESKTOP_SDL_POSIX FALSE)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(LIBDESKTOP_BACKEND linux)
    set(LIBDESKTOP_SDL_POSIX TRUE)
elseif(APPLE)
    set(LIBDESKTOP_BACKEND macos)
    set(LIBDESKTOP_SDL_POSIX TRUE)
    enable_language(OBJCXX)
else()
    message(FATAL_ERROR "There is no libdesktop backend for ${CMAKE_SYSTEM_NAME}: libdesktop builds on Windows, "
                        "Linux, and macOS.")
endif()

# Built on its own, a Debug build checks what MSVC's Debug library checks - an index past the end, a clamp whose bounds
# have crossed - with libstdc++'s assertions. An application built with libdesktop decides that for its own build.
if(PROJECT_IS_TOP_LEVEL AND NOT MSVC)
    add_compile_definitions($<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

function(libdesktop_enable_msvc_exceptions target)
    if(MSVC)
        string(FIND "${CMAKE_CXX_FLAGS}" "/EHsc" libdesktop_ehsc_pos)
        if(libdesktop_ehsc_pos EQUAL -1)
            target_compile_options(${target} PRIVATE /EHsc)
        endif()
    endif()
endfunction()

# libdesktop's own targets build without warnings at /W4.
function(libdesktop_enable_msvc_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    endif()
endfunction()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/core.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/platform.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/render.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ui.cmake")

if(NOT PROJECT_IS_TOP_LEVEL)
    set(libdesktop_targets libdesktop-core libdesktop-platform libdesktop-render libdesktop-ui)
    foreach(target IN LISTS libdesktop_targets)
        set_target_properties(${target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endforeach()
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/libdesktop_add_app.cmake")

if(PROJECT_IS_TOP_LEVEL)
    enable_testing()

    add_executable(libdesktop_core_tests
        tests/core/system_tests.cpp tests/core/render_surface_tests.cpp tests/core/mcp_tests.cpp
        tests/core/fuzzy_tests.cpp tests/test.h)
    target_link_libraries(libdesktop_core_tests PRIVATE libdesktop::core)
    target_include_directories(libdesktop_core_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_precompile_headers(libdesktop_core_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/core.h")
    if(MSVC)
        target_compile_options(libdesktop_core_tests PRIVATE /bigobj /W4)
    else()
        target_compile_options(libdesktop_core_tests PRIVATE -Wall -Wno-unknown-pragmas)
    endif()
    libdesktop_enable_msvc_exceptions(libdesktop_core_tests)
    # What version.h is checked against.
    target_compile_definitions(libdesktop_core_tests PRIVATE LIBDESKTOP_TESTS_PROJECT_VERSION="${libdesktop_VERSION}")

    add_test(NAME libdesktop-core COMMAND libdesktop_core_tests)
    set_tests_properties(libdesktop-core PROPERTIES LABELS "libdesktop-core;headless" TIMEOUT 120)

    add_executable(libdesktop_platform_tests
        tests/platform/platform_machine_tests.cpp
        tests/platform/platform_tests.cpp tests/platform/system_tests.cpp
        tests/platform/platform_tasks_tests.cpp tests/platform/platform_media_tests.cpp
        tests/platform/platform_services_tests.cpp tests/platform/platform_shell_tests.cpp
        tests/platform/platform_web_tests.cpp tests/platform/loopback_http.cpp tests/platform/loopback_http.h
        tests/platform/platform_picker_tests.cpp tests/platform/crash_send_tests.cpp
        tests/platform/test_support.h tests/test.h)
    target_link_libraries(libdesktop_platform_tests PRIVATE libdesktop::platform)
    target_include_directories(libdesktop_platform_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_precompile_headers(libdesktop_platform_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/platform.h")
    if(LIBDESKTOP_BACKEND STREQUAL "win")
        target_sources(libdesktop_platform_tests PRIVATE
            tests/platform/win/system_tests.cpp tests/platform/win/render_tests.cpp
            tests/platform/win/os_tests.cpp tests/platform/win/media_tests.cpp
            tests/platform/win/instance_tests.cpp tests/platform/win/prompt_tests.cpp
            tests/platform/win/crash_tests.cpp
            tests/tests.manifest)
        target_include_directories(libdesktop_platform_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win")
        target_compile_definitions(libdesktop_platform_tests PRIVATE UNICODE _UNICODE)
    else()
        # What the SDL and POSIX backends do wherever they are built.
        target_sources(libdesktop_platform_tests PRIVATE
            tests/platform/sdl/window_icon_tests.cpp tests/platform/sdl/audio_tests.cpp
            tests/platform/sdl/image_tests.cpp tests/platform/sdl/clipboard_tests.cpp
            tests/platform/sdl/clipboard_support.h tests/platform/sdl/drop_tests.cpp
            tests/platform/sdl/offscreen_window_tests.cpp tests/platform/sdl/video_session.h
            tests/platform/posix/web_tests.cpp tests/platform/posix/async_web_tests.cpp
            tests/platform/posix/files_tests.cpp tests/platform/posix/instance_tests.cpp
            tests/platform/posix/instance_support.h tests/platform/posix/launch_tests.cpp
            tests/platform/posix/launch_support.h tests/platform/posix/crash_guard_tests.cpp
            tests/platform/posix/environment_override.h)
        target_include_directories(libdesktop_platform_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/sdl" "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/posix")
        target_link_libraries(libdesktop_platform_tests PRIVATE SDL3::SDL3-static)
    endif()
    if(LIBDESKTOP_BACKEND STREQUAL "linux")
        # What Linux alone has beneath them.
        target_sources(libdesktop_platform_tests PRIVATE
            tests/platform/linux/trash_tests.cpp tests/platform/linux/mount_table_tests.cpp
            tests/platform/linux/mounts_tests.cpp
            tests/platform/linux/crash_tests.cpp tests/platform/linux/clipboard_format_tests.cpp
            tests/platform/linux/runtime_folder_tests.cpp tests/platform/linux/launch_tests.cpp
            tests/platform/linux/web_tests.cpp)
        target_include_directories(libdesktop_platform_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linux")
        # A crash report names the program's build, which the tests look for in the file the linker wrote.
        target_link_options(libdesktop_platform_tests PRIVATE -Wl,--build-id)
    endif()
    if(MSVC)
        target_compile_options(libdesktop_platform_tests PRIVATE /bigobj /W4)
    else()
        target_compile_options(libdesktop_platform_tests PRIVATE -Wall -Wno-unknown-pragmas)
    endif()
    libdesktop_enable_msvc_exceptions(libdesktop_platform_tests)

    add_test(NAME libdesktop-platform COMMAND libdesktop_platform_tests)
    set_tests_properties(libdesktop-platform PROPERTIES
        LABELS "libdesktop-platform;headless" RESOURCE_LOCK libdesktop-clipboard TIMEOUT 120)

    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME libdesktop-icon-tools COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_iconlib.py")
        set_tests_properties(libdesktop-icon-tools PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 30)
    endif()

    add_executable(libdesktop_render_tests
        tests/render/render_tests.cpp tests/render/render_primitives_tests.cpp tests/render/render_polygon_tests.cpp
        tests/render/render_raster_tests.cpp tests/test.h)
    target_link_libraries(libdesktop_render_tests PRIVATE libdesktop::render)
    # The pixel kernels are internal to render, which its tests hold to plain C++.
    target_include_directories(libdesktop_render_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/render")
    target_precompile_headers(libdesktop_render_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/render.h")
    if(WIN32)
        target_compile_definitions(libdesktop_render_tests PRIVATE UNICODE _UNICODE)
        target_sources(libdesktop_render_tests PRIVATE tests/render/win/render_win_tests.cpp)
    endif()
    if(MSVC)
        target_compile_options(libdesktop_render_tests PRIVATE /bigobj /W4)
    else()
        target_compile_options(libdesktop_render_tests PRIVATE -Wall -Wno-unknown-pragmas)
    endif()
    libdesktop_enable_msvc_exceptions(libdesktop_render_tests)

    add_test(NAME libdesktop-render COMMAND libdesktop_render_tests)
    set_tests_properties(libdesktop-render PROPERTIES LABELS "libdesktop-render;headless" TIMEOUT 120)

    # What the software renderer costs a frame, with no window. The whole run takes minutes, so CTest runs it only
    # when asked for its configuration (ctest -C bench -L libdesktop-render-bench); headless draws each scene once.
    add_executable(libdesktop_render_bench tests/render/render_bench.cpp)
    target_link_libraries(libdesktop_render_bench PRIVATE libdesktop::render)
    if(MSVC)
        target_compile_options(libdesktop_render_bench PRIVATE /W4)
    else()
        target_compile_options(libdesktop_render_bench PRIVATE -Wall -Wno-unknown-pragmas)
    endif()
    libdesktop_enable_msvc_exceptions(libdesktop_render_bench)
    add_test(NAME libdesktop-render-bench CONFIGURATIONS bench COMMAND libdesktop_render_bench)
    set_tests_properties(libdesktop-render-bench PROPERTIES LABELS "libdesktop-render-bench" TIMEOUT 3600)
    add_test(NAME libdesktop-render-bench-smoke COMMAND libdesktop_render_bench --smoke)
    set_tests_properties(libdesktop-render-bench-smoke PROPERTIES LABELS "libdesktop-render;headless" TIMEOUT 120)

    add_executable(libdesktop_ui_tests
        tests/ui/ui_tests.cpp tests/ui/render_tests.cpp tests/ui/render_primitives_tests.cpp
        tests/ui/render_controls_tests.cpp tests/ui/render_elements_tests.cpp
        tests/ui/ui_menu_bar_tests.cpp tests/ui/ui_app_bars_tests.cpp tests/ui/ui_media_controls_tests.cpp
        tests/ui/ui_widgets_tests.cpp
        tests/ui/ui_text_tests.cpp tests/ui/ui_view_tests.cpp
        tests/ui/ui_list_view_tests.cpp tests/ui/ui_doc_view_tests.cpp tests/ui/ui_markdown_view_tests.cpp
        tests/ui/text_tests.cpp tests/ui/ui_shell_tests.cpp tests/ui/ui_file_picker_tests.cpp
        tests/ui/ui_modal_dialog_tests.cpp tests/ui/ui_question_tests.cpp tests/ui/ui_compose_tests.cpp
        tests/ui/ui_pane_tests.cpp tests/ui/ui_accessibility_tests.cpp
        tests/ui/ui_completion_tests.cpp tests/ui/ui_agent_tests.cpp tests/ui/dialog_frame.h tests/test.h)
    target_link_libraries(libdesktop_ui_tests PRIVATE libdesktop::ui)
    # The drawn dialogs - the picker's model and dialog, the form dialog, the question - are internal to ui, which its
    # tests work.
    target_include_directories(libdesktop_ui_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ui")
    target_precompile_headers(libdesktop_ui_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/ui.h")
    if(WIN32)
        target_compile_definitions(libdesktop_ui_tests PRIVATE UNICODE _UNICODE)
        target_include_directories(libdesktop_ui_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/render")
        target_sources(libdesktop_ui_tests PRIVATE tests/ui/win/render_tests.cpp tests/tests.manifest)
    endif()
    if(MSVC)
        target_compile_options(libdesktop_ui_tests PRIVATE /bigobj /W4)
    else()
        target_compile_options(libdesktop_ui_tests PRIVATE -Wall -Wno-unknown-pragmas)
    endif()
    libdesktop_enable_msvc_exceptions(libdesktop_ui_tests)

    add_test(NAME libdesktop-ui COMMAND libdesktop_ui_tests)
    set_tests_properties(libdesktop-ui PROPERTIES
        LABELS "libdesktop-ui;headless" RESOURCE_LOCK libdesktop-clipboard TIMEOUT 120)

    # Each public header compiled alone, in a translation unit of its own, so that none leans on what another included
    # before it. The Windows headers are for Windows' own code; version.h is the one the build writes.
    file(GLOB_RECURSE libdesktop_public_headers RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/include" CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/*.h")
    if(NOT LIBDESKTOP_BACKEND STREQUAL "win")
        list(FILTER libdesktop_public_headers EXCLUDE REGEX "/win32\\.h$")
    endif()
    list(APPEND libdesktop_public_headers libdesktop/version.h)
    set(libdesktop_header_checks)
    foreach(header IN LISTS libdesktop_public_headers)
        string(MAKE_C_IDENTIFIER "${header}" header_check)
        set(header_check "${CMAKE_CURRENT_BINARY_DIR}/header_checks/${header_check}.cpp")
        file(CONFIGURE OUTPUT "${header_check}" CONTENT "#include \"${header}\"\n")
        list(APPEND libdesktop_header_checks "${header_check}")
    endforeach()
    add_library(libdesktop_header_checks OBJECT ${libdesktop_header_checks})
    target_link_libraries(libdesktop_header_checks PRIVATE libdesktop::ui)
    # At the warning level an application compiles them at, since what they hold inline is compiled into it.
    if(MSVC)
        target_compile_options(libdesktop_header_checks PRIVATE /W4)
        target_compile_definitions(libdesktop_header_checks PRIVATE UNICODE _UNICODE)
    else()
        target_compile_options(libdesktop_header_checks PRIVATE -Wall -Wextra -Wno-unknown-pragmas -Wno-multichar)
    endif()
    libdesktop_enable_msvc_exceptions(libdesktop_header_checks)
    # The build compiles them; the test compiles any that changed since.
    add_test(NAME libdesktop-headers COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --config $<CONFIG>
        --target libdesktop_header_checks)
    set_tests_properties(libdesktop-headers PROPERTIES LABELS "libdesktop-headers;headless" TIMEOUT 600)

    # Exercise the public libdesktop_add_app() helper, the platform resource registry and the event loop.
    libdesktop_add_app(libdesktop_platform_smoke
        SOURCES tests/platform_registry_smoke.cpp
        DESCRIPTION "libdesktop platform registry smoke"
        EMBED tests/data/sample.css
    )
    libdesktop_enable_msvc_exceptions(libdesktop_platform_smoke)
    libdesktop_enable_msvc_warnings(libdesktop_platform_smoke)
    add_test(NAME libdesktop-platform-folder-watch COMMAND libdesktop_platform_smoke --check-folder-watch)
    set_tests_properties(libdesktop-platform-folder-watch PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 30)

    # The UI thread's wait on an event handles the tasks and idle work queued for the thread.
    add_test(NAME libdesktop-platform-ui-wait COMMAND libdesktop_platform_smoke --check-ui-wait)
    set_tests_properties(libdesktop-platform-ui-wait PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 30)
    # Frames asked for come at the display's refresh, beside the application's slower ticks.
    add_test(NAME libdesktop-platform-frames COMMAND libdesktop_platform_smoke --check-frames)
    set_tests_properties(libdesktop-platform-frames PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 30)
    if(APPLE)
        set(libdesktop_headless_video_driver "dummy")
    else()
        set(libdesktop_headless_video_driver "offscreen")
    endif()
    if(NOT WIN32)
        # The event loop opens a display; SDL's offscreen (Linux) / dummy (macOS) driver needs no screen.
        set_tests_properties(libdesktop-platform-folder-watch libdesktop-platform-ui-wait libdesktop-platform-frames
            PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=${libdesktop_headless_video_driver}")

        # An output still held when the event loop ends is closed before SDL quits; SDL's dummy driver is an
        # audio device with no sound card behind it.
        add_test(NAME libdesktop-platform-audio COMMAND libdesktop_platform_smoke --check-audio)
        set_tests_properties(libdesktop-platform-audio PROPERTIES
            LABELS "libdesktop-platform;headless" TIMEOUT 30
            ENVIRONMENT "SDL_VIDEODRIVER=${libdesktop_headless_video_driver};SDL_AUDIO_DRIVER=dummy")

        # An application that crashes inside the event loop's first call leaves a report, and still ends with its signal.
        add_test(NAME libdesktop-platform-crash COMMAND libdesktop_platform_smoke --check-crash)
        set_tests_properties(libdesktop-platform-crash PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 60)

    endif()
    if(LIBDESKTOP_BACKEND STREQUAL "linux")
        # The X11 driver's wake-up message to a window that has gone: the check needs an X server, and is skipped (by
        # the code the smoke exits with) where none answers.
        target_sources(libdesktop_platform_smoke PRIVATE
            tests/platform/linux/x11_guard_check.cpp tests/platform/linux/x11_guard_check.h)
        add_test(NAME libdesktop-platform-x11-guard COMMAND libdesktop_platform_smoke --check-x11-guard)
        set_tests_properties(libdesktop-platform-x11-guard PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 30
            ENVIRONMENT "SDL_VIDEODRIVER=x11" SKIP_RETURN_CODE 77)
    endif()

    # A copy of the smoke serves an agent session over real pipes, with no window and, on Linux, no display needed.
    add_test(NAME libdesktop-platform-agent COMMAND libdesktop_platform_smoke --check-agent)
    set_tests_properties(libdesktop-platform-agent PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 60)

    if(WIN32)
        add_test(NAME libdesktop-platform-smoke COMMAND libdesktop_platform_smoke --check-embedded)
        set_tests_properties(libdesktop-platform-smoke PROPERTIES LABELS "libdesktop-platform;headless")
        add_test(NAME libdesktop-platform-ui-pump COMMAND libdesktop_platform_smoke --check-ui-pump)
        set_tests_properties(libdesktop-platform-ui-pump PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 30)
        add_test(NAME libdesktop-platform-busy-input COMMAND libdesktop_platform_smoke --check-busy-input)
        set_tests_properties(libdesktop-platform-busy-input PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 30)

        # Makes real frames over an offscreen application window, none of them shown.
        libdesktop_add_app(libdesktop_ui_smoke
            SOURCES tests/ui/win/frame_creation_smoke.cpp
            DESCRIPTION "libdesktop frame creation smoke"
        )
        target_link_libraries(libdesktop_ui_smoke PRIVATE libdesktop::ui)
        libdesktop_enable_msvc_exceptions(libdesktop_ui_smoke)
        libdesktop_enable_msvc_warnings(libdesktop_ui_smoke)
        add_test(NAME libdesktop-ui-frame-creation COMMAND libdesktop_ui_smoke --check-frame-creation)
        set_tests_properties(libdesktop-ui-frame-creation PROPERTIES LABELS "libdesktop-ui;headless" TIMEOUT 30)
    endif()

    # Runs a shell application - its menu bar, fixed-step loop, keys and accelerators - over an offscreen window,
    # the keys queued on it as the system queues a person's.
    libdesktop_add_app(libdesktop_ui_shell_smoke
        SOURCES tests/ui/shell_smoke.cpp
        DESCRIPTION "libdesktop shell smoke"
    )
    target_link_libraries(libdesktop_ui_shell_smoke PRIVATE libdesktop::ui)
    libdesktop_enable_msvc_exceptions(libdesktop_ui_shell_smoke)
    libdesktop_enable_msvc_warnings(libdesktop_ui_shell_smoke)
    add_test(NAME libdesktop-ui-shell COMMAND libdesktop_ui_shell_smoke)
    set_tests_properties(libdesktop-ui-shell PROPERTIES LABELS "libdesktop-ui;headless" TIMEOUT 30)
    if(NOT WIN32)
        set_tests_properties(libdesktop-ui-shell PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=${libdesktop_headless_video_driver};SDL_AUDIO_DRIVER=dummy")
    endif()

    # The README's example: an application composed with compose.h and no drawing code of its own, run offscreen to
    # see that it starts and ends.
    libdesktop_add_app(libdesktop_hello
        SOURCES examples/hello/main.cpp
        DESCRIPTION "libdesktop hello example"
    )
    target_link_libraries(libdesktop_hello PRIVATE libdesktop::ui)
    libdesktop_enable_msvc_exceptions(libdesktop_hello)
    libdesktop_enable_msvc_warnings(libdesktop_hello)
    add_test(NAME libdesktop-hello COMMAND libdesktop_hello --offscreen)
    set_tests_properties(libdesktop-hello PROPERTIES LABELS "libdesktop-ui;headless" TIMEOUT 30)
    if(NOT WIN32)
        set_tests_properties(libdesktop-hello PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=${libdesktop_headless_video_driver};SDL_AUDIO_DRIVER=dummy")
    endif()
    # The one line every application's agent session is tested with.
    libdesktop_add_agent_test(libdesktop_hello NAME libdesktop-hello-agent-smoke LABELS "libdesktop-ui;headless")

    # The example served to an agent over MCP, its window out of sight, through the client any application's is; and a
    # shell that owns its loop, as a game does, whose session is answered from its pump_events while it steps.
    libdesktop_add_app(libdesktop_ui_agent_loop
        SOURCES tests/ui/agent_loop_app.cpp
        DESCRIPTION "libdesktop agent loop test"
    )
    target_link_libraries(libdesktop_ui_agent_loop PRIVATE libdesktop::ui)
    libdesktop_enable_msvc_exceptions(libdesktop_ui_agent_loop)
    libdesktop_enable_msvc_warnings(libdesktop_ui_agent_loop)
    if(Python3_Interpreter_FOUND)
        add_test(NAME libdesktop-hello-agent COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_agent_session.py" $<TARGET_FILE:libdesktop_hello>)
        add_test(NAME libdesktop-ui-agent-loop COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_agent_session.py" --realtime
            $<TARGET_FILE:libdesktop_ui_agent_loop>)
        set_tests_properties(libdesktop-hello-agent libdesktop-ui-agent-loop PROPERTIES
            LABELS "libdesktop-ui;headless" TIMEOUT 180)
        if(NOT WIN32)
            set_tests_properties(libdesktop-hello-agent libdesktop-ui-agent-loop PROPERTIES
                ENVIRONMENT "SDL_VIDEODRIVER=${libdesktop_headless_video_driver};SDL_AUDIO_DRIVER=dummy")
        endif()
        # The client's own work: a PNG compressed again keeps its pixels, and arguments are typed by their schema.
        add_test(NAME libdesktop-mcp-client COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_mcp_client.py")
        set_tests_properties(libdesktop-mcp-client PROPERTIES LABELS "libdesktop-ui;headless" TIMEOUT 120)
    endif()
endif()

# ui's tests, in C on tests/dd_test.h: one program of every tests/ui/**/*.c - the core's suites in tests/ui/core, each
# family's in tests/ui/controls, gathered by tests/ui/ui_tests_main.c - over the offscreen ui of
# tests/ui/ui_test_support.h: a fake host on draw's fixed text engine, a clipboard in memory, popups recorded, a clock
# the tests move, and frames drawn by the CPU rasteriser; and the hello example, the README's C program: a window of
# views over platform.

file(GLOB_RECURSE libdesktop_ui_test_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui/*.c")
add_executable(libdesktop_ui_tests ${libdesktop_ui_test_sources} tests/dd_test.h)
target_link_libraries(libdesktop_ui_tests PRIVATE libdesktop::ui)
# The tests reach the kind interface too, to walk every kind's table.
target_include_directories(libdesktop_ui_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui")
dd_c_target(libdesktop_ui_tests)
if(NOT MSVC)
    target_link_libraries(libdesktop_ui_tests PRIVATE m)
endif()
    # Where a golden that is missing or differs writes the picture it saw, to be looked at and kept.
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ui-test-output")
add_test(NAME libdesktop-ui COMMAND libdesktop_ui_tests --data "${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    --out "${CMAKE_CURRENT_BINARY_DIR}/ui-test-output")
set_tests_properties(libdesktop-ui PROPERTIES LABELS "libdesktop-ui;headless" TIMEOUT 600)
# No control keeps state in a reserved or padding byte of its state (cmake/ui-reserved.cmake).
add_test(NAME ui-reserved COMMAND "${CMAKE_COMMAND}" "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ui-reserved.cmake")
set_tests_properties(ui-reserved PROPERTIES LABELS "libdesktop-ui;headless" TIMEOUT 60)

# hello, in C over pf_run: one window of views. On Windows it carries the manifest an application on libdesktop does -
# per-monitor DPI, UTF-8 - and its entry is main, as a program of the GUI subsystem on libdesktop has it. Its test opens
# the window offscreen and ends once a frame has been presented.
if(LIBDESKTOP_BACKEND STREQUAL "win")
    set(libdesktop_hello_manifest "${CMAKE_CURRENT_BINARY_DIR}/generated/libdesktop_hello/libdesktop_hello.manifest")
    set(PLATFORM_APP_NAME "libdesktop_hello.exe")
    set(PLATFORM_APP_VERSION "1.0.0.0")
    set(PLATFORM_APP_DESCRIPTION "libdesktop hello, in C")
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/cmake/app.manifest.in" "${libdesktop_hello_manifest}" @ONLY)
    add_executable(libdesktop_hello WIN32 examples/hello/hello.c "${libdesktop_hello_manifest}")
    target_link_options(libdesktop_hello PRIVATE "/ENTRY:mainCRTStartup")
else()
    add_executable(libdesktop_hello examples/hello/hello.c)
endif()
target_link_libraries(libdesktop_hello PRIVATE libdesktop::platform libdesktop::ui)
dd_c_target(libdesktop_hello)
add_test(NAME libdesktop-hello COMMAND libdesktop_hello --offscreen)
set_tests_properties(libdesktop-hello PROPERTIES LABELS "libdesktop-ui;headless" TIMEOUT 30)
if(LIBDESKTOP_SDL_POSIX AND NOT DEFINED ENV{SDL_VIDEODRIVER})
    # The environment platform's suites run in (platform_tests.cmake): no screen, no sound, no session bus.
    if(APPLE)
        set_tests_properties(libdesktop-hello PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIO_DRIVER=dummy")
    else()
        set_tests_properties(libdesktop-hello PROPERTIES
            ENVIRONMENT "SDL_VIDEODRIVER=offscreen;SDL_AUDIO_DRIVER=dummy;DBUS_SESSION_BUS_ADDRESS=disabled:")
    endif()
endif()

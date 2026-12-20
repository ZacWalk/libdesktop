# platform's suites, in C on tests/dd_test.h: one program of every tests/platform/*.c - the loop, the mailbox, the
# packed kinds, the windows, the ui's wiring, the presenting, the services, the mixer, the image service, the agent's
# transport and the GPU's crash guard, over the fixture of tests/platform/platform_tests.h - and the backend's own
# suites, in tests/platform/win or tests/platform/sdl, which speak Windows' messages, Direct3D, WIC and UI Automation,
# or SDL's events and SDL_GPU. Every window is offscreen - cloaked on Windows, SDL's offscreen driver elsewhere, its
# dummy one on macOS - so the suites need no one at the keyboard, and the files they make are in a folder of the run's
# own (tests/sys/sys_test_temp.c), removed after. The agent and services suites start the program itself as their child,
# with a first argument naming it. Each suite is a test of its own, so that ctest runs them apart; those that borrow the
# clipboard share a lock with every suite that does. The hello example is ui's (ui_tests.cmake); its agent session,
# which the platform serves, is tested here.

if(LIBDESKTOP_BACKEND STREQUAL "win")
    set(libdesktop_platform_test_backend win)
else()
    set(libdesktop_platform_test_backend sdl)
endif()
file(GLOB libdesktop_platform_test_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/${libdesktop_platform_test_backend}/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/${libdesktop_platform_test_backend}/*.c")
add_executable(libdesktop_platform_tests
    ${libdesktop_platform_test_sources}
    tests/dd_test.h
    tests/sys/sys_test_temp.h
    tests/sys/sys_test_temp.c)
target_link_libraries(libdesktop_platform_tests PRIVATE libdesktop::platform)
# The suites reach the loop's records and the backend's seams too: what a window is to the loop, what a test drives.
target_include_directories(libdesktop_platform_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/${libdesktop_platform_test_backend}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/${libdesktop_platform_test_backend}")
dd_c_target(libdesktop_platform_tests)
if(LIBDESKTOP_BACKEND STREQUAL "win")
    target_compile_definitions(libdesktop_platform_tests PRIVATE UNICODE _UNICODE)
else()
    # The SDL suites hand the backend SDL's own events, and read SDL's state.
    target_link_libraries(libdesktop_platform_tests PRIVATE SDL3::SDL3-static m)
endif()

set(libdesktop_platform_suites loop post data window ui present services audio image agent guard)
if(LIBDESKTOP_BACKEND STREQUAL "win")
    list(APPEND libdesktop_platform_suites win win_gpu win_image win_uia)
else()
    list(APPEND libdesktop_platform_suites sdl sdl_gpu sdl_image sdl_access)
endif()

# Over SDL, the windows are SDL's offscreen driver's - a display with no screen, which keeps every window, its clipboard
# and its drops inside the process - unless the environment names a driver, as SDL_VIDEODRIVER=x11 does; on macOS it is
# SDL's dummy driver, the offscreen one being Linux's, built on EGL. On Linux the session bus is an address that opens
# nothing: SDL_Init would otherwise reach the desktop's, and where there is none - WSL - libdbus starts one on the X
# display that outlives the run. The audio is SDL's dummy device. A sanitizer build is told of fontconfig's process-wide
# state (tests/platform/sdl/lsan.supp).
set(libdesktop_platform_test_environment "")
if(LIBDESKTOP_SDL_POSIX)
    if(NOT DEFINED ENV{SDL_VIDEODRIVER})
        if(APPLE)
            list(APPEND libdesktop_platform_test_environment "SDL_VIDEODRIVER=dummy")
        else()
            list(APPEND libdesktop_platform_test_environment "SDL_VIDEODRIVER=offscreen"
                "DBUS_SESSION_BUS_ADDRESS=disabled:")
        endif()
    endif()
    list(APPEND libdesktop_platform_test_environment "SDL_AUDIO_DRIVER=dummy"
        "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/sdl/lsan.supp")
endif()

foreach(suite IN LISTS libdesktop_platform_suites)
    string(REPLACE "_" "-" test_name "libdesktop-platform-${suite}")
    add_test(NAME ${test_name} COMMAND libdesktop_platform_tests "platform_${suite}.*")
    set_tests_properties(${test_name} PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 300)
    if(libdesktop_platform_test_environment)
        set_tests_properties(${test_name} PROPERTIES ENVIRONMENT "${libdesktop_platform_test_environment}")
    endif()
endforeach()
# The clipboard is one resource of the desktop's: the suites that borrow it - opt-in on Windows,
# LD_TEST_CLIPBOARD_TAKEOVER - run alone with every other suite that does, ui's included.
set_tests_properties(libdesktop-platform-services PROPERTIES RESOURCE_LOCK libdesktop-clipboard)
if(LIBDESKTOP_BACKEND STREQUAL "win")
    set_tests_properties(libdesktop-platform-win PROPERTIES RESOURCE_LOCK libdesktop-clipboard)
endif()

# An application's EMBED files, built by libdesktop_add_app as any application's are and compiled under dd's warnings:
# registered with sys's resource registry before main runs, and read back by name as the files they came from.
libdesktop_add_app(libdesktop_platform_embed_tests CONSOLE
    SOURCES tests/platform/embed/embed_tests.c tests/dd_test.h
    DESCRIPTION "libdesktop's embedded files"
    EMBED tests/platform/embed/embedded.txt tests/platform/embed/embedded.bin)
target_include_directories(libdesktop_platform_embed_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
dd_c_target(libdesktop_platform_embed_tests)
add_test(NAME libdesktop-platform-embed COMMAND libdesktop_platform_embed_tests
    --data "${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/embed")
set_tests_properties(libdesktop-platform-embed PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 60)

# examples/hello served to an agent: the smoke test every application's session has (libdesktop_add_agent_test,
# tools/agent_smoke.py), and the session driven end to end through the MCP client (tools/test_agent_session.py) - its
# controls read from the snapshot, pressed, toggled and typed into, screenshots answered and saved, the window resized.
if(TARGET libdesktop_hello)
    libdesktop_add_agent_test(libdesktop_hello NAME libdesktop-hello-agent-smoke LABELS "libdesktop-platform;headless")
    if(TEST libdesktop-hello-agent-smoke AND LIBDESKTOP_SDL_POSIX)
        set_property(TEST libdesktop-hello-agent-smoke APPEND PROPERTY ENVIRONMENT
            "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tests/platform/sdl/lsan.supp")
    endif()
    if(Python3_Interpreter_FOUND)
        add_test(NAME libdesktop-hello-agent COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_agent_session.py" $<TARGET_FILE:libdesktop_hello>)
        set_tests_properties(libdesktop-hello-agent PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 180)
        if(libdesktop_platform_test_environment)
            set_tests_properties(libdesktop-hello-agent PROPERTIES
                ENVIRONMENT "${libdesktop_platform_test_environment}")
        endif()
    endif()
endif()
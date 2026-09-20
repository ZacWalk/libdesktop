# libdesktop-sys's window-less application services: their test program, in C on tests/dd_test.h, which needs no display
# and makes its files in the run's folder (sys_tests.cmake). sys_tests.cmake includes this; sys_app.cmake adds the sources
# the program tests. The crash suite includes crash_internal.h, which is internal to sys; the process and path suites
# start the program itself with one of its probe flags.

add_executable(libdesktop_sys_app_tests
    ${libdesktop_sys_test_support}
    tests/sys/app/app_tests.h
    tests/sys/app/app_tests_main.c
    tests/sys/app/app_console_tests.c
    tests/sys/app/app_crash_tests.c
    tests/sys/app/app_identity_tests.c
    tests/sys/app/app_info_tests.c
    tests/sys/app/app_instance_tests.c
    tests/sys/app/app_launch_tests.c
    tests/sys/app/app_log_tests.c
    tests/sys/app/app_path_tests.c
    tests/sys/app/app_process_tests.c
    tests/sys/app/app_settings_tests.c
    tests/sys/app/app_tasks_tests.c
    tests/sys/app/app_text_tests.c)
# The cases each system answers its own way - Windows' registry and profile stores among them - are fenced files.
if(LIBDESKTOP_BACKEND STREQUAL "win")
    target_sources(libdesktop_sys_app_tests PRIVATE tests/sys/app/app_platform_win_tests.c)
    target_link_libraries(libdesktop_sys_app_tests PRIVATE advapi32)
else()
    target_sources(libdesktop_sys_app_tests PRIVATE tests/sys/app/app_platform_posix_tests.c)
endif()
target_link_libraries(libdesktop_sys_app_tests PRIVATE libdesktop::sys)
target_include_directories(libdesktop_sys_app_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/sys/app")
dd_c_target(libdesktop_sys_app_tests)

add_test(NAME libdesktop-sys-app COMMAND libdesktop_sys_app_tests)
set_tests_properties(libdesktop-sys-app PROPERTIES LABELS "libdesktop-sys;headless" TIMEOUT 300)

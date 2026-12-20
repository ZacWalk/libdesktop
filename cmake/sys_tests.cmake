# sys's suites, in C on tests/dd_test.h: the sys program's own here, and the file services' and the application services'
# beside them (sys_files_tests.cmake, sys_app_tests.cmake). Each program links libdesktop::sys alone, which proves that
# sys stands on base and dd.h by itself as C17; needs no display; and makes its files in a folder of the run's own under
# the system's temporary folder (tests/sys/sys_test_temp.c, the helper every libdesktop C test uses for files), removed
# after the last test, as a later run removes one a killed run left. The process suites start the program itself as their
# child, with --sys-child.

# What every sys program shares: the run's folder, and the paths, files and modes the suites build on.
set(libdesktop_sys_test_support
    tests/dd_test.h
    tests/sys/sys_test_temp.h
    tests/sys/sys_test_temp.c
    tests/sys/sys_tests.h
    tests/sys/sys_tests_common.c)

add_executable(libdesktop_sys_tests
    ${libdesktop_sys_test_support}
    tests/sys/sys_tests_main.c
    tests/sys/sys_alone_tests.c
    tests/sys/sys_file_tests.c
    tests/sys/sys_memory_tests.c
    tests/sys/sys_thread_tests.c
    tests/sys/sys_process_tests.h
    tests/sys/sys_process_tests.c
    tests/sys/sys_system_tests.c
    tests/sys/sys_result_tests.c)
# The cases each system answers its own way are fenced files of their own.
if(LIBDESKTOP_BACKEND STREQUAL "win")
    target_sources(libdesktop_sys_tests PRIVATE tests/sys/sys_platform_win_tests.c)
else()
    target_sources(libdesktop_sys_tests PRIVATE tests/sys/sys_platform_posix_tests.c)
endif()
target_link_libraries(libdesktop_sys_tests PRIVATE libdesktop::sys)
target_include_directories(libdesktop_sys_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
dd_c_target(libdesktop_sys_tests)

add_test(NAME libdesktop-sys COMMAND libdesktop_sys_tests)
set_tests_properties(libdesktop-sys PROPERTIES LABELS "libdesktop-sys;headless" TIMEOUT 300)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sys_files_tests.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sys_app_tests.cmake")

# libdesktop-sys's window-less file services: their test program, in C on tests/dd_test.h, which needs no display and makes
# its files in the run's folder (sys_tests.cmake). sys_tests.cmake includes this; sys_files.cmake adds the sources the
# program tests. The transfers start the program itself as their child, with --files-child.

add_executable(libdesktop_sys_files_tests
    ${libdesktop_sys_test_support}
    tests/sys/files/files_tests.h
    tests/sys/files/files_tests_main.c
    tests/sys/files/files_listing_tests.c
    tests/sys/files/files_transfer_tests.c
    tests/sys/files/files_system_tests.c
    tests/sys/files/files_watch_trash_tests.c
    # Each system's Trash, and on Linux the mount table, are its own, so their cases are a fenced file of their own.
    tests/sys/files/files_platform_${LIBDESKTOP_BACKEND}_tests.c)
if(LIBDESKTOP_BACKEND STREQUAL "linux")
    # The mount table's golden cases and the Trash's helpers read their headers, which are internal to sys.
    target_include_directories(libdesktop_sys_files_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/sys/linux")
endif()
target_link_libraries(libdesktop_sys_files_tests PRIVATE libdesktop::sys)
target_include_directories(libdesktop_sys_files_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
dd_c_target(libdesktop_sys_files_tests)

add_test(NAME libdesktop-sys-files COMMAND libdesktop_sys_files_tests)
set_tests_properties(libdesktop-sys-files PROPERTIES LABELS "libdesktop-sys;headless" TIMEOUT 300)

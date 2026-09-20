# web's suites, in C on tests/dd_test.h: the synchronous client, the asynchronous session, crash sending and verified
# downloads, each run against a scripted HTTP server the program starts on 127.0.0.1, so that nothing leaves the
# machine. The program links libdesktop::web and libdesktop::sys alone, and makes its files in a folder of the run's own
# under the system's temporary folder (tests/sys/sys_test_temp.c), removed after the last test. The case that makes a
# folder in the user's own cache folder runs only when LD_TEST_USER_FOLDERS is set. CMakeLists.txt includes this with
# the other test programs; web.cmake adds the library itself.

add_executable(libdesktop_web_tests
    tests/dd_test.h
    tests/sys/sys_test_temp.h
    tests/sys/sys_test_temp.c
    tests/web/web_tests.h
    tests/web/web_tests_main.c
    tests/web/web_server.c
    tests/web/web_client_tests.c
    tests/web/web_async_tests.c
    tests/web/web_crash_tests.c
    tests/web/web_download_tests.c)
# The scripted server's sockets, what a download is held to, and the cases of one system alone are fenced files.
if(LIBDESKTOP_BACKEND STREQUAL "win")
    target_sources(libdesktop_web_tests PRIVATE tests/web/web_socket_win.c tests/web/web_platform_win.c)
    target_link_libraries(libdesktop_web_tests PRIVATE ws2_32)
else()
    target_sources(libdesktop_web_tests PRIVATE
        tests/web/web_socket_posix.c
        tests/web/web_platform_posix.c
        tests/web/web_cache_test_${LIBDESKTOP_BACKEND}.c)
endif()
target_link_libraries(libdesktop_web_tests PRIVATE libdesktop::web libdesktop::sys)
target_include_directories(libdesktop_web_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
# The download suite checks the library's SHA-256 through its internal header.
target_include_directories(libdesktop_web_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/web")
dd_c_target(libdesktop_web_tests)

add_test(NAME libdesktop-web COMMAND libdesktop_web_tests)
set_tests_properties(libdesktop-web PROPERTIES LABELS "libdesktop-web;headless" TIMEOUT 300)

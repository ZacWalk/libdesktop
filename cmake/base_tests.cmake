# base's suites, and dd.h's mechanisms beneath them, in C on tests/dd_test.h. The program links libdesktop::base alone,
# which proves that base and dd.h stand alone as C17.

add_executable(libdesktop_base_tests
    tests/base/base_tests.h
    tests/base/base_tests_main.c
    tests/base/base_value_tests.c
    tests/base/base_view_tests.c
    tests/base/base_arena_tests.c
    tests/base/base_pack_tests.c
    tests/base/base_file_tests.c
    tests/base/base_geometry_tests.c
    tests/dd_test.h)
target_link_libraries(libdesktop_base_tests PRIVATE libdesktop::base)
target_include_directories(libdesktop_base_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
dd_c_target(libdesktop_base_tests)

add_test(NAME libdesktop-base COMMAND libdesktop_base_tests)
set_tests_properties(libdesktop-base PROPERTIES LABELS "libdesktop-base;headless" TIMEOUT 120)
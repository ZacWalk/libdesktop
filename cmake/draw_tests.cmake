# draw's suites, in C on tests/dd_test.h. One program holds the layer's own suites - the kernels held to their plain
# twins, surfaces, grading, the canvas primitives, the list and the texture table, the rasteriser, the text layer on the
# fixed host, and the benchmark's scenes as a smoke test - and the golden suites, which hold draw to what an earlier
# implementation drew, from the pictures and digests under tests/data/golden/draw; each set runs as a test of its own,
# selected by name. The system text engine's suite is a program of its own, which links libdesktop::draw_native.
# CMakeLists.txt includes this in the top-level project only; draw.cmake adds the libraries.

# The processor's features, from a file of each processor's own, as draw.cmake chooses the kernels.
if(libdesktop_draw_x64)
    set(libdesktop_draw_test_cpu tests/draw/draw_test_cpu_x64.c)
elseif(libdesktop_draw_arm64)
    set(libdesktop_draw_test_cpu tests/draw/draw_test_cpu_arm64.c)
else()
    set(libdesktop_draw_test_cpu tests/draw/draw_test_cpu_other.c)
endif()

add_executable(libdesktop_draw_tests
    tests/draw/draw_tests.h
    tests/draw/draw_tests_main.c
    tests/draw/draw_test_support.c
    ${libdesktop_draw_test_cpu}
    # The C library the grading's goldens were made with, a file of each system's own.
    tests/draw/draw_test_libm_${LIBDESKTOP_BACKEND}.c
    tests/draw/draw_kernel_tests.c
    tests/draw/draw_surface_tests.c
    tests/draw/draw_grade_tests.c
    tests/draw/draw_canvas_tests.c
    tests/draw/draw_list_tests.c
    tests/draw/draw_raster_tests.c
    tests/draw/draw_text_tests.c
    tests/draw/draw_bench_tests.c
    tests/dd_test.h)
target_link_libraries(libdesktop_draw_tests PRIVATE libdesktop::draw)
# The kernel and canvas suites hold draw's internal tables and primitives.
target_include_directories(libdesktop_draw_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/draw")
dd_c_target(libdesktop_draw_tests)
# The scenes' coordinates are worked out in floats the goldens were made from; no multiply and add may fuse.
if(NOT MSVC)
    target_compile_options(libdesktop_draw_tests PRIVATE -ffp-contract=off)
endif()

add_test(NAME libdesktop-draw COMMAND libdesktop_draw_tests "draw.*")
set_tests_properties(libdesktop-draw PROPERTIES LABELS "libdesktop-draw;headless" TIMEOUT 900)

# The goldens are what an earlier implementation drew (docs/draw.md): one set for every system, but for the grading's
# values through the C library's mathematics, made with each library apart (draw_test_libm_<system>.c names it).
add_test(NAME libdesktop-draw-golden COMMAND libdesktop_draw_tests "golden.*"
    --data "${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
set_tests_properties(libdesktop-draw-golden PROPERTIES LABELS "libdesktop-draw;headless" TIMEOUT 900)

# The system text engine: DirectWrite, Pango or CoreText, each host made by a file of its system's own.
add_executable(libdesktop_draw_text_native_tests
    tests/draw/draw_text_native.h
    tests/draw/draw_text_native_main.c
    tests/draw/draw_text_native_tests.c
    tests/draw/draw_text_native_${LIBDESKTOP_BACKEND}.c
    tests/draw/draw_test_support.c
    ${libdesktop_draw_test_cpu}
    tests/dd_test.h)
target_link_libraries(libdesktop_draw_text_native_tests PRIVATE libdesktop::draw_native)
target_include_directories(libdesktop_draw_text_native_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/draw")
dd_c_target(libdesktop_draw_text_native_tests)

add_test(NAME libdesktop-draw-text-native COMMAND libdesktop_draw_text_native_tests)
set_tests_properties(libdesktop-draw-text-native PROPERTIES LABELS "libdesktop-draw;headless" TIMEOUT 600)
if(LIBDESKTOP_BACKEND STREQUAL "linux")
    set_property(TEST libdesktop-draw-text-native APPEND PROPERTY ENVIRONMENT
        "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tests/draw/text_lsan.supp")

    # A separate process starts Fontconfig with only test-owned fonts and checks snapshot retirement unsuppressed.
    add_executable(libdesktop_draw_pango_icon_tests
        tests/draw/draw_pango_icon_tests.c
        tests/sys/sys_test_temp.c)
    target_include_directories(libdesktop_draw_pango_icon_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(libdesktop_draw_pango_icon_tests PRIVATE
        libdesktop::draw_native libdesktop::sys PkgConfig::LIBDESKTOP_DRAW_TEXT_STACK)
    dd_c_target(libdesktop_draw_pango_icon_tests)
    add_test(NAME libdesktop-draw-pango-icons COMMAND libdesktop_draw_pango_icon_tests
        --data "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/pango")
    set_tests_properties(libdesktop-draw-pango-icons PROPERTIES
        LABELS "libdesktop-draw;headless" TIMEOUT 60 ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1;LSAN_OPTIONS=")
endif()

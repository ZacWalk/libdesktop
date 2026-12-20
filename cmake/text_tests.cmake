# text's suites, in C on tests/dd_test.h. The program links libdesktop::text alone, which proves the layer stands on
# base by itself. Its fixtures are under tests/data: the golden files of the answers an earlier implementation gave on
# the corpora too large to write by hand, in tests/data/golden - for the three largest, the date, fuzzy and UTF corpora,
# only their digests, the suites making those corpora again - and the sources the highlighters and the Markdown model
# read, frozen under tests/data/golden/text_syntax.

add_executable(libdesktop_text_tests
    tests/text/text_tests.h
    tests/text/text_tests_main.c
    tests/text/text_utf_tests.c
    tests/text/text_case_tests.c
    tests/text/text_case_host_${LIBDESKTOP_BACKEND}.c
    tests/text/text_wildcard_tests.c
    tests/text/text_fuzzy_tests.c
    tests/text/text_date_tests.c
    tests/text/text_base64_tests.c
    tests/text/text_json_tests.c
    tests/text/text_json_write_tests.c
    tests/text/text_number_tests.c
    tests/text/text_strings_tests.c
    tests/text/text_buffer_tests.c
    tests/text/text_syntax_tests.c
    tests/text/text_markdown_tests.c
    tests/text/text_table_tests.c
    tests/text/text_lines_tests.c
    tests/dd_test.h)
target_link_libraries(libdesktop_text_tests PRIVATE libdesktop::text)
# The date suite's generator steps through doubles with libm's nextafter; MSVC's C runtime has it without a library.
if(NOT MSVC)
    target_link_libraries(libdesktop_text_tests PRIVATE m)
endif()
target_include_directories(libdesktop_text_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
dd_c_target(libdesktop_text_tests)

add_test(NAME libdesktop-text COMMAND libdesktop_text_tests --data "${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
set_tests_properties(libdesktop-text PROPERTIES LABELS "libdesktop-text;headless" TIMEOUT 300)
if(DD_SANITIZE AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    # On hosted ARM64 the UTF, JSON and buffer cases can each take two minutes under the sanitizers.
    set_tests_properties(libdesktop-text PROPERTIES TIMEOUT 1200)
endif()

# The benchmark of the buffer and the highlighter, run small as a smoke test; run it without --smoke for its timings.
add_executable(libdesktop_text_bench tests/text/text_bench.c tests/dd_test.h)
target_link_libraries(libdesktop_text_bench PRIVATE libdesktop::text)
target_include_directories(libdesktop_text_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
dd_c_target(libdesktop_text_bench)

add_test(NAME libdesktop-text-bench
    COMMAND libdesktop_text_bench --smoke --data "${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
set_tests_properties(libdesktop-text-bench PROPERTIES LABELS "libdesktop-text;headless" TIMEOUT 120)

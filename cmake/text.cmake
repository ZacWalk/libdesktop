# libdesktop-text: the text and data no window needs, C17, above base. It links libdesktop::base alone, makes no system
# call and allocates only through the allocators its callers pass. Its headers are in include/libdesktop/text/, its
# sources in src/text/; cmake/text_tests.cmake registers its suites.

set(libdesktop_text_headers
    include/libdesktop/text.h
    include/libdesktop/text/utf.h
    include/libdesktop/text/case.h
    include/libdesktop/text/compare.h
    include/libdesktop/text/wildcard.h
    include/libdesktop/text/fuzzy.h
    include/libdesktop/text/date.h
    include/libdesktop/text/base64.h
    include/libdesktop/text/json.h
    include/libdesktop/text/json_write.h
    include/libdesktop/text/number.h
    include/libdesktop/text/strings.h
    include/libdesktop/text/syntax.h
    include/libdesktop/text/markdown.h
    include/libdesktop/text/buffer.h
    include/libdesktop/text/measure.h
    include/libdesktop/text/table.h
    include/libdesktop/text/lines.h
)

set(libdesktop_text_sources
    src/text/txt_internal.h
    src/text/txt_utf.c
    src/text/txt_case.c
    src/text/txt_case_table.c
    src/text/txt_compare.c
    src/text/txt_wildcard.c
    src/text/txt_fuzzy.c
    src/text/txt_date.c
    src/text/txt_base64.c
    src/text/txt_json.c
    src/text/txt_json_write.c
    src/text/txt_json_dtoa.c
    src/text/txt_number.c
    src/text/txt_strings.c
    src/text/txt_syntax.c
    src/text/txt_markdown.c
    src/text/txt_buffer.c
    src/text/txt_table.c
    src/text/txt_lines.c
)

# The code points the host's C runtime keeps unchanged where the Unicode case table maps them: data, not system calls,
# chosen by system so that text compares as the system it runs on compares it.
set(libdesktop_text_case_kept src/text/txt_case_kept_${LIBDESKTOP_BACKEND}.c)

add_library(libdesktop-text STATIC
    ${libdesktop_text_headers}
    ${libdesktop_text_sources}
    ${libdesktop_text_case_kept})
add_library(libdesktop::text ALIAS libdesktop-text)

set_target_properties(libdesktop-text PROPERTIES LINKER_LANGUAGE C)
target_include_directories(libdesktop-text PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(libdesktop-text PUBLIC libdesktop::base)
dd_c_target(libdesktop-text)

# The number readers accumulate a double as d * 10 + digit, and the JSON reader scales it by a power of ten. A compiler that
# may fuse a multiply and an add (Apple's arm64 clang does by default) rounds those differently from the systems that do not,
# so the text corpora's goldens would differ by platform. Held to the same rule as libdesktop-draw.
if(NOT MSVC)
    target_compile_options(libdesktop-text PRIVATE -ffp-contract=off)
endif()

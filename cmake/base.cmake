# libdesktop-base: libdesktop's helpers over dd.h, C17, at the bottom of the layers: the trap and LD_CHECK, the checked
# accessors of views, a bounded text buffer, and geometry. dd.h itself is include/dd.h, vendored from the dd repository.
# It links nothing, and is built by the same configure as the rest, on Windows and on POSIX systems alike.

set(libdesktop_base_headers
    include/dd.h
    include/libdesktop/base.h
    include/libdesktop/base/check.h
    include/libdesktop/base/geometry.h
    include/libdesktop/base/view.h
)

set(libdesktop_base_sources
    src/base/ld_base.c
)

add_library(libdesktop-base STATIC
    ${libdesktop_base_headers}
    ${libdesktop_base_sources})
add_library(libdesktop::base ALIAS libdesktop-base)

set_target_properties(libdesktop-base PROPERTIES LINKER_LANGUAGE C)
target_include_directories(libdesktop-base PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
dd_c_target(libdesktop-base)
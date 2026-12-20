# libdesktop-draw: draw, the C17 2D layer - colours, pixel surfaces in the caller's memory and their turns, the draw
# list, the CPU rasteriser and its kernels, the glyph atlas, colour grading, panoramas and text over the text seam. It
# links libdesktop::base alone, makes no system call and allocates only through the allocators its callers pass.
#
# libdesktop-draw-native (libdesktop::draw_native) holds the system text engines behind the seam - DirectWrite on
# Windows, the one C++ adapter, Pango on Linux and CoreText on macOS - each listed only on its own system, so a
# configure elsewhere looks for none of their libraries. platform links it. cmake/draw_tests.cmake registers the suites.

set(libdesktop_draw_headers
    include/libdesktop/draw.h
    include/libdesktop/draw/atlas.h
    include/libdesktop/draw/color.h
    include/libdesktop/draw/grade.h
    include/libdesktop/draw/list.h
    include/libdesktop/draw/paint.h
    include/libdesktop/draw/panorama.h
    include/libdesktop/draw/raster.h
    include/libdesktop/draw/replay.h
    include/libdesktop/draw/surface.h
    include/libdesktop/draw/test_host.h
    include/libdesktop/draw/text.h
    include/libdesktop/draw/text_host.h
    include/libdesktop/draw/textures.h
)

set(libdesktop_draw_sources
    src/draw/canvas.c
    src/draw/canvas.h
    src/draw/color.c
    src/draw/grade.c
    src/draw/kernels.h
    src/draw/kernels/kernels.c
    src/draw/kernels/kernels_plain.c
    src/draw/list.c
    src/draw/panorama.c
    src/draw/panorama.h
    src/draw/polygon.c
    src/draw/raster.c
    src/draw/surface.c
    src/draw/surface_internal.h
    src/draw/text.c
    src/draw/text_atlas.c
    src/draw/text_test_host.c
    src/draw/textures.c
    src/draw/yuv.c
    src/draw/yuv.h
)

# The SIMD kernels, each set in a fenced file of its own, which the runtime query selects. SSE2 is the x64 baseline and
# AVX2 takes its own flags; NEON is the arm64 baseline. Where the build is for another processor, a file of null getters
# stands in, so the selection has no conditional code.
set(libdesktop_draw_x64 FALSE)
if(CMAKE_GENERATOR_PLATFORM MATCHES "^x64$" OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(libdesktop_draw_x64 TRUE)
endif()
set(libdesktop_draw_arm64 FALSE)
if(CMAKE_GENERATOR_PLATFORM MATCHES "^ARM64$" OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|ARM64|arm64)$")
    set(libdesktop_draw_arm64 TRUE)
endif()
if(libdesktop_draw_x64)
    list(APPEND libdesktop_draw_sources src/draw/kernels/kernels_sse2.c src/draw/kernels/kernels_avx2.c)
else()
    list(APPEND libdesktop_draw_sources src/draw/kernels/kernels_no_x64.c)
endif()
if(libdesktop_draw_arm64)
    list(APPEND libdesktop_draw_sources src/draw/kernels/kernels_neon.c)
else()
    list(APPEND libdesktop_draw_sources src/draw/kernels/kernels_no_neon.c)
endif()

add_library(libdesktop-draw STATIC ${libdesktop_draw_headers} ${libdesktop_draw_sources})
add_library(libdesktop::draw ALIAS libdesktop-draw)

set_target_properties(libdesktop-draw PROPERTIES LINKER_LANGUAGE C)
target_include_directories(libdesktop-draw PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(libdesktop-draw PUBLIC libdesktop::base)
dd_c_target(libdesktop-draw)

# Every kernel is held to its plain twin bit for bit, so no compiler may fuse a multiply and an add the source keeps
# apart. MSVC's /fp:precise does not; GCC and Clang are told.
if(NOT MSVC)
    target_compile_options(libdesktop-draw PRIVATE -ffp-contract=off)
endif()
if(libdesktop_draw_x64)
    if(MSVC)
        set_source_files_properties(src/draw/kernels/kernels_avx2.c PROPERTIES COMPILE_OPTIONS /arch:AVX2)
    else()
        set_source_files_properties(src/draw/kernels/kernels_avx2.c PROPERTIES COMPILE_OPTIONS -mavx2)
    endif()
endif()

# The grading and the scalers call libm's tanh, exp2, atan2 and expf; MSVC's C runtime has them without a library.
if(NOT MSVC)
    target_link_libraries(libdesktop-draw PRIVATE m)
endif()

# ---- The system text engines --------------------------------------------------------------------------------------

set(libdesktop_draw_native_headers
    include/libdesktop/draw/text_coretext.h
    include/libdesktop/draw/text_dwrite.h
    include/libdesktop/draw/text_pango.h
)

if(LIBDESKTOP_BACKEND STREQUAL "win")
    add_library(libdesktop-draw-native STATIC ${libdesktop_draw_native_headers} src/draw/win/text_dwrite.cpp)
    # The one C++ adapter: exceptions on, caught at its edge, so none crosses into C.
    set_target_properties(libdesktop-draw-native PROPERTIES
        LINKER_LANGUAGE CXX
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(libdesktop-draw-native PRIVATE
            /utf-8 /W4 /EHs /permissive- /external:anglebrackets /external:W0)
    else()
        target_compile_options(libdesktop-draw-native PRIVATE -Wall -Wextra)
    endif()
    target_link_libraries(libdesktop-draw-native PRIVATE dwrite user32)
elseif(LIBDESKTOP_BACKEND STREQUAL "linux")
    add_library(libdesktop-draw-native STATIC ${libdesktop_draw_native_headers} src/draw/pango/text_pango.c)
    set_target_properties(libdesktop-draw-native PROPERTIES LINKER_LANGUAGE C)
    dd_c_target(libdesktop-draw-native)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LIBDESKTOP_DRAW_TEXT_STACK REQUIRED IMPORTED_TARGET pangoft2 fontconfig freetype2)
    target_link_libraries(libdesktop-draw-native PRIVATE PkgConfig::LIBDESKTOP_DRAW_TEXT_STACK)
elseif(LIBDESKTOP_BACKEND STREQUAL "macos")
    add_library(libdesktop-draw-native STATIC ${libdesktop_draw_native_headers} src/draw/coretext/text_coretext.c)
    set_target_properties(libdesktop-draw-native PROPERTIES LINKER_LANGUAGE C)
    dd_c_target(libdesktop-draw-native)
    target_link_libraries(libdesktop-draw-native PRIVATE
        "-framework CoreFoundation"
        "-framework CoreGraphics"
        "-framework CoreText")
endif()
add_library(libdesktop::draw_native ALIAS libdesktop-draw-native)
target_link_libraries(libdesktop-draw-native PUBLIC libdesktop::draw)

if(NOT PROJECT_IS_TOP_LEVEL AND NOT DD_WORKSPACE_BUILD)
    set_target_properties(libdesktop-draw-native PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()

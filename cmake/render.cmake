# libdesktop-render: rendering contexts, text, probes, software and native backends.

set(libdesktop_render_headers
    include/libdesktop/render.h
    include/libdesktop/render/color_adjust.h
    include/libdesktop/render/context.h
    include/libdesktop/render/counters.h
    include/libdesktop/render/paint.h
    include/libdesktop/render/probes.h
    include/libdesktop/render/device.h
    include/libdesktop/render/software.h
    include/libdesktop/render/text.h
    include/libdesktop/render/text_highlights.h
    include/libdesktop/render/win32.h
)

add_library(libdesktop-render STATIC
    ${libdesktop_render_headers}
    src/render/color.cpp
    src/render/counters.cpp
    src/render/font.cpp
    src/render/font_families.h
    src/render/raster.cpp
    src/render/raster.h
    src/render/software.cpp
    src/render/software_canvas.cpp
    src/render/software_context.cpp
    src/render/device.cpp
    src/render/polygon.cpp
    src/render/polygon.h
)
add_library(libdesktop::render ALIAS libdesktop-render)

# The pixel kernels' AVX2 half, compiled for AVX2 alone and reached only once the processor says it has it
# (core.cmake decides libdesktop_core_x86). The kernels need no precompiled header, which GCC would refuse to share
# with a file built with -mavx2.
set_source_files_properties(src/render/raster.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
if(libdesktop_core_x86)
    target_sources(libdesktop-render PRIVATE src/render/raster_avx2.cpp)
    if(MSVC)
        set_source_files_properties(src/render/raster_avx2.cpp PROPERTIES COMPILE_OPTIONS /arch:AVX2
            SKIP_PRECOMPILE_HEADERS ON)
    else()
        set_source_files_properties(src/render/raster_avx2.cpp PROPERTIES COMPILE_OPTIONS -mavx2
            SKIP_PRECOMPILE_HEADERS ON)
    endif()
endif()

target_compile_features(libdesktop-render PUBLIC cxx_std_23)
target_link_libraries(libdesktop-render PUBLIC libdesktop::platform)
target_include_directories(libdesktop-render PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_precompile_headers(libdesktop-render PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/render.h")

if(MSVC)
    target_compile_options(libdesktop-render PRIVATE /bigobj /W4 /sdl)
    libdesktop_enable_msvc_exceptions(libdesktop-render)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(libdesktop-render PRIVATE -Wall -Wno-unknown-pragmas -Wno-multichar)
endif()

if(LIBDESKTOP_BACKEND STREQUAL "win")
    # Consumers still compile their own executable resource scripts; enable RC once for the tree.
    enable_language(RC)
    target_compile_definitions(libdesktop-render PRIVATE UNICODE _UNICODE)
    target_sources(libdesktop-render PRIVATE
        include/libdesktop/render/win32.h
        src/render/win/internal.h
        src/render/win/d3d11.cpp
        src/render/win/font.cpp
        src/render/win/software_present.cpp
        src/render/win/text_surfaces.cpp
        src/render/win/window_device.cpp
    )

    file(GLOB libdesktop_fxc_candidates
        "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/*/x64/fxc.exe"
        "$ENV{ProgramFiles}/Windows Kits/10/bin/*/x64/fxc.exe")
    set(libdesktop_fxc_dirs "")
    foreach(candidate IN LISTS libdesktop_fxc_candidates)
        get_filename_component(dir "${candidate}" DIRECTORY)
        list(APPEND libdesktop_fxc_dirs "${dir}")
    endforeach()
    list(SORT libdesktop_fxc_dirs)
    list(REVERSE libdesktop_fxc_dirs)

    find_program(FXC_EXECUTABLE NAMES fxc HINTS ${libdesktop_fxc_dirs} DOC "The Direct3D shader compiler")
    if(NOT FXC_EXECUTABLE)
        message(FATAL_ERROR "fxc was not found; libdesktop-render's shaders cannot be built")
    endif()

    set(libdesktop_render_shader_dir "${CMAKE_CURRENT_BINARY_DIR}/render_shaders")
    file(MAKE_DIRECTORY "${libdesktop_render_shader_dir}")

    set(libdesktop_pixel_shaders audio_vis_ps circle_ps font_ps pano_ps polygon_ps rgb_bicubic_ps rgb_plain_ps rgb_ps solid_ps yuv_bicubic_ps yuv_ps
        yuv_hdr_bicubic_ps yuv_hdr_ps)
    set(libdesktop_vertex_shaders vs)
    set(libdesktop_render_shader_outputs "")
    set(libdesktop_render_shader_symbols "")
    file(GLOB libdesktop_shader_includes CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/render/shaders/*.hlsli")

    foreach(shader IN LISTS libdesktop_pixel_shaders libdesktop_vertex_shaders)
        if(shader IN_LIST libdesktop_vertex_shaders)
            set(profile vs_4_0)
        else()
            set(profile ps_4_0)
        endif()

        set(out "${libdesktop_render_shader_dir}/${shader}.cso")
        add_custom_command(
            OUTPUT "${out}"
            COMMAND "${FXC_EXECUTABLE}" /nologo /T ${profile} /E main
                /Fo "${out}" "${CMAKE_CURRENT_SOURCE_DIR}/src/render/shaders/${shader}.hlsl"
            MAIN_DEPENDENCY "${CMAKE_CURRENT_SOURCE_DIR}/src/render/shaders/${shader}.hlsl"
            DEPENDS ${libdesktop_shader_includes}
            COMMENT "Compiling ${shader}.hlsl (${profile})"
            VERBATIM)
        list(APPEND libdesktop_render_shader_outputs "${out}")
        list(APPEND libdesktop_render_shader_symbols "libdesktop_shader_${shader}")
    endforeach()

    set(libdesktop_render_shader_cpp "${CMAKE_CURRENT_BINARY_DIR}/libdesktop_render_shaders.cpp")
    add_custom_command(
        OUTPUT "${libdesktop_render_shader_cpp}"
        COMMAND "${CMAKE_COMMAND}"
            "-DOUTPUT=${libdesktop_render_shader_cpp}"
            "-DINPUTS=${libdesktop_render_shader_outputs}"
            "-DSYMBOLS=${libdesktop_render_shader_symbols}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_binary_resources.cmake"
        DEPENDS ${libdesktop_render_shader_outputs}
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_binary_resources.cmake"
        COMMENT "Embedding libdesktop-render shaders"
        VERBATIM)
    set_source_files_properties("${libdesktop_render_shader_cpp}" PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_sources(libdesktop-render PRIVATE "${libdesktop_render_shader_cpp}")
    add_custom_target(libdesktop_render_shaders DEPENDS ${libdesktop_render_shader_outputs})
    add_dependencies(libdesktop-render libdesktop_render_shaders)

    target_link_libraries(libdesktop-render PUBLIC d3d11 dxgi dwrite dxguid windowscodecs)
elseif(LIBDESKTOP_SDL_POSIX)
    # SDL's window surface presents what the software renderer draws; each Unix picks its native text engine
    # (Pango/fontconfig/FreeType on Linux; CoreText on macOS).
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sdl3.cmake")
    target_sources(libdesktop-render PRIVATE src/render/sdl/window_device.cpp)
    target_link_libraries(libdesktop-render PRIVATE SDL3::SDL3-static)

    if(LIBDESKTOP_BACKEND STREQUAL "linux")
        target_sources(libdesktop-render PRIVATE src/render/pango/text.cpp)
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(LIBDESKTOP_TEXT_STACK REQUIRED IMPORTED_TARGET GLOBAL pangoft2 fontconfig freetype2)
        target_link_libraries(libdesktop-render PRIVATE PkgConfig::LIBDESKTOP_TEXT_STACK)
    elseif(LIBDESKTOP_BACKEND STREQUAL "macos")
        target_sources(libdesktop-render PRIVATE src/render/coretext/text.mm)
        set_source_files_properties(src/render/coretext/text.mm PROPERTIES
            COMPILE_OPTIONS "-fobjc-arc"
            SKIP_PRECOMPILE_HEADERS ON)
        target_link_libraries(libdesktop-render PRIVATE
            "-framework CoreFoundation"
            "-framework CoreGraphics"
            "-framework CoreText"
            "-framework Foundation"
        )
    endif()
endif()

# libdesktop-platform: platform, the top of libdesktop (docs/platform.md) - the application and its loop, its
# windows and popups as the surfaces of each window's ui, input and the input method, the clipboard, drags, the system's
# dialogs, cursors, the tray, audio, presentation, textures, accessibility providers and the agent's transport. It links
# ui, draw and its system text engine, and sys. Its public headers are include/libdesktop/platform.h and
# include/libdesktop/platform/; the loop is src/platform/pf_*.c, written once over the backend seam
# (platform/backend.h), and each system is a backend of fenced files that CMake selects below: src/platform/win/ is
# Windows' (Win32, Direct3D 11, DirectWrite through draw's adapter, UI Automation); src/platform/sdl/ is SDL3's, for
# Linux and macOS, with linux/ and macos/ beside it. Its suites are registered in cmake/platform_tests.cmake.

set(libdesktop_platform_headers
    include/libdesktop/platform.h
    include/libdesktop/platform/agent.h
    include/libdesktop/platform/app.h
    include/libdesktop/platform/audio.h
    include/libdesktop/platform/backend.h
    include/libdesktop/platform/clipboard.h
    include/libdesktop/platform/data.h
    include/libdesktop/platform/dialogs.h
    include/libdesktop/platform/drag.h
    include/libdesktop/platform/image.h
    include/libdesktop/platform/input.h
    include/libdesktop/platform/post.h
    include/libdesktop/platform/shell.h
    include/libdesktop/platform/system.h
    include/libdesktop/platform/window.h
)

# The loop, which every backend shares.
set(libdesktop_platform_sources
    src/platform/pf_internal.h
    src/platform/pf_agent.c
    src/platform/pf_audio_mix.c
    src/platform/pf_audio_mix.h
    src/platform/pf_core.c
    src/platform/pf_data.c
    src/platform/pf_event.c
    src/platform/pf_guard.c
    src/platform/pf_image.c
    src/platform/pf_image_internal.h
    src/platform/pf_log.c
    src/platform/pf_mail.c
    src/platform/pf_menu.c
    src/platform/pf_present.c
    src/platform/pf_session.c
    src/platform/pf_text.c
    src/platform/pf_ui.c
    src/platform/pf_window.c
)

add_library(libdesktop-platform STATIC ${libdesktop_platform_headers} ${libdesktop_platform_sources})
add_library(libdesktop::platform ALIAS libdesktop-platform)

set_target_properties(libdesktop-platform PROPERTIES LINKER_LANGUAGE C)
dd_c_target(libdesktop-platform)
target_link_libraries(libdesktop-platform
    PUBLIC libdesktop::ui libdesktop::draw libdesktop::sys libdesktop::base
    PRIVATE libdesktop::draw_native)
target_include_directories(libdesktop-platform
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/platform")

# The faces' sizes and the layers' placement call libm's lround, floor and ceil; MSVC's C runtime has them without one.
if(NOT MSVC)
    target_link_libraries(libdesktop-platform PUBLIC m)
endif()

if(LIBDESKTOP_BACKEND STREQUAL "win")
    # The Windows backend: its own window procedure, the drawn caption, DWM, per-monitor DPI, GDI and Direct3D 11, and
    # the services - clipboard, drags, dialogs, the shell, audio, UI Automation - each a file of its own.
    target_sources(libdesktop-platform PRIVATE
        src/platform/win/win_internal.h
        src/platform/win/win_core.c
        src/platform/win/win_d3d.c
        src/platform/win/win_tone_map.c
        src/platform/win/win_present.c
        src/platform/win/win_stdio.c
        src/platform/win/win_system.c
        src/platform/win/win_window.c
        src/platform/win/win_wndproc.c
        src/platform/win/access_win.c
        src/platform/win/access_win.h
        src/platform/win/audio_output_win.c
        src/platform/win/audio_win.c
        src/platform/win/audio_win.h
        src/platform/win/uia_provider_win.c
        src/platform/win/clipboard_formats_win.h
        src/platform/win/clipboard_win.c
        src/platform/win/dialogs_win.c
        src/platform/win/system_prompts_win.c
        src/platform/win/drag_win.c
        src/platform/win/image_win.c
        src/platform/win/png_win.c
        src/platform/win/shell_win.c
    )
    target_compile_definitions(libdesktop-platform PRIVATE UNICODE _UNICODE)

    # The pointers the platform brings are .cur files, turned into arrays while configuring, so the library owns their
    # bytes and no executable needs a resource script for them.
    set(libdesktop_platform_cursor_c "${CMAKE_CURRENT_BINARY_DIR}/platform_cursors.c")
    set(libdesktop_platform_cursor_text
        "// Generated from src/platform/win/res by CMake. Do not edit.\n#include <stddef.h>\n#include <stdint.h>\n\n")
    foreach(cursor IN ITEMS hand hand_down hand_up move select zoom)
        set(path "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win/res/${cursor}.cur")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
        file(READ "${path}" hex HEX)
        string(REGEX REPLACE "([0-9A-Fa-f][0-9A-Fa-f])" "0x\\1," bytes "${hex}")
        string(LENGTH "${hex}" hex_length)
        math(EXPR length "${hex_length} / 2")
        string(APPEND libdesktop_platform_cursor_text
            "extern const uint8_t pf_cursor_${cursor}[];\n"
            "const uint8_t pf_cursor_${cursor}[] = {${bytes}};\n"
            "extern const size_t pf_cursor_${cursor}_size;\n"
            "const size_t pf_cursor_${cursor}_size = ${length};\n")
    endforeach()
    file(WRITE "${libdesktop_platform_cursor_c}.in" "${libdesktop_platform_cursor_text}")
    configure_file("${libdesktop_platform_cursor_c}.in" "${libdesktop_platform_cursor_c}" COPYONLY)
    target_sources(libdesktop-platform PRIVATE "${libdesktop_platform_cursor_c}")

    target_link_libraries(libdesktop-platform PUBLIC
        user32 gdi32 shell32 ole32 oleaut32 dwmapi imm32 d3d11 dxgi dxguid wtsapi32 shcore advapi32 uuid windowscodecs
        avrt oleacc UIAutomationCore)

    # The shaders the GPU path draws a list with - the solid fill, the anti-aliased circle, the glyph atlas's coverage,
    # the picture shaders with the grade, the layers' composite and the glass of the visualiser's bars - compiled by fxc
    # into headers of byte arrays that win_d3d.c includes.
    file(GLOB libdesktop_platform_fxc_candidates
        "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/*/x64/fxc.exe"
        "$ENV{ProgramFiles}/Windows Kits/10/bin/*/x64/fxc.exe")
    set(libdesktop_platform_fxc_dirs "")
    foreach(candidate IN LISTS libdesktop_platform_fxc_candidates)
        get_filename_component(dir "${candidate}" DIRECTORY)
        list(APPEND libdesktop_platform_fxc_dirs "${dir}")
    endforeach()
    list(SORT libdesktop_platform_fxc_dirs)
    list(REVERSE libdesktop_platform_fxc_dirs)
    find_program(FXC_EXECUTABLE NAMES fxc HINTS ${libdesktop_platform_fxc_dirs} DOC "The Direct3D shader compiler")
    if(NOT FXC_EXECUTABLE)
        message(FATAL_ERROR "fxc was not found; libdesktop-platform's shaders cannot be built")
    endif()

    set(libdesktop_platform_shader_dir "${CMAKE_CURRENT_BINARY_DIR}/platform_shaders")
    file(MAKE_DIRECTORY "${libdesktop_platform_shader_dir}")
    file(GLOB libdesktop_platform_shader_includes CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win/shaders/*.hlsli")
    set(libdesktop_platform_shader_outputs "")
    foreach(shader IN ITEMS vs solid_ps circle_ps font_ps rgb_ps rgb_plain_ps rgb_bicubic_ps layer_ps
        audio_vis_ps pano_ps yuv_ps yuv_bicubic_ps tone_map_cs)
        set(shader_src "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win/shaders/${shader}.hlsl")
        if(shader STREQUAL "vs")
            set(profile vs_4_0)
        elseif(shader STREQUAL "tone_map_cs")
            set(profile cs_5_0)
        else()
            set(profile ps_4_0)
        endif()
        set(out "${libdesktop_platform_shader_dir}/pf_shader_${shader}.h")
        add_custom_command(
            OUTPUT "${out}"
            COMMAND "${FXC_EXECUTABLE}" /nologo /T ${profile} /E main /Vn pf_shader_${shader} /Fh "${out}"
                "${shader_src}"
            DEPENDS "${shader_src}" ${libdesktop_platform_shader_includes}
            COMMENT "Compiling ${shader}.hlsl (${profile})"
            VERBATIM)
        list(APPEND libdesktop_platform_shader_outputs "${out}")
    endforeach()
    add_custom_target(libdesktop_platform_shaders DEPENDS ${libdesktop_platform_shader_outputs})
    add_dependencies(libdesktop-platform libdesktop_platform_shaders)
    # The shaders' headers are fxc's, included as the system's are, so dd's warnings do not reach them.
    if(MSVC)
        target_compile_options(libdesktop-platform PRIVATE "/external:I${libdesktop_platform_shader_dir}")
    else()
        target_include_directories(libdesktop-platform SYSTEM PRIVATE "${libdesktop_platform_shader_dir}")
    endif()
elseif(LIBDESKTOP_SDL_POSIX)
    # The SDL backend, for Linux and macOS: windows, input, the loop's wait and presentation over SDL3 - SDL_GPU where
    # there is a device, the window's surface where there is not, which is every run of SDL's offscreen driver - and
    # what each system answers its own way in linux/ or macos/.
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sdl3.cmake")
    target_sources(libdesktop-platform PRIVATE
        src/platform/sdl/sdl_internal.h
        src/platform/sdl/services_sdl.h
        src/platform/sdl/sdl_core.c
        src/platform/sdl/sdl_events.c
        src/platform/sdl/sdl_gpu.c
        src/platform/sdl/sdl_keys.c
        src/platform/sdl/sdl_png.c
        src/platform/sdl/sdl_present.c
        src/platform/sdl/sdl_stdio.c
        src/platform/sdl/sdl_system.c
        src/platform/sdl/sdl_window.c
        src/platform/sdl/access_sdl.c
        src/platform/sdl/audio_sdl.c
        src/platform/sdl/clipboard_sdl.c
        src/platform/sdl/dialogs_sdl.c
        src/platform/sdl/drag_sdl.c
        src/platform/sdl/image_sdl.c
        src/platform/sdl/shell_sdl.c
    )
    target_include_directories(libdesktop-platform PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/sdl")
    target_link_libraries(libdesktop-platform PRIVATE SDL3::SDL3-static ${CMAKE_DL_LIBS})
    # JPEG decoding uses a caller-provided static JPEG target when LIBDESKTOP_JPEG_TARGET is set (such as
    # libfiles::jpeg), Apple ImageIO on macOS (image_macos.m), or else the system's libjpeg-turbo loaded at run time
    # (image_sdl.c). PNG and BMP are decoded by SDL.
    set(LIBDESKTOP_JPEG_TARGET "" CACHE STRING
        "Optional CMake target providing static libjpeg headers and archive on Unix instead of system libjpeg")
    if(LIBDESKTOP_JPEG_TARGET)
        if(NOT TARGET "${LIBDESKTOP_JPEG_TARGET}")
            message(FATAL_ERROR "LIBDESKTOP_JPEG_TARGET '${LIBDESKTOP_JPEG_TARGET}' does not exist")
        endif()
        target_link_libraries(libdesktop-platform PRIVATE "${LIBDESKTOP_JPEG_TARGET}")
        target_compile_definitions(libdesktop-platform PRIVATE LIBDESKTOP_STATIC_JPEG=1)
    elseif(NOT APPLE)
        find_package(JPEG REQUIRED)
        target_include_directories(libdesktop-platform SYSTEM PRIVATE ${JPEG_INCLUDE_DIRS})
    endif()
    if(LIBDESKTOP_BACKEND STREQUAL "linux")
        target_sources(libdesktop-platform PRIVATE src/platform/linux/os_linux.c)
    elseif(LIBDESKTOP_BACKEND STREQUAL "macos")
        # The fenced Objective-C files are ARC's; the rest of macOS's seams are C.
        target_sources(libdesktop-platform PRIVATE
            src/platform/macos/os_macos.c
            src/platform/macos/appkit_macos.m
            src/platform/macos/image_macos.m)
        set_source_files_properties(src/platform/macos/appkit_macos.m src/platform/macos/image_macos.m
            PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_link_libraries(libdesktop-platform PRIVATE "-framework AppKit" "-framework Foundation"
            "-framework ImageIO" "-framework CoreGraphics")
    endif()
endif()

if(NOT PROJECT_IS_TOP_LEVEL AND NOT DD_WORKSPACE_BUILD)
    set_target_properties(libdesktop-platform PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()

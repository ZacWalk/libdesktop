cmake_minimum_required(VERSION 3.21)

project(libdesktop LANGUAGES C CXX VERSION 0.2.0)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(DD_SANITIZE "Build with AddressSanitizer (and UBSan on GCC)" OFF)
if(DD_SANITIZE)
    if(MSVC)
        foreach(lang C CXX)
            string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_${lang}_FLAGS_DEBUG "${CMAKE_${lang}_FLAGS_DEBUG}")
        endforeach()
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
    elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    else()
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    endif()
endif()

# Release builds are compiled for speed. A release preset that builds RelWithDebInfo for its PDBs would otherwise have
# CMake downgrade /O2's implied /Ob2 to /Ob1, limiting inlining to functions marked inline. Replaced rather than
# appended, since appending /Ob2 leaves both on the command line and makes every compile report D9025.
if(MSVC)
    foreach(lang C CXX)
        string(REPLACE "/Ob1" "/Ob2" CMAKE_${lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${lang}_FLAGS_RELWITHDEBINFO}")
    endforeach()
endif()

# The backends each system builds: Windows its own (src/<layer>/win); Unix desktops share SDL + POSIX
# (LIBDESKTOP_SDL_POSIX) over a per-OS folder (src/<layer>/linux on Linux, src/<layer>/macos on macOS).
if(WIN32)
    set(LIBDESKTOP_BACKEND win)
    set(LIBDESKTOP_SDL_POSIX FALSE)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(LIBDESKTOP_BACKEND linux)
    set(LIBDESKTOP_SDL_POSIX TRUE)
elseif(APPLE)
    set(LIBDESKTOP_BACKEND macos)
    set(LIBDESKTOP_SDL_POSIX TRUE)
    enable_language(OBJC)
else()
    message(FATAL_ERROR "There is no libdesktop backend for ${CMAKE_SYSTEM_NAME}: libdesktop builds on Windows, "
                        "Linux, and macOS.")
endif()

# dd's C settings, the same script in every repository: dd_c_target(target) on every first-party C target.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-c.cmake")

# The layers, bottom up (README.md). Each fragment defines its target, libdesktop::<layer>.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/base.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/text.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sys.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/web.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/draw.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ui.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/platform.cmake")

if(NOT PROJECT_IS_TOP_LEVEL AND NOT DD_WORKSPACE_BUILD)
    foreach(target IN ITEMS libdesktop-base libdesktop-text libdesktop-sys libdesktop-web libdesktop-draw libdesktop-ui
                            libdesktop-platform)
        set_target_properties(${target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endforeach()
endif()

# libdesktop_add_app() and libdesktop_add_agent_test(), for applications.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/libdesktop_add_app.cmake")

if(PROJECT_IS_TOP_LEVEL OR DD_WORKSPACE_BUILD)
    enable_testing()
    find_package(Python3 3.9 QUIET COMPONENTS Interpreter)

    # Each layer's suites: C on tests/dd_test.h, registered by the layer's own fragment.
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/base_tests.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/text_tests.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sys_tests.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/web_tests.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/draw_tests.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ui_tests.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/platform_tests.cmake")

    # The vendored dd.h and dd_test.h are dd's own (cmake/dd-h.cmake).
    add_test(NAME dd-h COMMAND "${CMAKE_COMMAND}" "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-h.cmake")
    set_tests_properties(dd-h PROPERTIES LABELS "libdesktop-base;headless" TIMEOUT 60)

    # dd's allocation-site test (cmake/alloc-sites.cmake, the same script in every repository): no source calls the C
    # runtime's allocator - the application provides one. A fenced file listed here says why it must.
    set(libdesktop_alloc_allowed
        # sys's heap: the system heap, provided for an application to pass as its own allocator
        src/sys/heap.c)
    add_test(NAME alloc-sites COMMAND "${CMAKE_COMMAND}" "-DROOT=${CMAKE_CURRENT_SOURCE_DIR}" "-DDIRS=src;include"
        "-DALLOWED=${libdesktop_alloc_allowed}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/alloc-sites.cmake")
    # A Linux build that reads its sources over WSL's /mnt/c takes about a minute to read them; on a native disk, a second.
    set_tests_properties(alloc-sites PROPERTIES LABELS "libdesktop-base;headless" TIMEOUT 300)

    # Each public header compiled alone, as C and as C++, in a translation unit of its own, so that none leans on what
    # another included before it. The Windows headers are for Windows' own code.
    file(GLOB_RECURSE libdesktop_public_headers RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/include" CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/*.h")
    if(NOT LIBDESKTOP_BACKEND STREQUAL "win")
        list(FILTER libdesktop_public_headers EXCLUDE REGEX "/win32\\.h$")
    endif()
    list(APPEND libdesktop_public_headers dd.h)
    set(libdesktop_header_checks)
    foreach(header IN LISTS libdesktop_public_headers)
        string(MAKE_C_IDENTIFIER "${header}" header_check)
        foreach(ext IN ITEMS c cpp)
            set(check "${CMAKE_CURRENT_BINARY_DIR}/header_checks/${header_check}.${ext}")
            file(CONFIGURE OUTPUT "${check}" CONTENT "#include \"${header}\"\n")
            list(APPEND libdesktop_header_checks "${check}")
        endforeach()
    endforeach()
    add_library(libdesktop_header_checks OBJECT ${libdesktop_header_checks})
    target_link_libraries(libdesktop_header_checks PRIVATE libdesktop::platform)
    dd_c_target(libdesktop_header_checks)
    if(MSVC)
        target_compile_definitions(libdesktop_header_checks PRIVATE UNICODE _UNICODE)
    endif()
    # The build compiles them; the test compiles any that changed since.
    add_test(NAME libdesktop-headers COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --config $<CONFIG>
        --target libdesktop_header_checks)
    set_tests_properties(libdesktop-headers PROPERTIES LABELS "libdesktop-headers;headless" TIMEOUT 600)

    if(Python3_Interpreter_FOUND)
        add_test(NAME libdesktop-icon-tools COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_iconlib.py")
        set_tests_properties(libdesktop-icon-tools PROPERTIES LABELS "libdesktop-platform;headless" TIMEOUT 30)
        # The MCP client's own work: a PNG compressed again keeps its pixels, and arguments are typed by their schema.
        add_test(NAME libdesktop-mcp-client COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_mcp_client.py")
        set_tests_properties(libdesktop-mcp-client PROPERTIES LABELS "libdesktop-ui;headless" TIMEOUT 120)
    endif()
endif()
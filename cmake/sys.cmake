# libdesktop-sys: the operating system without windows, in C17 on dd.h and libdesktop's base (docs/sys.md):
# files and folders, mapping, threads, locks, the pool, time, processes and their streams, the environment, the CPU, and the
# system heap as the allocator an application may pass as its own, with the dispatch, file reader and writer and progress
# that wire libraries to them. It links libdesktop::base alone, and is built by the same configure as the rest, on Windows
# and on POSIX systems alike; each system's backend is a fenced folder of its own.

set(libdesktop_sys_headers
    include/libdesktop/sys.h
    include/libdesktop/sys/atomic.h
    include/libdesktop/sys/console.h
    include/libdesktop/sys/cpu.h
    include/libdesktop/sys/file.h
    include/libdesktop/sys/heap.h
    include/libdesktop/sys/mapping.h
    include/libdesktop/sys/memory.h
    include/libdesktop/sys/path.h
    include/libdesktop/sys/pool.h
    include/libdesktop/sys/process.h
    include/libdesktop/sys/sync.h
    include/libdesktop/sys/system.h
    include/libdesktop/sys/thread.h
    include/libdesktop/sys/time.h
)

# What every system shares: the drafts and the packed results, the heap, the file reader and writer over a file and a
# mapping, the worker pool and its dispatch, and the folder listing, the environment and captured process output, which
# the backends' primitives are composed into. heap.c is the one file that calls the C runtime's allocator.
set(libdesktop_sys_portable_sources
    src/sys/sys_internal.h
    src/sys/sys_internal.c
    src/sys/results.c
    src/sys/heap.c
    src/sys/file_io.c
    src/sys/pool.c
    src/sys/dir_list.c
    src/sys/environment.c
    src/sys/capture.c
    src/sys/path_text.c
    src/sys/test_hooks.c
)

if(LIBDESKTOP_BACKEND STREQUAL "win")
    set(libdesktop_sys_backend_sources
        src/sys/win/sys_win.h
        src/sys/win/common_win.c
        src/sys/win/memory_win.c
        src/sys/win/mapping_win.c
        src/sys/win/file_win.c
        src/sys/win/path_win.c
        src/sys/win/time_win.c
        src/sys/win/thread_win.c
        src/sys/win/sync_win.c
        src/sys/win/process_win.c
        src/sys/win/system_win.c
        src/sys/win/cpu_win.c
        src/sys/win/console_win.c
        src/sys/win/path_key_win.c
    )
elseif(LIBDESKTOP_SDL_POSIX)
    # The primitives any POSIX system shares, and the seams each Unix answers its own way.
    set(libdesktop_sys_backend_sources
        src/sys/posix/sys_posix.h
        src/sys/posix/seams.h
        src/sys/posix/common_posix.c
        src/sys/posix/memory_posix.c
        src/sys/posix/mapping_posix.c
        src/sys/posix/file_posix.c
        src/sys/posix/path_posix.c
        src/sys/posix/time_posix.c
        src/sys/posix/thread_posix.c
        src/sys/posix/sync_posix.c
        src/sys/posix/process_posix.c
        src/sys/posix/system_posix.c
        src/sys/posix/cpu_posix.c
        src/sys/posix/console_posix.c
        src/sys/posix/path_key_posix.c
    )
    if(LIBDESKTOP_BACKEND STREQUAL "linux")
        list(APPEND libdesktop_sys_backend_sources src/sys/linux/seams_linux.c)
    elseif(LIBDESKTOP_BACKEND STREQUAL "macos")
        list(APPEND libdesktop_sys_backend_sources src/sys/macos/seams_macos.c)
    endif()
endif()

add_library(libdesktop-sys STATIC
    ${libdesktop_sys_headers}
    ${libdesktop_sys_portable_sources}
    ${libdesktop_sys_backend_sources})
add_library(libdesktop::sys ALIAS libdesktop-sys)

set_target_properties(libdesktop-sys PROPERTIES LINKER_LANGUAGE C)
target_include_directories(libdesktop-sys PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(libdesktop-sys PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/sys" "${CMAKE_CURRENT_SOURCE_DIR}/src/sys/posix")
target_link_libraries(libdesktop-sys PUBLIC libdesktop::base)
dd_c_target(libdesktop-sys)

if(LIBDESKTOP_BACKEND STREQUAL "win")
    # BCryptGenRandom for random bytes, the known folder GUIDs with SHGetKnownFolderPath and CoTaskMemFree for the
    # user's folder, and NormalizeString for sys_normalize_nfc.
    target_link_libraries(libdesktop-sys PRIVATE bcrypt shell32 ole32 uuid normaliz)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(libdesktop-sys PUBLIC Threads::Threads)
endif()

# The window-less file services (sys_files.cmake) and the application services (sys_app.cmake) add their sources to
# libdesktop-sys.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sys_files.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/sys_app.cmake")

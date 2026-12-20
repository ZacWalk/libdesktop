# libdesktop-sys's window-less application services: the application's identity and folders, its settings, log and crash
# reports, embedded resources, text encodings, locale, single instance, launching, system and environment information,
# loops and the work queues served by the pool. sys.cmake includes this, and it adds its sources to libdesktop-sys;
# sys_app_tests.cmake registers its test program.

set(libdesktop_sys_app_headers
    include/libdesktop/sys/app.h
    include/libdesktop/sys/crash.h
    include/libdesktop/sys/encoding.h
    include/libdesktop/sys/info.h
    include/libdesktop/sys/instance.h
    include/libdesktop/sys/launch.h
    include/libdesktop/sys/locale.h
    include/libdesktop/sys/log.h
    include/libdesktop/sys/loop.h
    include/libdesktop/sys/program.h
    include/libdesktop/sys/resources.h
    include/libdesktop/sys/settings.h
    include/libdesktop/sys/tasks.h
)

# Portable: no system call. Each function it needs from a system is declared in the backend's files below.
set(libdesktop_sys_app_portable
    src/sys/app/app_internal.h
    src/sys/app/settings_internal.h
    src/sys/app/crash_internal.h
    src/sys/app/app.c
    src/sys/app/log.c
    src/sys/app/settings.c
    src/sys/app/crash.c
    src/sys/app/crash_files.c
    src/sys/app/resources.c
    src/sys/app/encoding.c
    src/sys/app/locale.c
    src/sys/app/program.c
    src/sys/app/tasks.c
    src/sys/app/loop.c
    src/sys/app/info.c
    src/sys/app/instance.c
    src/sys/app/launch.c
    src/sys/app/process_lines.c
)

if(LIBDESKTOP_BACKEND STREQUAL "win")
    set(libdesktop_sys_app_backend
        src/sys/app/win/app_win.h
        src/sys/app/win/app_win.c
        src/sys/app/win/settings_win.c
        src/sys/app/win/crash_win.c
        src/sys/app/win/info_win.c
        src/sys/app/win/instance_win.c
        src/sys/app/win/launch_win.c
        src/sys/app/win/locale_win.c
        src/sys/app/win/encoding_win.c
    )
elseif(LIBDESKTOP_BACKEND STREQUAL "linux" OR LIBDESKTOP_BACKEND STREQUAL "macos")
    # What every POSIX system shares, then the seams Linux or macOS answer their own way.
    set(libdesktop_sys_app_backend
        src/sys/app/posix/app_posix.h
        src/sys/app/posix/app_posix.c
        src/sys/app/posix/settings_posix.c
        src/sys/app/posix/crash_posix.c
        src/sys/app/posix/info_posix.c
        src/sys/app/posix/instance_posix.c
        src/sys/app/posix/launch_posix.c
        src/sys/app/posix/locale_posix.c
        src/sys/app/posix/encoding_posix.c
    )
    if(LIBDESKTOP_BACKEND STREQUAL "linux")
        list(APPEND libdesktop_sys_app_backend src/sys/app/linux/seams_linux.c)
    else()
        list(APPEND libdesktop_sys_app_backend src/sys/app/macos/seams_macos.c)
    endif()
endif()

target_sources(libdesktop-sys PRIVATE
    ${libdesktop_sys_app_headers}
    ${libdesktop_sys_app_portable}
    ${libdesktop_sys_app_backend})

if(LIBDESKTOP_BACKEND STREQUAL "win")
    target_link_libraries(libdesktop-sys PRIVATE advapi32)
endif()

# libdesktop-sys's window-less file services: the path state and listings, copies, moves and deletes with progress and
# cancellation, the Trash, the folder watch, drives and storage, known folders, shell metadata and thumbnails. sys.cmake
# includes this, and it adds its sources to libdesktop-sys; sys_files_tests.cmake registers its test program.

set(libdesktop_sys_files_headers
    include/libdesktop/sys/known.h
    include/libdesktop/sys/listing.h
    include/libdesktop/sys/shell.h
    include/libdesktop/sys/thumbnail.h
    include/libdesktop/sys/transfer.h
    include/libdesktop/sys/trash.h
    include/libdesktop/sys/volume.h
    include/libdesktop/sys/watch.h
)

# Portable: no system call. Each function it needs from a system is a native in the backend's file below.
set(libdesktop_sys_files_portable
    src/sys/files/files_internal.h
    src/sys/files/common.c
    src/sys/files/known.c
    src/sys/files/listing.c
    src/sys/files/shell.c
    src/sys/files/thumbnail.c
    src/sys/files/transfer.c
    src/sys/files/trash.c
    src/sys/files/volume.c
    src/sys/files/watch.c
)

if(LIBDESKTOP_BACKEND STREQUAL "win")
    set(libdesktop_sys_files_backend
        src/sys/win/files_win.h
        src/sys/win/files_win.c
        src/sys/win/known_win.c
        src/sys/win/shell_win.c
        src/sys/win/thumbnail_win.c
        src/sys/win/trash_win.c
        src/sys/win/volume_win.c
        src/sys/win/watch_win.c
    )
elseif(LIBDESKTOP_BACKEND STREQUAL "linux")
    # The POSIX part is shared with macOS; the Linux part is the freedesktop Trash, the mount table that the drives, the
    # storage and the Trash read, inotify, the XDG folders and the MIME database. Linux has no thumbnail provider in sys.
    set(libdesktop_sys_files_backend
        src/sys/posix/files_posix.c
        src/sys/linux/mount_table.h
        src/sys/linux/mount_table.c
        src/sys/linux/files_linux.h
        src/sys/linux/known_linux.c
        src/sys/linux/shell_linux.c
        src/sys/linux/thumbnail_linux.c
        src/sys/linux/trash_linux.c
        src/sys/linux/volume_linux.c
        src/sys/linux/watch_linux.c
    )
elseif(LIBDESKTOP_BACKEND STREQUAL "macos")
    # The POSIX part is shared with Linux. The Trash and QuickLook's thumbnails have no C interface, so their two files are
    # Objective-C, built with ARC as the other fenced Objective-C files are; the rest is C over FSEvents, IOKit's storage,
    # the Metadata framework's items and getmntinfo.
    enable_language(OBJC)
    set(libdesktop_sys_files_backend
        src/sys/posix/files_posix.c
        src/sys/macos/known_macos.c
        src/sys/macos/shell_macos.c
        src/sys/macos/thumbnail_macos.m
        src/sys/macos/trash_macos.m
        src/sys/macos/volume_macos.c
        src/sys/macos/watch_macos.c
    )
endif()

target_sources(libdesktop-sys PRIVATE
    ${libdesktop_sys_files_headers}
    ${libdesktop_sys_files_portable}
    ${libdesktop_sys_files_backend})

if(LIBDESKTOP_BACKEND STREQUAL "win")
    # WIC for pictures, the property store for shell metadata, and GDI for compound thumbnails.
    target_link_libraries(libdesktop-sys PRIVATE windowscodecs propsys gdi32)
elseif(LIBDESKTOP_BACKEND STREQUAL "macos")
    set_source_files_properties(src/sys/macos/thumbnail_macos.m src/sys/macos/trash_macos.m
                                PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(libdesktop-sys PRIVATE "-framework CoreFoundation" "-framework CoreGraphics"
                          "-framework CoreServices" "-framework Foundation" "-framework ImageIO" "-framework IOKit"
                          "-framework QuickLookThumbnailing")
endif()

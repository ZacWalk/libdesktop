# libdesktop-web: the web client in C17 - requests and responses as data, the asynchronous session, verified downloads
# and the sending of crash reports - over the system's own network: WinHTTP on Windows, libcurl elsewhere. It links
# libdesktop::base and libdesktop::sys and nothing else of libdesktop, and allocates only through the allocators and
# arenas its callers pass. Its headers are in include/libdesktop/web/, its sources in src/web/; cmake/web_tests.cmake
# registers its suite.

set(libdesktop_web_headers
    include/libdesktop/web.h
    include/libdesktop/web/async.h
    include/libdesktop/web/client.h
    include/libdesktop/web/crash.h
    include/libdesktop/web/download.h
)

# What every system shares: the client without its network, the asynchronous session without its transfers, the crash
# sending and the verified download.
set(libdesktop_web_portable_sources
    src/web/web_internal.h
    src/web/web_client.c
    src/web/web_async.c
    src/web/web_crash.c
    src/web/web_digest.h
    src/web/web_digest.c
    src/web/web_download.c
)

# The fenced files: each system's network, connectivity and download checks, chosen here rather than by #if.
if(LIBDESKTOP_BACKEND STREQUAL "win")
    set(libdesktop_web_backend_sources
        src/web/web_winhttp.c
        src/web/web_online_win.c
        src/web/web_download_win.c
    )
else()
    set(libdesktop_web_backend_sources
        src/web/web_libcurl.c
        src/web/web_online_posix.c
        src/web/web_download_posix.c
        src/web/web_cache_root_${LIBDESKTOP_BACKEND}.c
    )
endif()

add_library(libdesktop-web STATIC
    ${libdesktop_web_headers}
    ${libdesktop_web_portable_sources}
    ${libdesktop_web_backend_sources})
add_library(libdesktop::web ALIAS libdesktop-web)

set_target_properties(libdesktop-web PROPERTIES LINKER_LANGUAGE C)
target_include_directories(libdesktop-web PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(libdesktop-web PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/web")
target_link_libraries(libdesktop-web PUBLIC libdesktop::base libdesktop::sys)
dd_c_target(libdesktop-web)

if(LIBDESKTOP_BACKEND STREQUAL "win")
    # WinHTTP for the transfers, WinINet for the system's connected-state answer, and WinTrust and Crypt32 for the
    # Authenticode signature a download is held to.
    target_link_libraries(libdesktop-web PRIVATE winhttp wininet wintrust crypt32)
else()
    # The web client is the system's libcurl: TLS trusts what the system trusts, and the Flatpak runtime ships it. 7.85
    # is where the protocol options take names.
    find_package(CURL 7.85 REQUIRED)
    target_link_libraries(libdesktop-web PRIVATE CURL::libcurl)
endif()

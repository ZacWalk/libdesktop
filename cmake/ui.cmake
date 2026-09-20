# libdesktop-ui: ui, the views layer (docs/ui.md), C17 over base, text and draw. It makes no system call and
# uses the application's view blocks, bindings and window block. Justified tiles and agent sessions can also
# take storage from the caller's allocators, as can results returned in a pack.
# The core is src/ui/core; each family of kinds is files of src/ui/controls, which the globs take as they are written.
# src/ui/ui_internal.h is the kind interface both share.

file(GLOB libdesktop_ui_headers CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/ui.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/ui/*.h")
file(GLOB libdesktop_ui_sources CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/core/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/core/*.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/controls/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/controls/*.c")

add_library(libdesktop-ui STATIC ${libdesktop_ui_headers} ${libdesktop_ui_sources})
add_library(libdesktop::ui ALIAS libdesktop-ui)

set_target_properties(libdesktop-ui PROPERTIES LINKER_LANGUAGE C)
target_include_directories(libdesktop-ui
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/ui")
target_link_libraries(libdesktop-ui PUBLIC libdesktop::base libdesktop::text libdesktop::draw)
dd_c_target(libdesktop-ui)

# Layout, transitions and the charts call libm's floorf, sqrtf and powf; MSVC's C runtime has them without one.
if(NOT MSVC)
    target_link_libraries(libdesktop-ui PRIVATE m)
endif()

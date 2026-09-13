# libdesktop-ui: reusable controls, elements, and the portable frame layer.

set(libdesktop_ui_headers
    include/libdesktop/ui.h
    include/libdesktop/ui/accessibility.h
    include/libdesktop/ui/agent.h
    include/libdesktop/ui/app.h
    include/libdesktop/ui/app_bars.h
    include/libdesktop/ui/audio_spectrum.h
    include/libdesktop/ui/breadcrumbs.h
    include/libdesktop/ui/bubble.h
    include/libdesktop/ui/charts.h
    include/libdesktop/ui/command.h
    include/libdesktop/ui/completion.h
    include/libdesktop/ui/completion_box.h
    include/libdesktop/ui/compose.h
    include/libdesktop/ui/controller.h
    include/libdesktop/ui/controls.h
    include/libdesktop/ui/dialogs.h
    include/libdesktop/ui/edit_model.h
    include/libdesktop/ui/elements.h
    include/libdesktop/ui/events.h
    include/libdesktop/ui/flex.h
    include/libdesktop/ui/frame.h
    include/libdesktop/ui/fwd.h
    include/libdesktop/ui/input_manager.h
    include/libdesktop/ui/list_selection.h
    include/libdesktop/ui/scroller.h
    include/libdesktop/ui/selectable_text.h
    include/libdesktop/ui/style.h
    include/libdesktop/ui/syntax.h
    include/libdesktop/ui/tab_view.h
    include/libdesktop/ui/table_element.h
    include/libdesktop/ui/table_headings.h
    include/libdesktop/ui/text_types.h
    include/libdesktop/ui/media_controls.h
    include/libdesktop/ui/menu.h
    include/libdesktop/ui/menu_bar.h
    include/libdesktop/ui/pane.h
    include/libdesktop/ui/property_tree.h
    include/libdesktop/ui/shell.h
    include/libdesktop/ui/slider_row.h
    include/libdesktop/ui/test_support.h
    include/libdesktop/ui/views.h
    include/libdesktop/ui/text/text_line.h
    include/libdesktop/ui/text/text_buffer.h
    include/libdesktop/ui/text/view_host.h
    include/libdesktop/ui/text/spell.h
    include/libdesktop/ui/text/markdown.h
    include/libdesktop/ui/text/table_layout.h
    include/libdesktop/ui/text/clipboard.h
    include/libdesktop/ui/views/view_theme.h
    include/libdesktop/ui/views/scrollbar.h
    include/libdesktop/ui/scroll_map.h
    include/libdesktop/ui/views/split_element.h
    include/libdesktop/ui/views/view_base.h
    include/libdesktop/ui/views/view_context.h
    include/libdesktop/ui/views/doc_view.h
    include/libdesktop/ui/views/read_only_doc_view.h
    include/libdesktop/ui/views/edit_doc_view.h
    include/libdesktop/ui/views/list_view.h
    include/libdesktop/ui/views/hex_view.h
    include/libdesktop/ui/views/csv_view.h
    include/libdesktop/ui/views/markdown_view.h
    src/ui/agent_internal.h
    src/ui/animation_internal.h
    src/ui/controls_internal.h
    src/ui/dialog.h
    src/ui/file_picker.h
    src/ui/frame_internal.h
    src/ui/modal_dialog.h
    src/ui/question.h
    src/ui/search_dialog.h
    src/ui/text_lines.h
)

add_library(libdesktop-ui STATIC
    ${libdesktop_ui_headers}
    src/ui/accessibility.cpp
    src/ui/agent.cpp
    src/ui/agent_input.cpp
    src/ui/agent_state.cpp
    src/ui/agent_window.cpp
    src/ui/charts.cpp
    src/ui/command.cpp
    src/ui/elements.cpp
    src/ui/scroll_map.cpp
    src/ui/flex.cpp
    src/ui/controls.cpp
    src/ui/input_manager.cpp
    src/ui/tabs.cpp
    src/ui/compose.cpp
    src/ui/edit.cpp
    src/ui/text_lines.cpp
    src/ui/selectable_text.cpp
    src/ui/menu.cpp
    src/ui/bubble.cpp
    src/ui/frame.cpp
    src/ui/frame_input.cpp
    src/ui/frame_popups.cpp
    src/ui/headless_window.cpp
    src/ui/pane.cpp
    src/ui/dialog.cpp
    src/ui/file_picker.cpp
    src/ui/file_picker_model.cpp
    src/ui/modal_dialog.cpp
    src/ui/question.cpp
    src/ui/search_dialog.cpp
    src/ui/ui.cpp
    src/ui/syntax.cpp
    src/ui/menu_bar.cpp
    src/ui/shell.cpp
    src/ui/app_bars.cpp
    src/ui/audio_spectrum.cpp
    src/ui/breadcrumbs.cpp
    src/ui/media_controls.cpp
    src/ui/property_tree.cpp
    src/ui/completion.cpp
    src/ui/completion_list.cpp
    src/ui/completion_box.cpp
    src/ui/text/text_buffer.cpp
    src/ui/text/spell.cpp
    src/ui/text/table_layout.cpp
    src/ui/text/markdown.cpp
    src/ui/text/clipboard.cpp
    src/ui/views/view_theme.cpp
    src/ui/views/scrollbar.cpp
    src/ui/views/view_base.cpp
    src/ui/views/split_element.cpp
    src/ui/views/doc_view.cpp
    src/ui/views/list_view.cpp
    src/ui/views/hex_view.cpp
    src/ui/views/csv_view.cpp
    src/ui/views/markdown_view.cpp
)
add_library(libdesktop::ui ALIAS libdesktop-ui)

target_compile_features(libdesktop-ui PUBLIC cxx_std_23)
target_link_libraries(libdesktop-ui PUBLIC libdesktop::render)
target_include_directories(libdesktop-ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_precompile_headers(libdesktop-ui PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/libdesktop/ui.h")

if(MSVC)
    target_compile_options(libdesktop-ui PRIVATE /bigobj /W4 /sdl)
    libdesktop_enable_msvc_exceptions(libdesktop-ui)
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(libdesktop-ui PRIVATE -Wall -Wno-unknown-pragmas -Wno-multichar)
endif()

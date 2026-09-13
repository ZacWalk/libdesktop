// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Headless tests for scrollbars, splitters, and document-control policies.

#include "libdesktop/ui/compose.h"
#include "libdesktop/ui/views.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"

#include <algorithm>
#include <memory>
#include <string>

using namespace std::literals;

namespace
{
	void should_clamp_splitter_geometry()
	{
		ui::split_element splitter(ui::split_element::orientation::vertical, 0.5);
		const core::recti bounds{0, 0, 200, 100};

		assert_equal(100, splitter.split_pos(bounds), "split position", "splitter geometry");
		assert_equal(true, splitter.hit_test(bounds, {100, 50}), "bar hit", "splitter geometry");
		assert_equal(false, splitter.hit_test(bounds, {10, 50}), "outside bar", "splitter geometry");

		splitter.update_ratio(bounds, {-500, 50});
		assert_equal(true, splitter.ratio() >= ui::split_element::min_ratio, "minimum ratio", "splitter geometry");
		splitter.update_ratio(bounds, {5000, 50});
		assert_equal(true, splitter.ratio() <= ui::split_element::max_ratio, "maximum ratio", "splitter geometry");

		const auto narrow = splitter.bar_width();
		splitter.set_dpi_scale(2.0);
		assert_equal(true, splitter.bar_width() > narrow, "DPI bar width", "splitter geometry");
	}

	void should_keep_scrollbar_thumb_on_track()
	{
		ui::scrollbar bar(ui::scrollbar::orientation::vertical);
		bar.update(100, 100, 0);
		assert_equal(false, bar.can_scroll(), "content fits", "scrollbar geometry");

		bar.update(1000, 100, 0);
		assert_equal(true, bar.can_scroll(), "content scrolls", "scrollbar geometry");
		const auto top = bar.thumb(0, 200);
		assert_equal(0, top.start, "thumb origin", "scrollbar geometry");
		assert_equal(true, top.length > 0, "thumb length", "scrollbar geometry");

		bar.update(100000, 100, 99900);
		const auto bottom = bar.thumb(0, 200);
		assert_equal(true, bottom.start + bottom.length <= 200, "thumb stays on track", "scrollbar geometry");
		assert_equal(true, bottom.length >= bar.thumb_thickness(), "minimum thumb", "scrollbar geometry");
		bar.update(100000, 100, 0);
		assert_equal(true, bar.begin_tracking({199, 4}, {0, 0, 200, 200}), "grab the actual thumb");
		assert_equal(99900, bar.track_to({199, 4 + 200 - bottom.length}, {0, 0, 200, 200}),
		             "dragging the thumb through its travel reaches the exact end");
		bar.update(100000, 100, 99890);
		const auto grab = bar.thumb(0, 200).start + 3;
		assert_equal(true, bar.begin_tracking({199, grab}, {0, 0, 200, 200}), "grab the thumb near the end");
		assert_equal(0, bar.track_to({199, 3}, {0, 0, 200, 200}),
		             "dragging the thumb back to the start brings the first line into view");
	}

	void should_drag_both_splitters_through_the_input_manager()
	{
		using orientation = ui::split_element::orientation;
		const auto browser = ui::text_input("Browser");
		const auto editor = ui::text_input("Document");
		const auto output = ui::text_input("Output");
		const auto inside = std::make_unique<ui::split_element>(editor.get(), output.get(), orientation::vertical, 0.7);
		const auto outside = std::make_unique<ui::split_element>(browser.get(), inside.get(), orientation::vertical,
		                                                         0.2);
		ui::test::fake_window window(*outside, {1200, 500});
		window.click(editor->bounds.center());

		const auto drag = [&](const ui::split_element& split, const int delta)
		{
			const auto start = split.bar_rect(split.bounds).center() + core::pointi{2, 0};
			const auto finish = start + core::pointi{delta, 0};
			assert_equal(true, window.input->cursor(start) == platform::cursor::left_right,
			             "the drawn divider advertises resizing");
			assert_equal(true, window.input->pointer_down({.loc = start}), "the pane divider takes the press");
			assert_equal(true, window.input->pointer_move({.loc = finish}), "it keeps the drag over another pane");
			assert_equal(true, window.input->pointer_up({.loc = finish}), "the divider releases the pointer");
		};

		const auto old_browser = browser->bounds.width();
		drag(*outside, 120);
		assert_equal(old_browser + 120, browser->bounds.width(), "the outside split resizes the browser");
		const auto old_editor = editor->bounds.width();
		const auto old_output = output->bounds.width();
		const auto browser_after = browser->bounds;
		drag(*inside, -100);
		assert_equal(old_editor - 100, editor->bounds.width(), "the inside split resizes the editor");
		assert_equal(old_output + 100, output->bounds.width(), "the output pane gains the same width");
		assert_equal(true, browser->bounds == browser_after, "the inside split does not move the browser split");
		assert_equal(true, window.input->focused() == editor.get(), "both grips leave keyboard focus in the editor");
	}

	struct edit_probe final : ui::edit_doc_view
	{
		using ui::edit_doc_view::edit_doc_view;
		using ui::edit_doc_view::cut_text_to_clipboard;
	};

	struct rows final : ui::list_view
	{
		using ui::list_view::list_view;
		using ui::list_view::_items;

		void add(const int count)
		{
			for (auto i = 0; i < count; ++i)
			{
				auto item = std::make_shared<ui::list_item>();
				item->text = "row " + std::to_string(i);
				_items.push_back(std::move(item));
			}
			layout_list();
		}
	};

	// Diffractor's divider beside a list: one column a scrollbar wide, whose upper half resizes the panes and whose
	// lower half is the list's track, with a blue mark for what is selected however far it is scrolled
	void should_carry_a_lists_scrollbar_in_the_divider()
	{
		using orientation = ui::split_element::orientation;
		const ui::view_theme theme;
		const auto list = std::make_unique<rows>(theme);
		list->add(100);
		const auto editor = ui::text_input("Document");
		const auto split = std::make_unique<ui::split_element>(list.get(), editor.get(), orientation::vertical, 0.3);
		split->bar_scrolls_first(true);
		ui::test::fake_window window(*split, {800, 400});

		const auto bar = split->bar_rect(split->bounds);
		assert_equal(window.measure_context.scroll_width, bar.width(), "the divider is a scrollbar wide");
		assert_equal(bar.right, list->bounds.right, "the list holds the divider as its own column");
		assert_equal(bar.right, editor->bounds.left, "and the next pane starts after it");
		assert_equal(bar.width(), list->scroll_column(), "the list draws its scrollbar in the column");

		const core::pointi upper{bar.center().x, bar.top + bar.height() / 4};
		const core::pointi lower{bar.center().x, bar.bottom - 4};
		assert_equal(true, window.input->cursor(upper) == platform::cursor::left_right, "the upper half resizes");
		assert_equal(true, window.input->cursor(lower) == platform::cursor::up_down, "the lower half scrolls");

		window.click(lower);
		const auto scrolled = list->scroll_offset().y;
		assert_equal(true, scrolled > 0, "a press low on the bare track scrolls the list there");
		window.wheel(upper, 120);
		assert_equal(scrolled - 60, list->scroll_offset().y, "the wheel over the divider scrolls the list");

		list->set_selected(80);
		ui::test::recording_draw_context draw({0, 0, 800, 400});
		window.paint(draw);
		const auto blue = core::color(theme.focus_handle, 1.0f);
		const auto marks = std::ranges::count_if(draw.fills, [&](const auto& fill)
		{
			return fill.color == blue && fill.rect.height() == 2 && fill.rect.left >= bar.left &&
			       fill.rect.right <= bar.right && fill.rect.top >= bar.top + bar.height() / 2;
		});
		assert_equal(1, static_cast<int>(marks), "a blue mark on the track for the selected row");

		const auto width = list->bounds.width();
		const auto offset = list->scroll_offset().y;
		window.input->pointer_down({.loc = upper});
		window.input->pointer_move({.loc = upper + core::pointi{60, 0}});
		window.input->pointer_up({.loc = upper + core::pointi{60, 0}});
		assert_equal(width + 60, list->bounds.width(), "dragging the upper half resizes the list");
		assert_equal(offset, list->scroll_offset().y, "and resizing does not scroll it");

		list->_items.resize(3);
		list->layout_list();
		window.layout();
		const auto fits = split->bar_rect(split->bounds);
		assert_equal(true, window.input->cursor({fits.center().x, fits.bottom - 4}) == platform::cursor::left_right,
		             "when the rows fit, even the lower half resizes");

		const auto search = ui::text_input("Search");
		split->children(search.get(), editor.get());
		assert_equal(0, list->scroll_column(), "a list that is no longer first draws its own scrollbar again");

		// A pane its owner lets go of before the split, even the one carrying the column, is left out of the split.
		auto transient = std::make_unique<rows>(theme);
		transient->add(100);
		split->children(transient.get(), editor.get());
		window.layout();
		assert_equal(true, transient->scroll_column() > 0, "the replacement pane receives the scroll column");
		transient.reset();
		assert_equal(true, split->first() == nullptr && split->second() == editor.get(),
		             "a pane let go of first is left out of the split");
		window.layout();
		window.paint(draw);
		auto walked = 0;
		split->visit_children([&walked](ui::element&) { ++walked; });
		assert_equal(2, walked, "which walks the other pane and its bar alone");
	}

	// A pane holding a list under a header of its own, as a sidebar holds its list under its tabs
	struct under_header final : ui::element
	{
		ui::element& header;
		ui::element& body;
		int header_height;

		under_header(ui::element& header_in, ui::element& body_in, const int height) :
			ui::element(ui::element_options{}), header(header_in), body(body_in), header_height(height)
		{
		}

		void layout(render::measure_context& mc, const core::recti bounds_in) override
		{
			bounds = bounds_in;
			header.layout(mc, {bounds.left, bounds.top, bounds.right, bounds.top + header_height});
			body.layout(mc, {bounds.left, bounds.top + header_height, bounds.right, bounds.bottom});
		}

		void render(render::draw_context& dc, const core::pointi offset) const override
		{
			header.render(dc, offset);
			body.render(dc, offset);
		}

		void visit_children(core::function_ref<void(ui::element&)> visit) const override
		{
			visit(header);
			visit(body);
		}
	};

	// The divider beside a list under a header still runs the split's whole height: beside the header it resizes, as
	// it does down to the list's track, and the track scrolls the list
	void should_carry_a_nested_lists_scrollbar_in_the_divider()
	{
		using orientation = ui::split_element::orientation;
		const ui::view_theme theme;
		const auto tabs = ui::text_input("Tabs");
		const auto list = std::make_unique<rows>(theme);
		list->add(100);
		under_header sidebar(*tabs, *list, 40);
		const auto editor = ui::text_input("Document");
		const auto split = std::make_unique<ui::split_element>(&sidebar, editor.get(), orientation::vertical, 0.3);
		split->bar_scrolls_first(true);
		ui::test::fake_window window(*split, {800, 400});
		assert_equal(0, list->scroll_column(), "a first pane that is no view keeps the plain bar");

		split->scrolled_view(list.get());
		window.layout();
		const auto bar = split->bar_rect(split->bounds);
		assert_equal(true, bar.top == split->bounds.top && bar.bottom == split->bounds.bottom,
		             "the divider runs beside the header and the list");
		assert_equal(bar.width(), list->scroll_column(), "the list draws its scrollbar in the column");
		assert_equal(bar.right, list->bounds.right, "the list reaches the column's edge");
		assert_equal(bar.right, editor->bounds.left, "and the next pane starts after it");
		assert_equal(list->bounds.top + list->scroll_column_track().top, split->resize_rect(split->bounds).bottom,
		             "the handle reaches down to the list's track");

		const core::pointi beside_header{bar.center().x, bar.top + 10};
		const core::pointi lower{bar.center().x, bar.bottom - 4};
		assert_equal(true, window.input->cursor(beside_header) == platform::cursor::left_right,
		             "beside the header it resizes");
		assert_equal(true, window.input->cursor(lower) == platform::cursor::up_down, "the track scrolls");
		window.click(lower);
		assert_equal(true, list->scroll_offset().y > 0, "a press low on the track scrolls the list there");

		const auto width = sidebar.bounds.width();
		window.input->pointer_down({.loc = beside_header});
		window.input->pointer_move({.loc = beside_header + core::pointi{50, 0}});
		window.input->pointer_up({.loc = beside_header + core::pointi{50, 0}});
		assert_equal(width + 50, sidebar.bounds.width(), "dragging beside the header resizes the pane");

		split->scrolled_view(nullptr);
		assert_equal(0, list->scroll_column(), "a list no longer carried draws its own scrollbar again");
	}

	void should_map_document_characters_and_the_focus_line()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		const auto view = std::make_unique<edit_probe>(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		std::string text = "abc\n\t\xc3\xa9 x\n\nz";
		for (auto i = 0; i < 36; ++i) text += "\ntail";
		buffer->set_text(text);
		view->set_buffer(buffer, {});
		view->set_word_wrap(false);
		view->show_minimap(true);
		ui::test::fake_window window(*view, {460, 110});
		ui::test::recording_draw_context draw({0, 0, 460, 110});
		window.paint(draw);

		assert_equal(1_z, draw.textures.size(), "the document overview is drawn in one texture");
		if (draw.textures.empty() || !draw.textures.front().texture->surface) return;
		const auto texture = draw.textures.front().texture;
		const auto map = draw.textures.front().bounds;
		assert_equal(40, map.height(), "one physical pixel row per document line when the lines fit");
		const auto pixel = [&texture](const int x, const int y)
		{
			const auto* const surface = texture->surface.get();
			return reinterpret_cast<const core::color32*>(surface->pixels() + y * surface->stride())[x];
		};
		assert_equal(true, pixel(0, 0) != 0 && pixel(1, 0) != 0 && pixel(2, 0) != 0 && pixel(3, 0) == 0,
		             "each of the three letters takes exactly one pixel");
		assert_equal(true, pixel(3, 1) == 0 && pixel(4, 1) != 0 && pixel(5, 1) == 0 && pixel(6, 1) != 0,
		             "tab stops and spaces are empty and the UTF-8 letter is one pixel");
		assert_equal(true, pixel(0, 2) == 0 && pixel(0, 3) != 0, "an empty line leaves a blank row");

		const auto updates = texture->updates;
		buffer->cursor_pos({0, 13});
		draw.fills.clear();
		window.paint(draw);
		assert_equal(updates, texture->updates, "moving the caret only changes the focus overlay");
		assert_equal(true,
		             std::ranges::any_of(draw.fills,
		                                 [&](const auto& fill)
		{
			return fill.rect.top == map.top + 13 && fill.rect.right == 460 &&
			       fill.color == core::color(theme.focus_handle);
		}),
		             "a blue line shows the new caret row even when it is offscreen");

		(*buffer)[1].update("x");
		view->lines_changed(1, 1);
		window.paint(draw);
		assert_equal(true, pixel(0, 1) != 0 && pixel(4, 1) == 0 && pixel(6, 1) == 0 && pixel(0, 0) != 0,
		             "an edit refreshes the changed row without leaving old pixels");

		window.click({map.left + 2, map.bottom - 1});
		assert_equal(true, view->scroll_offset().y > 0 && buffer->cursor_pos() == ui::text_location{0, 13},
		             "pressing the wide track scrolls without moving the caret");
	}

	void should_bound_the_minimap_to_the_available_pixels()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		const auto view = std::make_unique<edit_probe>(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		std::string text;
		for (auto i = 0; i < 800; ++i) text += " more than one visual row in this narrow editor and map\n";
		buffer->set_text(text);
		view->set_buffer(buffer, {});
		view->show_minimap(true);
		ui::test::fake_window window(*view, {240, 100});
		ui::test::recording_draw_context draw({0, 0, 240, 100});
		window.paint(draw);
		assert_equal(true, view->line_visual_rows(0) > 1, "the map reserves space before the document wraps");
		assert_equal(true, draw.textures.size() == 1 && draw.textures.front().bounds.height() == 100,
		             "a tall, wrapped document maps into the track's physical height");
		window.click({230, 99});
		assert_equal(view->vert_scrollbar().content_size - view->vert_scrollbar().page_size, view->scroll_offset().y,
		             "its last track pixel reaches the end of the document");

		buffer->set_text("one\ntwo\nthree\nfour");
		view->set_buffer(buffer, {});
		view->layout();
		view->recalc_vert_scrollbar();
		window.extent = {250, 35};
		window.layout();
		window.click({240, 16});
		assert_equal(true, view->scroll_offset().y > 0, "a short but overflowing document leaves the thumb travel");
	}

	void should_fit_the_minimap_to_the_text_beside_it()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		const auto view = std::make_unique<edit_probe>(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		std::string text;
		for (auto i = 0; i < 40; ++i) text += std::string(400, 'x') + "\n";
		buffer->set_text(text);
		view->set_buffer(buffer, {});
		view->show_minimap(true);
		ui::test::fake_window window(*view, {1600, 200});
		// The map's columns, as wide as the pane leaves it
		const auto columns_at = [&](const int width)
		{
			window.extent = {width, 200};
			window.layout();
			ui::test::recording_draw_context draw({0, 0, width, 200});
			window.paint(draw);
			return draw.textures.empty() ? 0 : draw.textures.front().bounds.width();
		};

		const auto wide = columns_at(1600);
		assert_equal(104 - 8, wide, "beside a wide pane the map is 104 pixels at 100%, less its margins");
		const auto medium = columns_at(700);
		assert_equal(true, medium < wide, "a narrower pane has a narrower map");
		assert_equal(true, medium >= view->wrap_width(), "still showing every column of the text wrapped beside it");
		const auto narrow = columns_at(300);
		assert_equal(48 - 8, narrow, "never narrower than 48 pixels at 100%");
		assert_equal(narrow, columns_at(240), "however narrow the pane");
		assert_equal(true, columns_at(90) < narrow, "unless that is more than a third of it");
	}

	void should_colour_the_minimap_with_document_syntax()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		auto view = std::make_unique<edit_probe>(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("int a = 1;\n// comment\nsome_words\n*/\nreturn;");
		view->set_buffer(buffer, ui::syntax::for_language(ui::syntax::language::cpp));
		view->set_word_wrap(false);
		view->show_minimap(true);
		ui::test::fake_window window(*view, {460, 160});
		ui::test::recording_draw_context draw({0, 0, 460, 160});
		window.paint(draw);
		assert_equal(1_z, draw.textures.size(), "one minimap texture");
		if (draw.textures.empty() || !draw.textures.front().texture->surface) return;
		const auto texture = draw.textures.front().texture;
		const auto pixel = [&](const int x, const int y)
		{
			const auto& surface = *texture->surface;
			return reinterpret_cast<const core::color32*>(surface.pixels() + y * surface.stride())[x];
		};
		const auto ink = [&](const ui::text_style style)
		{
			return ui::scroll_map::pixel_color(theme.map_color(style));
		};
		assert_equal(ink(ui::text_style::code_keyword), pixel(0, 0), "the keyword uses the editor's keyword colour");
		assert_equal(ink(ui::text_style::code_number), pixel(8, 0), "the number uses the editor's number colour");
		assert_equal(ink(ui::text_style::code_comment), pixel(3, 1), "comments use the editor's comment colour");
		assert_equal(ink(ui::text_style::normal_text), pixel(0, 2), "a name is grey in the overview, as plain text is");

		(*buffer)[1].update("/* comment");
		view->lines_changed(1, 1);
		window.paint(draw);
		assert_equal(ink(ui::text_style::code_comment), pixel(0, 2),
		             "changing the delimiter also recolours an untouched following line");
		assert_equal(ink(ui::text_style::code_control), pixel(0, 4),
		             "the close delimiter restores the original syntax");
	}

	// A line's colours follow from every line above it. Asked for a line far down a document none of whose lines had
	// been coloured - as a jump to a definition near the end of a long file asks - the view began 1000 lines up from a
	// state never read, which reads as inside a block comment, and coloured the rest of the file as one
	void should_colour_a_line_far_down_as_the_lines_above_leave_it()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		const auto view = std::make_unique<edit_probe>(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		std::string text = "int first = 1;\n/* a comment\nthat closes */\n";
		for (auto i = 0; i < 2500; ++i) text += "int value = 2;\n";
		text += "/* a comment left open\n";
		for (auto i = 0; i < 1500; ++i) text += "still inside;\n";
		buffer->set_text(text);
		view->set_buffer(buffer, ui::syntax::for_language(ui::syntax::language::cpp));
		const auto opened = 3 + 2500;
		const auto comment_at = [&](const int line)
		{
			const auto line_text = std::string((*buffer)[line].view());
			std::vector<ui::text_block> blocks(ui::syntax::blocks_for_line(line_text.size()));
			auto count = 0;
			view->highlight_line(view->highlight_cookie(line - 1), line_text, blocks, count);
			return count > 0 && blocks.front().style == ui::text_style::code_comment;
		};

		assert_equal(false, comment_at(2400), "code far down a document coloured nowhere yet is code");
		(*buffer)[0].update("int first = 3;");
		view->lines_changed(0, 0);
		assert_equal(false, comment_at(2450), "and still code once an edit at the top makes every line read again");
		assert_equal(true, comment_at(opened + 1400), "while a comment opened 1400 lines up still colours a line");
	}

	void should_copy_from_a_read_only_document()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		ui::test::fake_clipboard clipboard;
		ui::read_only_doc_view view(host, theme, ui::view_context::none(), clipboard);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("first line\nsecond line");
		view.set_buffer(buffer, {});
		view.select_all_text();

		assert_equal(true, view.can_copy_text(), "copy enabled", "read-only document");
		assert_equal(false, view.can_cut_text(), "cut disabled", "read-only document");
		assert_equal(true, view.copy_text_to_clipboard(), "copy result", "read-only document");
		assert_equal_strict("first line\r\nsecond line", clipboard.clipboard, "clipboard text", "read-only document");
		assert_equal(false, view.can_paste_text(), "paste disabled", "read-only document");
	}

	void should_not_cut_when_the_clipboard_refuses()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		ui::test::fake_clipboard clipboard;
		edit_probe view(host, theme, ui::view_context::none(), clipboard);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text("keep me");
		view.set_buffer(buffer, {});
		view.select_all_text();

		clipboard.writable = false;
		assert_equal(false, view.cut_text_to_clipboard(), "refused cut", "editable document");
		assert_equal_strict("keep me", buffer->str(), "text after refused cut", "editable document");
		assert_equal(true, buffer->has_selection(), "selection after refused cut", "editable document");

		clipboard.writable = true;
		assert_equal(true, view.cut_text_to_clipboard(), "accepted cut", "editable document");
		assert_equal_strict("", buffer->str(), "text after accepted cut", "editable document");
		assert_equal_strict("keep me", clipboard.clipboard, "cut clipboard", "editable document");
	}

	void should_scroll_horizontally_on_trackpad_wheel()
	{
		ui::scroll_viewport vp;
		vp.view_extent = {200, 100};
		vp.content_extent = {800, 600};
		vp.clamp();

		assert_equal(true, vp.handle_wheel({.delta = 60, .axis = platform::wheel_axis::horizontal}),
		             "scroll_viewport handles horizontal trackpad swipe");
		assert_equal(60, vp.offset.x, "horizontal offset moved");
		assert_equal(0, vp.offset.y, "vertical offset unchanged on horizontal swipe");

		struct dummy_view final : ui::view_base
		{
			explicit dummy_view(const ui::view_theme& theme) : view_base(theme)
			{
				_view_extent = {200, 100};
				_content_extent = {800, 600};
				clamp_scroll_offset();
			}
		};

		const ui::view_theme theme;
		dummy_view view(theme);
		assert_equal(true, view.send_event(ui::wheel_event{{.delta = 40, .axis = platform::wheel_axis::horizontal}}),
		             "view_base handles horizontal wheel directly");
		assert_equal(40, view.scroll_offset().x, "view_base scrolled horizontally");
		assert_equal(0, view.scroll_offset().y, "view_base did not scroll vertically");
	}

	void should_scroll_three_lines_a_wheel_detent()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		const auto view = std::make_unique<edit_probe>(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		std::string text = "first";
		for (auto i = 0; i < 400; ++i) text += "\nline";
		buffer->set_text(text);
		view->set_buffer(buffer, {});
		view->set_word_wrap(false);
		ui::test::fake_window window(*view, {300, 200});
		const auto line = view->font_extent().cy;

		assert_equal(true, view->send_event(ui::wheel_event{{.delta = -120}}), "a detent down is handled");
		assert_equal(3 * line, view->scroll_offset().y, "a detent scrolls three lines");
		for (auto i = 0; i < 4; ++i) (void)view->send_event(ui::wheel_event{{.delta = -30}});
		assert_equal(6 * line, view->scroll_offset().y, "a touchpad's quarter detents add up to a detent");
		(void)view->send_event(ui::wheel_event{{.delta = 120}});
		assert_equal(3 * line, view->scroll_offset().y, "a detent up scrolls back three lines");
	}

	void should_drag_split_scroll_control_without_losing_capture()
	{
		int split_pos = 200;
		int committed = 0;
		int scroll_y = 0;
		int wheel_events = 0;
		ui::split_scroll_control bar({
			.read_position = [&] { return split_pos; },
			.apply_position = [&](const int pos, bool) { split_pos = pos; },
			.on_commit = [&] { ++committed; },
			.apply_scroll = [&](const int y) { scroll_y = y; },
			.on_wheel =
				[&](const platform::wheel_event&)
		{
			++wheel_events;
			return true;
		},
		});
		ui::test::fake_window window(bar, {12, 200});
		bar.bounds = {200, 0, 212, 200};
		bar.sync_scroll({180, 1000}, {0, 0, 180, 200}, 0);

		assert_equal(100, bar.handle_bounds().bottom, "upper half is the resize handle while scrollable");
		assert_equal(100, bar.scroll_bar().scroll_bounds().top, "lower half is the scrollbar while scrollable");
		assert_equal(true, bar.cursor_at({206, 40}) == platform::cursor::left_right, "resize cursor over upper half");
		assert_equal(true, bar.cursor_at({206, 150}) == platform::cursor::up_down, "scroll cursor over lower half");

		// Dragging splitter in upper half works across wide horizontal movement and commits on release.
		window.input->pointer_down({.loc = {206, 40}, .button = platform::pointer_button::left});
		assert_equal(true, bar.tracking_split(), "press on upper half starts splitter drag");
		window.input->pointer_move({.loc = {310, 150}});
		assert_equal(310, split_pos, "drag continues even when pointer moves far outside the bar");
		window.input->pointer_up({.loc = {310, 150}, .button = platform::pointer_button::left});
		assert_equal(false, bar.tracking_split(), "release ends splitter drag");
		assert_equal(1, committed, "commit callback fires once on release");

		// Capture loss cancels an active drag and restores the starting split position.
		window.input->pointer_down({.loc = {206, 40}, .button = platform::pointer_button::left});
		window.input->pointer_move({.loc = {260, 40}});
		assert_equal(260, split_pos, "second drag updates split position");
		window.input->cancel_capture();
		assert_equal(false, bar.tracking_split(), "capture loss clears splitter drag");
		assert_equal(310, split_pos, "capture loss restores starting split position");

		// Lower half scrolls the adjacent pane, and wheel anywhere on the column forwards to the pane.
		window.input->pointer_down({.loc = {206, 190}, .button = platform::pointer_button::left});
		assert_equal(true, bar.tracking_scroll(), "press on lower half starts scroll drag");
		assert_equal(true, scroll_y > 0, "pressing lower track jumps scroll offset");
		window.input->pointer_up({.loc = {206, 190}, .button = platform::pointer_button::left});
		assert_equal(false, bar.tracking_scroll(), "release ends scroll drag");
		assert_equal(true, window.input->wheel({.loc = {206, 40}, .delta = -120}),
		             "wheel over upper half forwards to the scrolled pane");
		assert_equal(1, wheel_events, "wheel callback ran");
	}
}

void register_ui_view_tests(test_registry& tests)
{
	tests.add("Should clamp splitter geometry"s, should_clamp_splitter_geometry);
	tests.add("Should drag both splitters through the input manager"s,
	          should_drag_both_splitters_through_the_input_manager);
	tests.add("Should keep scrollbar thumbs on track"s, should_keep_scrollbar_thumb_on_track);
	tests.add("Should carry a list's scrollbar in the divider"s, should_carry_a_lists_scrollbar_in_the_divider);
	tests.add("Should carry a nested list's scrollbar in the divider"s,
	          should_carry_a_nested_lists_scrollbar_in_the_divider);
	tests.add("Should map document characters and the focus line"s, should_map_document_characters_and_the_focus_line);
	tests.add("Should bound the minimap to the available pixels"s, should_bound_the_minimap_to_the_available_pixels);
	tests.add("Should fit the minimap to the text beside it"s, should_fit_the_minimap_to_the_text_beside_it);
	tests.add("Should colour the minimap with document syntax"s, should_colour_the_minimap_with_document_syntax);
	tests.add("Should colour a line far down as the lines above leave it"s,
	          should_colour_a_line_far_down_as_the_lines_above_leave_it);
	tests.add("Should copy from a read-only document"s, should_copy_from_a_read_only_document);
	tests.add("Should preserve text when cut is refused"s, should_not_cut_when_the_clipboard_refuses);
	tests.add("Should scroll horizontally on trackpad wheel"s, should_scroll_horizontally_on_trackpad_wheel);
	tests.add("Should scroll three lines a wheel detent"s, should_scroll_three_lines_a_wheel_detent);
	tests.add("Should drag split_scroll_control without losing capture"s,
	          should_drag_split_scroll_control_without_losing_capture);
}

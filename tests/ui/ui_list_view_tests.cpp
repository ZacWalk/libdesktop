// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Regression tests for list, hexadecimal, and CSV view controls, and the selection rules lists share

#include "libdesktop/ui/views/list_view.h"
#include "libdesktop/ui/views/hex_view.h"
#include "libdesktop/ui/views/csv_view.h"
#include "libdesktop/ui/list_selection.h"
#include "libdesktop/ui/text/text_buffer.h"
#include "libdesktop/ui/test_support.h"
#include "test.h"
#include "controls_internal.h"

#include <algorithm>
#include <format>
#include <memory>
#include <string>
#include <vector>

namespace
{

	struct list_probe : ui::list_view
	{
		using ui::list_view::list_view;
		using ui::list_view::_header_height;
		using ui::list_view::_items;
		using ui::list_view::draw_item;

		void add(const std::string_view text, const bool group = false, const int depth = 0)
		{
			auto item = std::make_shared<ui::list_item>();
			item->text = text;
			item->is_group = group;
			item->depth = depth;
			_items.push_back(std::move(item));
		}
	};

	void size_list(ui::list_view& view, const core::sizei extent = {300, 200})
	{
		view.bounds = {0, 0, extent.cx, extent.cy};
		ui::test::fake_measure_context measure;
		view.send_event(ui::placed_event{&measure});
		view.layout_list();
	}

	std::shared_ptr<ui::text_buffer> show_document(ui::read_only_doc_view& view, ui::test::recording_view_host& host,
	                                               std::string_view text, core::sizei extent = {480, 320})
	{
		auto buffer = std::make_shared<ui::text_buffer>(host);
		buffer->set_text(text);
		view.set_buffer(buffer, {});
		view.bounds = {0, 0, extent.cx, extent.cy};
		ui::test::fake_measure_context measure;
		view.send_event(ui::placed_event{&measure});
		view.layout();
		return buffer;
	}

	void should_layout_and_hit_test_rows()
	{
		const ui::view_theme theme;
		list_probe view(theme);
		for (int i = 0; i < 40; ++i) view.add(std::format("row {}", i));
		size_list(view);

		const auto first = view._items.front()->bounds;
		const auto second = view._items[1]->bounds;
		assert_equal(first.bottom, second.top, "rows touch");
		assert_equal(true, first.height() > 0, "rows have height");
		assert_equal(true, view.can_scroll(), "long list scrolls");
		assert_equal(true, view.selection_from_point({10, first.top + 1}) == view._items.front(), "first row hit");
		assert_equal(true, view.selection_from_point({10, second.top + 1}) == view._items[1], "second row hit");
		assert_equal(true, view.selection_from_point({10, -50}) == nullptr, "above rows misses");
		assert_equal(true, view.selection_from_point({10, 100000}) == nullptr, "below rows misses");

		list_probe empty(theme);
		assert_equal(true, empty.selection_from_point({0, 0}) == nullptr, "empty list misses");
	}

	void should_select_navigate_and_copy_rows()
	{
		const ui::view_theme theme;
		list_probe view(theme);
		for (int i = 0; i < 6; ++i) view.add(std::format("row {}", i));
		size_list(view);

		view.set_selected(1);
		assert_equal(1, view.selected_index(), "selected index");
		assert_equal(true, view.is_selected(1), "selected row");
		assert_equal(false, view.is_selected(2), "unselected row");
		assert_equal_strict("row 1", view.selected_rows_text(), "selected row text");

		view.navigate_next(true);
		assert_equal(2, view.selected_index(), "down navigation");
		view.navigate_next(true, false, true);
		view.navigate_next(true, false, true);
		assert_equal(4, view.selected_index(), "extended navigation end");
		assert_equal(true, view.is_selected(2), "extended first");
		assert_equal(true, view.is_selected(3), "extended middle");
		assert_equal(true, view.is_selected(4), "extended last");
		assert_equal(false, view.is_selected(1), "old anchor excluded");
		assert_equal_strict("row 2\r\nrow 3\r\nrow 4", view.selected_rows_text(), "range text");

		view.navigate_next(false);
		assert_equal_strict("row 3", view.selected_rows_text(), "navigation collapses range");
		const auto keep = view.selected_item();
		view._items.insert(view._items.begin(), std::make_shared<ui::list_item>());
		assert_equal(4, view.selected_index(), "selection index is revalidated");
		assert_equal(true, view.selected_item() == keep, "selection identity survives rebuild");

		view.set_selected(static_cast<int>(view._items.size()) - 1);
		view.navigate_next(true);
		assert_equal(static_cast<int>(view._items.size()) - 1, view.selected_index(), "end does not wrap");
		view.set_selected(0);
		view.navigate_next(false);
		assert_equal(0, view.selected_index(), "start does not wrap");
	}

	void should_paint_rows_and_clip_text()
	{
		const ui::view_theme theme;
		list_probe view(theme);
		view.add("a folder", true);
		view.add("a file", false, 1);
		size_list(view);
		view.set_selected(1);

		ui::test::fake_draw_context draw({0, 0, 300, 200});
		view.paint(draw, true);
		assert_equal(true, draw.drawn_text().contains("a folder"), "group is painted");
		assert_equal(true, draw.drawn_text().contains("a file"), "row is painted");

		bool saw_group_color = false;
		for (const auto& text : draw.texts)
			if (text.text == "a folder" && text.color == core::color(theme.group_text)) saw_group_color = true;
		assert_equal(true, saw_group_color, "group colour");

		bool saw_selection = false;
		for (const auto& fill : draw.fills)
			if (fill.color == core::color(theme.handle) || fill.color == core::color(theme.focus_handle))
				saw_selection = true;
		assert_equal(true, saw_selection, "selection fill");

		int folder_x = 0;
		int file_x = 0;
		for (const auto& text : draw.texts)
		{
			if (text.text == "a folder") folder_x = text.x;
			if (text.text == "a file") file_x = text.x;
		}
		assert_equal(true, file_x > folder_x, "indent is visible");

		list_probe clipped(theme);
		clipped.add("a name far longer than the column it has to live in");
		size_list(clipped, {200, 200});
		draw.reset();
		clipped.paint(draw, false);
		assert_equal(true, draw.drawn_text().contains("..."), "long row ellipsizes");
		assert_equal(true, !draw.drawn_text().contains("live in"), "ellipsis clips suffix");

		list_probe hits(theme);
		hits.add("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa needle bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
		hits._items.front()->prefix = "42: ";
		hits._items.front()->match_start = 31;
		hits._items.front()->match_length = 6;
		size_list(hits, {200, 200});
		draw.reset();
		hits.paint(draw, false);
		bool saw_match = false;
		bool saw_prefix = false;
		for (const auto& text : draw.texts)
		{
			if (text.text == "needle") saw_match = true;
			if (text.text == "42: " && text.color == core::color(theme.dim_text)) saw_prefix = true;
		}
		assert_equal(true, saw_match, "match remains visible");
		assert_equal(true, saw_prefix, "prefix is dimmed");
	}

	// A row's trailing cells sit in columns at its end, each lined up with the same place in the rows around it, and
	// give way, the first of them first, where the row's text would keep too little room
	void should_line_up_trailing_cells()
	{
		const ui::view_theme theme;
		list_probe view(theme);
		const auto green = core::rgba(0, 200, 0);
		view.add("a file");
		view.add("another file", false, 1);
		view._items[0]->trailing = {{"+12", green}, {"-3", core::rgba(200, 0, 0)}, {"M"}};
		view._items[1]->trailing = {{"+1", green}, {"-100", core::rgba(200, 0, 0)}, {"A"}};
		size_list(view, {400, 200});
		ui::test::fake_draw_context draw({0, 0, 400, 200});
		view.paint(draw, false);
		const auto drawn = [&](const std::string_view text)
		{
			const auto found = std::ranges::find_if(draw.texts, [&](const auto& t) { return t.text == text; });
			return found == draw.texts.end() ? core::recti{} : found->clip;
		};
		assert_equal(drawn("M").right, drawn("A").right, "the last cells line up at the rows' end");
		const auto row_end = drawn("A").right;
		assert_equal(drawn("-3").right, drawn("-100").right, "as do the ones before them, right-aligned");
		assert_equal(drawn("+12").right, drawn("+1").right, "column by column");
		assert_equal(true, drawn("-100").left > drawn("+12").right, "each column as wide as its widest cell");
		assert_equal(true, drawn("a file").right < drawn("+12").left, "and the text ends before them");
		const auto plus = std::ranges::find_if(draw.texts, [](const auto& t) { return t.text == "+12"; });
		assert_equal(true, plus != draw.texts.end() && plus->color == core::color(green), "a cell has its colour");

		draw.reset();
		size_list(view, {100, 200});
		view.paint(draw, false);
		assert_equal(true, drawn("+12").is_empty() && drawn("-3").is_empty(),
		             "a narrow row gives up the columns furthest from its end");
		assert_equal(false, drawn("M").is_empty(), "and keeps the last");

		// A column no row fills takes no room: the cells before it end where the row does
		view._items[0]->trailing = {{"+12", green}, {"-3", core::rgba(200, 0, 0)}, {}};
		view._items[1]->trailing = {{"+1", green}, {"-100", core::rgba(200, 0, 0)}, {}};
		draw.reset();
		size_list(view, {400, 200});
		view.paint(draw, false);
		assert_equal(row_end, drawn("-100").right, "an empty last column leaves the one before it at the row's end");
	}

	// A value too wide for its column ends in an ellipsis rather than being cut off mid-letter; one that fits is whole.
	void should_end_a_cell_too_wide_for_its_column_in_an_ellipsis()
	{
		const ui::view_theme theme;
		list_probe view(theme);
		view.set_columns({{"Name", 50, false}, {"Path", 50, false}});
		auto item = std::make_shared<ui::list_item>();
		item->cells = {ui::list_cell{"short"}, ui::list_cell{"C:\\Program Files\\Some Application\\Folder\\a.dll"}};
		view._items.push_back(item);
		size_list(view, {300, 200});

		ui::test::fake_draw_context draw({0, 0, 400, 200});
		view.paint(draw, false);
		auto whole = false;
		auto ended = false;
		for (const auto& text : draw.texts)
		{
			whole = whole || text.text == "short";
			ended = ended || (text.text.starts_with("C:\\Program") && text.text.ends_with("\xE2\x80\xA6"));
		}
		assert_equal(true, whole, "a value that fits is drawn whole");
		assert_equal(true, ended, "one too wide ends in an ellipsis");
	}

	void should_sort_columns_and_draw_cells()
	{
		struct sorting_probe : list_probe
		{
			using list_probe::list_probe;
			int sorted_column = -1;
			bool sorted_ascending = false;
			int sort_calls = 0;
			void on_sort_changed(const int column, const bool ascending) override
			{
				sorted_column = column;
				sorted_ascending = ascending;
				++sort_calls;
			}
		};

		const ui::view_theme theme;
		sorting_probe view(theme);
		view.set_columns({{"Sym", 37, false}, {"Price", 35, true}, {"Chg%", 28, true}});
		auto a = std::make_shared<ui::list_item>();
		a->cells = {ui::list_cell{"AAPL"}, ui::list_cell{"182.40"}, ui::list_cell{"+1.2%", theme.match_highlight}};
		view._items.push_back(a);
		auto b = std::make_shared<ui::list_item>();
		b->cells = {ui::list_cell{"MSFT"}, ui::list_cell{"410.15"}, ui::list_cell{"-0.4%", theme.dim_text}};
		view._items.push_back(b);
		size_list(view, {300, 200});

		assert_equal(true, view._header_height > 0, "column header exists");
		const auto rects = view.column_rects(300);
		assert_equal(3u, static_cast<unsigned>(rects.size()), "column count");
		assert_equal(0, rects[0].left, "first column begins at zero");
		assert_equal(rects[0].right, rects[1].left, "columns are adjacent");
		assert_equal(rects[1].right, rects[2].left, "columns remain adjacent");
		assert_equal(300, rects[2].right, "columns cover the list width");
		assert_equal(true, rects[0].width() > rects[2].width(), "weights affect widths");
		assert_equal(0, view.column_at({5, 2}), "first header hit");
		assert_equal(2, view.column_at({rects[2].left + 5, 2}), "last header hit");
		assert_equal(-1, view.column_at({5, view._header_height + 10}), "row is not header");

		assert_equal(-1, view.sort_column(), "initially unsorted");
		view.send_event(ui::pointer_down_event{{.loc = {rects[1].left + 5, 2}}});
		assert_equal(1, view.sort_calls, "sort callback");
		assert_equal(1, view.sorted_column, "sorted column");
		assert_equal(true, view.sorted_ascending, "default ascending");
		view.send_event(ui::pointer_down_event{{.loc = {rects[1].left + 5, 2}}});
		assert_equal(false, view.sort_ascending(), "second click reverses");
		view.send_event(ui::pointer_down_event{{.loc = {rects[2].left + 5, 2}}});
		assert_equal(2, view.sorted_column, "new column selected");
		assert_equal(true, view.sorted_ascending, "new column restarts default");

		ui::test::fake_draw_context draw({0, 0, 400, 200});
		view.set_sort(2, false);
		view.paint(draw, false);
		assert_equal(true, draw.drawn_text().contains("Sym"), "header text");
		assert_equal(true, draw.drawn_text().contains("AAPL"), "first cell");
		assert_equal(true, draw.drawn_text().contains("182.40"), "second cell");
		assert_equal(true, draw.drawn_text().contains("+1.2%"), "third cell");
		bool sorted_marked = false;
		for (const auto& text : draw.texts)
			if (text.text.contains("Chg% ▼")) sorted_marked = true;
		assert_equal(true, sorted_marked, "sort marker");
		bool coloured = false;
		for (const auto& text : draw.texts)
			if (text.text == "+1.2%" && text.color == core::color(theme.match_highlight)) coloured = true;
		assert_equal(true, coloured, "cell colour");
		view.set_selected(0);
		assert_equal_strict("AAPL\t182.40\t+1.2%", view.selected_rows_text(), "cell copy format");

		sorting_probe numeric(theme);
		numeric.set_columns({{"Sym", 40, false, true}, {"Price", 30, true, false}});
		size_list(numeric);
		const auto numeric_rects = numeric.column_rects(300);
		numeric.send_event(ui::pointer_down_event{{.loc = {numeric_rects[1].left + 5, 2}}});
		assert_equal(false, numeric.sorted_ascending, "numeric default descending");
	}

	void should_copy_rows_with_control_and_context()
	{
		struct clipboard_list : list_probe
		{
			using list_probe::list_probe;
			mutable std::string board;
			bool set_clipboard(const std::string_view text) const override
			{
				board = text;
				return true;
			}
		};

		const ui::view_theme theme;
		clipboard_list view(theme);
		for (int i = 0; i < 4; ++i) view.add(std::format("row {}", i));
		size_list(view);
		view.set_selected(1);
		const auto primary = platform::key_state::primary_only();
		auto primary_shift = primary;
		primary_shift.shift = true;
		view.send_event(ui::key_event{platform::key::c, primary});
		assert_equal_strict("row 1", view.board, "control copy");
		view.board.clear();
		view.navigate_next(true, false, true);
		view.send_event(ui::key_event{platform::key::c, primary});
		assert_equal_strict("row 1\r\nrow 2", view.board, "range copy");
		view.board.clear();
		view.send_event(ui::key_event{platform::key::c, primary_shift});
		assert_equal_strict("", view.board, "shift copy is not swallowed");

		view.set_selected(0);
		auto commands = view.default_popup_menu();
		assert_equal(1u, static_cast<unsigned>(commands.size()), "copy command count");
		assert_equal_strict("&Copy", commands[0]->text, "copy command label");
		assert_equal(true, commands[0]->enable, "copy command enabled");
		view.set_selected(-1);
		commands = view.default_popup_menu();
		assert_equal(false, commands[0]->enable, "copy command disabled");

		view.set_selected(0);
		const auto row_y = [&](const int row)
		{
			return view._items[row]->bounds.top + 1;
		};
		(void)view.context_commands({10, row_y(3)});
		assert_equal(3, view.selected_index(), "context click changes selection");
		view.set_selected(1);
		view.navigate_next(true, false, true);
		view.navigate_next(true, false, true);
		(void)view.context_commands({10, row_y(2)});
		assert_equal_strict("row 1\r\nrow 2\r\nrow 3", view.selected_rows_text(), "context preserves range");
		(void)view.context_commands({10, row_y(3)});
		assert_equal_strict("row 1\r\nrow 2\r\nrow 3", view.selected_rows_text(), "context inside range preserves it");
	}

	void should_draw_csv_and_hex_views()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		ui::csv_view csv(host, theme);
		const auto buffer = show_document(csv, host, "name,qty,note\nwidget,12,the long one\nbolt,3,short");
		assert_equal(3u, static_cast<unsigned>(csv.table().col_widths.size()), "CSV column count");
		assert_equal(6, csv.table().col_widths[0], "CSV first width");
		assert_equal(39, csv.table().col_widths[2], "CSV last column fills the viewport");
		ui::test::fake_draw_context draw({0, 0, 480, 320});
		csv.paint(draw, false);
		assert_equal(true, draw.drawn_text().contains("name"), "CSV header");
		assert_equal(true, draw.drawn_text().contains("widget"), "CSV row");
		assert_equal(true, draw.drawn_text().contains("the long one"), "CSV long cell");
		assert_equal(true, draw.drawn_text().contains("------"), "CSV separator");
		assert_equal(3u, static_cast<unsigned>(buffer->size()), "CSV line count");
		assert_equal(true, csv.text_at({0, 0}).y >= 0, "CSV hit line");
		assert_equal(0, csv.text_at({0, 100}).x, "CSV left hit");
		assert_equal(true, csv.text_at({470, 100}).x > 0, "CSV right hit");
		assert_equal(true, csv.allows_drag_selection(), "CSV selection enabled");
		csv.set_selection({0, 1, 0, 2});
		assert_equal_strict("widget,12,the long one\r\n", csv.select_text(), "CSV copies source rows");

		ui::test::fake_draw_context quote_draw({0, 0, 480, 320});
		show_document(csv, host, "a,b\n\"x,y\",caf\xC3\xA9");
		assert_equal(4, csv.table().sizing.natural_widths()[1], "CSV counts UTF-8 codepoints");
		csv.paint(quote_draw, false);
		assert_equal(true, quote_draw.drawn_text().find("x,y") != std::string::npos, "CSV keeps quoted comma");
		for (const auto& text : quote_draw.texts)
			assert_equal(true, text.text.empty() || (static_cast<unsigned char>(text.text.front()) & 0xc0u) != 0x80u,
			             "CSV does not split UTF-8");
		show_document(csv, host, "a,b\n\"say \"\"hi\"\"\",z");
		quote_draw.reset();
		csv.paint(quote_draw, false);
		assert_equal(true, quote_draw.drawn_text().contains("say \"hi\""), "CSV unescapes quotes");
		assert_equal(true, !quote_draw.drawn_text().contains("\"\""), "CSV draws quote once");

		ui::hex_view hex(host, theme);
		show_document(hex, host, std::string("0123456789ABCDEF") + "\n" + std::string("AB\x01"));
		ui::test::fake_draw_context hex_draw({0, 0, 640, 320});
		hex.paint(hex_draw, false);
		const auto hex_text = hex_draw.drawn_text();
		assert_equal(true, hex_text.contains("00000000"), "hex first offset");
		assert_equal(true, hex_text.contains("00000010"), "hex second offset");
		assert_equal(true, hex_text.contains("30 31 32 33"), "hex values");
		assert_equal(true, hex_text.contains("0123456789ABCDEF"), "hex ASCII");
		assert_equal(true, hex_text.contains("41 42 01"), "hex control value");
		assert_equal(true, hex_text.contains("AB."), "hex control rendering");
		assert_equal(true, !hex_text.contains('\x01'), "hex hides control byte");

		// Narrower than its columns, it scrolls them sideways rather than cutting the bytes as text off.
		show_document(hex, host, std::string("0123456789ABCDEF"), {240, 200});
		assert_equal(true, hex.horiz_scrollbar().can_scroll(), "a narrow hex view scrolls sideways");
		const auto first_x = [&hex]
		{
			ui::test::fake_draw_context narrow({0, 0, 240, 200});
			hex.paint(narrow, false);
			for (const auto& text : narrow.texts)
				if (text.text.starts_with("00000000")) return text.x;
			return -1;
		};
		const auto before = first_x();
		(void)hex.send_event(ui::wheel_event{{.loc = {100, 100}, .delta = -120, .keys = {.shift = true}}});
		assert_equal(true, first_x() < before, "and Shift with the wheel moves its columns along");
	}

	// A view lays its rows out from its own corner, so placed anywhere in a tree it must be moved there to
	// draw, and its own coordinates must start at that corner for the pointer and invalidation.
	void should_draw_a_view_where_the_tree_places_it()
	{
		const ui::view_theme theme;
		list_probe view(theme);
		view.add("first row");
		view.bounds = {100, 50, 400, 250};
		ui::test::fake_measure_context measure;
		view.send_event(ui::placed_event{&measure});
		view.layout_list();

		ui::test::fake_draw_context draw({0, 0, 640, 480});
		view.render(draw, {});
		const auto row = std::find_if(draw.texts.begin(), draw.texts.end(),
		                              [](const auto& text) { return text.text == "first row"; });
		assert_equal(true, row != draw.texts.end(), "the row is drawn");
		if (row == draw.texts.end()) return;
		assert_equal(true, row->x >= 100 && row->x < 400, "the row is drawn within the view horizontally");
		assert_equal(true, row->y >= 50 && row->y < 250, "the row is drawn within the view vertically");
		assert_equal(true, view.origin() == core::pointi{100, 50}, "its coordinates start at its corner");
		assert_equal(true, view.frame_bounds() == core::recti{100, 50, 400, 250}, "it sits at its bounds");

		const auto button = ui::detail::make_button(icon_index{}, "OK", {}, [] {}, false);
		button->bounds = {100, 50, 180, 80};
		button->render(draw, {10, 20});
		assert_equal(true, button->origin() == core::pointi{10, 20}, "a control draws in its bounds' coordinates");
		assert_equal(true, button->frame_bounds() == core::recti{110, 70, 190, 100}, "and sits at them, moved");
	}
}

namespace
{
	void should_resize_list_columns_without_sorting()
	{
		const ui::view_theme theme;
		auto view = std::make_unique<list_probe>(theme);
		ui::test::fake_control_host host;
		auto input = std::make_unique<ui::input_manager>(host);
		view->found(*input, {}, true);
		view->set_columns({{"Name", 1}, {"Value", 1}, {"Other", 1}});
		auto row = std::make_shared<ui::list_item>();
		row->cells = {{"alpha"}, {"123"}, {"x"}};
		view->_items.push_back(row);
		view->layout(host.measure_context, {0, 0, 480, 200});
		const auto before = view->column_rects(480);
		const core::pointi divider{before[0].right, 4};
		view->send_event(ui::pointer_down_event{{.loc = divider}});
		assert_equal(true, host.captured, "list divider captures the pointer");
		view->send_event(ui::pointer_move_event{{.loc = {divider.x + 40, 1000}, .captured = true}});
		assert_equal(before[0].width() + 40, view->column_rects(480)[0].width(),
		             "list drag resizes outside its header");
		assert_equal(-1, view->sort_column(), "divider drag never sorts rows");
		view->send_event(ui::key_event{platform::key::escape, {}});
		assert_equal(false, host.captured, "Escape releases pointer capture");
		assert_equal(before[0].width(), view->column_rects(480)[0].width(), "Escape restores list columns");
		view->send_event(ui::pointer_up_event{{.loc = {divider.x + 40, 4}}});
		assert_equal(before[0].width(), view->column_rects(480)[0].width(), "cancelled release does not resize");
		view->send_event(ui::double_click_event{{.loc = divider}});
		assert_equal(5 * 8 + theme.padding_x * 2, view->column_rects(480)[0].width(), "list fit measures its cells");
		view->set_selected(0);
		assert_equal_strict("alpha\t123\tx", view->selected_rows_text(), "column resizing preserves row copy");
		// Its window gone, the view measures with the context its layout is given.
		input.reset();
		ui::test::fake_measure_context scaled;
		scaled.scale_factor = 2.0;
		view->send_event(ui::placed_event{&scaled});
		assert_equal((5 * 8 + theme.padding_x * 2) * 2, view->column_rects(480)[0].width(),
		             "user-sized list columns follow the layout context's DPI without a frame");
	}

	void should_resize_csv_table_columns()
	{
		ui::test::recording_view_host host;
		const ui::view_theme theme;
		ui::csv_view view(host, theme);
		auto buffer = std::make_shared<ui::text_buffer>(host);
		const auto source = "Name,Value\nalpha,longer value";
		buffer->set_text(source);
		view.set_buffer(buffer, {});
		ui::test::fake_measure_context mc;
		static_cast<ui::control&>(view).layout(mc, {0, 0, 480, 320});
		const auto width = view.table().col_widths[0];
		const auto x = (2 + width + 3) * view.font_extent().cx;
		const auto y = view.font_extent().cy / 2;
		assert_equal(true, view.cursor_at({x, y}) == platform::cursor::left_right, "CSV header divider");
		view.send_event(ui::pointer_down_event{{.loc = {x, y}}});
		view.send_event(ui::pointer_move_event{{.loc = {x + 24, y}, .captured = true}});
		view.send_event(ui::pointer_up_event{{.loc = {x + 24, y}}});
		assert_equal(width + 3, view.table().col_widths[0], "CSV resize follows the pointer");
		assert_equal(false, buffer->has_selection(), "divider does not select a record");
		assert_equal_strict(source, buffer->str(), "CSV source survives resizing");
		view.send_event(ui::double_click_event{{.loc = {x + 24, y}}});
		assert_equal(width, view.table().col_widths[0], "CSV divider fits content");
		view.send_event(ui::pointer_down_event{{.loc = {x, y}}});
		view.send_event(ui::pointer_move_event{{.loc = {x - 10000, y}, .captured = true}});
		assert_equal(1, view.table().col_widths[0], "CSV column keeps one character");
		view.send_event(ui::key_event{platform::key::escape, {}});
		assert_equal(width, view.table().col_widths[0], "CSV Escape restores width");
		view.send_event(ui::pointer_down_event{{.loc = {x, y}}});
		view.send_event(ui::pointer_move_event{{.loc = {x + 16, y}, .captured = true}});
		view.send_event(ui::focus_event{false, false});
		assert_equal(width, view.table().col_widths[0], "focus loss cancels a captured CSV divider");
	}

	void should_scroll_list_prelude_off_the_top()
	{
		struct prelude_list final : ui::list_view
		{
			using ui::list_view::_items;
			int prelude_h = 80;
			int drawn = 0;
			core::recti last_drawn;
			core::pointi last_click{-1, -1};

			explicit prelude_list(const ui::view_theme& t) : ui::list_view(t) {}
			int calc_prelude_height(int) const override { return prelude_h; }
			void draw_prelude(render::draw_context&, const core::recti& r) const override
			{
				const_cast<prelude_list*>(this)->drawn += 1;
				const_cast<prelude_list*>(this)->last_drawn = r;
			}
			bool on_prelude_pointer_down(core::pointi pt, const ui::pointer_down_event&) override
			{
				last_click = pt;
				return true;
			}
		};

		const ui::view_theme theme;
		prelude_list view(theme);
		for (int i = 0; i < 30; ++i)
		{
			auto item = std::make_shared<ui::list_item>();
			item->text = "row " + std::to_string(i);
			view._items.push_back(std::move(item));
		}
		ui::test::fake_measure_context mc;
		view.layout(mc, {0, 0, 240, 200});
		assert_equal(80, view.prelude_height(), "prelude reserves height above row 0");
		assert_equal(true, view._items[0]->bounds.top >= 80, "row 0 starts below prelude");

		ui::test::fake_draw_context dc({0, 0, 240, 200});
		view.paint(dc, false);
		assert_equal(1, view.drawn, "prelude draws at top scroll");
		assert_equal(0, view.last_drawn.top, "prelude top sits at 0 before scrolling");

		// Clicking inside the prelude dispatches to prelude hooks without selecting a row.
		view.send_event(ui::pointer_down_event{{.loc = {40, 30}}});
		view.send_event(ui::pointer_up_event{{.loc = {40, 30}}});
		assert_equal(40, view.last_click.x, "prelude click x");
		assert_equal(30, view.last_click.y, "prelude click y");
		assert_equal(-1, view.selected_index(), "prelude click does not select list row");

		// Scrolling past the prelude scrolls it completely off the top.
		view.scroll_to(120);
		view.drawn = 0;
		view.paint(dc, false);
		assert_equal(0, view.drawn, "scrolled-off prelude is skipped during paint");
	}

	// Every list selects by one set of rules: a click selects one alone, Ctrl toggles one, Shift takes the range
	// from the anchor and Ctrl with Shift adds it; the keys move the cursor alike, Ctrl moving it alone. A sort keeps
	// what is selected, since entries are named by key, and a range follows the order shown.
	void should_select_a_list_by_the_common_rules()
	{
		ui::list_selection<int> selection;
		std::vector<int> order{10, 11, 12, 13, 14};
		const auto selected = [&]
		{
			std::string result;
			for (const auto key : selection.selected_in(order)) result += std::format("{},", key);
			return result;
		};

		selection.click(11, false, false, order);
		assert_equal_strict("11,", selected(), "a click selects one alone");
		selection.click(13, false, true, order);
		assert_equal_strict("11,12,13,", selected(), "Shift takes the range from the anchor");
		selection.click(10, false, true, order);
		assert_equal_strict("10,11,", selected(), "a second Shift click takes another range from the same anchor");
		selection.click(13, true, false, order);
		assert_equal_strict("10,11,13,", selected(), "Ctrl adds one");
		selection.click(14, true, true, order);
		assert_equal_strict("10,11,13,14,", selected(), "and Ctrl with Shift adds the range from where Ctrl left it");
		selection.click(11, true, false, order);
		assert_equal_strict("10,13,14,", selected(), "Ctrl takes a selected one away");
		assert_equal(11, *selection.cursor(), "the cursor follows each click");

		selection.move_to(12, false, false, order);
		assert_equal_strict("12,", selected(), "the keys select what the cursor reaches");
		selection.move_to(14, false, true, order);
		assert_equal_strict("12,13,14,", selected(), "and Shift extends from the anchor");
		selection.move_to(10, true, false, order);
		assert_equal_strict("12,13,14,", selected(), "Ctrl moves the cursor alone");
		selection.toggle_cursor();
		assert_equal_strict("10,12,13,14,", selected(), "and Ctrl+Space toggles where it is");

		std::ranges::reverse(order);
		selection.click(12, false, false, order);
		selection.click(10, false, true, order);
		assert_equal_strict("12,11,10,", selected(), "a range follows the order the list shows");

		order = {12, 13};
		selection.retain(order);
		assert_equal_strict("12,", selected(), "what the list no longer shows is let go");
		assert_equal(false, selection.cursor().has_value(), "the cursor with it");
		selection.select_all(order);
		assert_equal_strict("12,13,", selected(), "select all takes what the list shows");

		using choice = ui::list_selection<int>::choice;
		order = {10, 11, 12, 13, 14};
		const std::vector<int> band{11, 12};
		selection.choose(band, choice::replace);
		assert_equal_strict("11,12,", selected(), "entries taken together become the selection");
		assert_equal(11, *selection.cursor(), "the cursor going to the first of them");
		selection.choose(std::vector<int>{12, 14}, choice::toggle);
		assert_equal_strict("11,14,", selected(), "or each goes in or out of it");
		selection.choose(band, choice::add);
		assert_equal_strict("11,12,14,", selected(), "or they join it");
		selection.choose({}, choice::replace);
		assert_equal_strict("11,12,14,", selected(), "and taking none changes nothing");
		selection.rename(12, 20);
		order = {10, 11, 20, 13, 14};
		assert_equal_strict("11,20,14,", selected(), "an entry known by a new key stays selected");

		selection.clear();
		assert_equal(true, selection.empty() && !selection.anchor(), "and clear lets everything go");
	}

	// The keys move a cursor along a list alike wherever it is: a step for the arrows that run along it, a page for
	// Page Up and Page Down, the ends for Home and End, and from no entry the first; other keys move nothing.
	void should_step_a_list_cursor_by_the_common_keys()
	{
		using key = platform::key;
		assert_equal(0, ui::step_list_cursor(-1, 10, key::down, 4, false), "from no entry the keys start at the first");
		assert_equal(9, ui::step_list_cursor(-1, 10, key::end, 4, false), "and End at the last");
		assert_equal(3, ui::step_list_cursor(2, 10, key::down, 4, false), "Down steps down a column");
		assert_equal(-1, ui::step_list_cursor(2, 10, key::right, 4, false), "where Right does nothing");
		assert_equal(1, ui::step_list_cursor(2, 10, key::left, 4, true), "Left steps back along a row");
		assert_equal(6, ui::step_list_cursor(2, 10, key::page_down, 4, true), "Page Down goes a page on");
		assert_equal(0, ui::step_list_cursor(2, 10, key::page_up, 4, true), "and Page Up no further than the first");
		assert_equal(9, ui::step_list_cursor(9, 10, key::down, 4, false), "nor Down past the last");
		assert_equal(0, ui::step_list_cursor(5, 10, key::home, 4, false), "Home goes to the first");
		assert_equal(-1, ui::step_list_cursor(5, 0, key::home, 4, false), "and an empty list has nowhere to go");
	}

	// A press becomes a drag the same few pixels out whichever way it goes, and a drag held near an end carries the
	// list along at one pace: from when the clock starts, faster the deeper into the zone, half the list's length a
	// second at the very end and past it, the part of a pixel a slow step falls short by carried to the next.
	void should_drag_and_carry_a_list_at_one_pace()
	{
		const core::pointi press{100, 100};
		assert_equal(false, ui::is_drag(press, {103, 97}), "a shaky click stays a click");
		assert_equal(true, ui::is_drag(press, {104, 100}), "a few pixels across is a drag");
		assert_equal(true, ui::is_drag(press, {100, 96}), "and as far up");

		// A list 800 pixels long at 100% scale: a zone 48 pixels deep at each end, 400 pixels a second at the very end.
		assert_equal(48, ui::edge_scroll::zone(800, 1.0), "the zone at each end");
		assert_equal(25, ui::edge_scroll::zone(100, 2.0), "but no more than a quarter of a short list");

		ui::edge_scroll carry;
		assert_equal(0, carry.step(800, 0, 800, 1.0, 1000), "the first step in a zone starts the clock");
		assert_equal(40, carry.step(800, 0, 800, 1.0, 1100), "a tenth of a second at the very end carries 40 pixels");
		assert_equal(40, carry.step(900, 0, 800, 1.0, 1200), "as it does past the end");
		assert_equal(20, carry.step(776, 0, 800, 1.0, 1300), "half as far into the zone, half as fast");
		assert_equal(100, carry.step(800, 0, 800, 1.0, 60000), "a stall carries no more than a quarter second's worth");
		assert_equal(0, carry.step(400, 0, 800, 1.0, 60100), "out of the zones nothing moves");
		assert_equal(0, carry.step(0, 0, 800, 1.0, 60200), "and the clock starts again in a zone rather than leaping");
		assert_equal(-40, carry.step(0, 0, 800, 1.0, 60300), "the zone at the start carries back");

		carry.reset();
		int64_t now = 0;
		auto travelled = carry.step(753, 0, 800, 1.0, now);
		for (auto i = 0; i < 7; ++i) travelled += carry.step(753, 0, 800, 1.0, now += 100);
		assert_equal(5, travelled, "the part of a pixel each slow step falls short by is carried to the next");
	}
}

void register_ui_list_view_tests(test_registry& tests)
{
	tests.add(std::string("Should drag and carry a list at one pace"), should_drag_and_carry_a_list_at_one_pace);
	tests.add(std::string("Should step a list cursor by the common keys"),
	          should_step_a_list_cursor_by_the_common_keys);
	tests.add(std::string("Should select a list by the common rules"), should_select_a_list_by_the_common_rules);
	tests.add(std::string("Should resize list columns without sorting"), should_resize_list_columns_without_sorting);
	tests.add(std::string("Should resize CSV table columns"), should_resize_csv_table_columns);
	tests.add(std::string("Should lay out and hit-test list rows"), should_layout_and_hit_test_rows);
	tests.add(std::string("Should select, navigate, and copy list rows"), should_select_navigate_and_copy_rows);
	tests.add(std::string("Should paint and clip list rows"), should_paint_rows_and_clip_text);
	tests.add(std::string("Should line up trailing cells"), should_line_up_trailing_cells);
	tests.add(std::string("Should sort and draw list columns"), should_sort_columns_and_draw_cells);
	tests.add(std::string("Should end a cell too wide for its column in an ellipsis"),
	          should_end_a_cell_too_wide_for_its_column_in_an_ellipsis);
	tests.add(std::string("Should copy list rows with control and context"), should_copy_rows_with_control_and_context);
	tests.add(std::string("Should draw CSV and hex views"), should_draw_csv_and_hex_views);
	tests.add(std::string("Should draw a view where the tree places it"), should_draw_a_view_where_the_tree_places_it);
	tests.add(std::string("Should scroll list prelude off the top"), should_scroll_list_prelude_off_the_top);
}

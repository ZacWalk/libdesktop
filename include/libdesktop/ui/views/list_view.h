// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A virtualised, selectable list control with optional weighted columns.

#pragma once

#include "libdesktop/ui/views/view_base.h"
#include "libdesktop/ui/views/view_context.h"
#include "libdesktop/ui/views/view_theme.h"
#include "libdesktop/ui/text/clipboard.h"
#include "libdesktop/ui/text/table_layout.h"
#include "libdesktop/ui/command.h"

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ui
{
	// One column of a list with columns. Widths are shares rather than pixels so a
	// resized control keeps the same proportions.
	struct list_column
	{
		std::string title;
		int weight = 1;
		bool right_align = false;
		bool default_ascending = true;
	};

	// One cell of a row. Most cells use the row colour; exceptional cells can carry
	// their own colour (for example a positive or negative change).
	struct list_cell
	{
		std::string text;
		core::color32 color = 0;
		bool has_color = false;

		list_cell() = default;
		list_cell(std::string t) : text(std::move(t)) {}
		list_cell(std::string t, const core::color32 c) : text(std::move(t)), color(c), has_color(true) {}
	};

	struct list_item
	{
		core::recti bounds;
		std::string text;
		std::string prefix;
		std::vector<list_cell> cells;
		// Cells at the row's right end, after its text, each in a column as wide as the widest of its place among
		// the rows on show, so the rows' cells line up; the first given up where the text would keep less than a
		// quarter of the row
		std::vector<list_cell> trailing;
		int depth = 0;
		bool is_group = false;
		bool expanded = false;
		int match_start = -1;
		int match_length = 0;
		std::shared_ptr<void> data;

		template <typename T> [[nodiscard]] std::shared_ptr<T> as() const { return std::static_pointer_cast<T>(data); }

		[[nodiscard]] bool has_match() const { return match_start >= 0 && match_length > 0; }
	};

	using list_item_ptr = std::shared_ptr<list_item>;

	class list_view : public view_base
	{
	protected:
		// The application's policy and the clipboard, which outlive the view
		view_context& _context;
		text_clipboard& _clipboard;

		std::vector<list_item_ptr> _items;
		list_item_ptr _selected_item;
		list_item_ptr _hover_item;
		bool _focused = false;
		mutable int _selected_index = -1;
		int _anchor_index = -1;
		core::sizei _font_extent = {10, 10};
		mutable render::font_face _list_face = render::font_face::dialog;
		mutable bool _list_face_valid = false;
		int _header_height = 0;
		int _prelude_height = 0;
		bool _prelude_tracking = false;
		bool _prelude_hover = false;
		std::vector<list_column> _columns;
		mutable table_layout::columns _column_layout;
		table_layout::resize_gesture _column_drag;
		double _column_scale = 1.0;
		int _sort_column = -1;
		bool _sort_ascending = true;

		bool _scroll_tracking = false;
		// The widths of the trailing cells' columns among the rows on show, worked out as they are painted
		mutable std::vector<int> _trailing_widths;

		[[nodiscard]] int scrollbar_reserve() const;
		[[nodiscard]] core::recti scrollbar_rect() const;
		// Over the scrollbar the list draws: its thin bar, or its column
		[[nodiscard]] bool on_own_scrollbar(core::pointi point) const;
		void measure_trailing(render::draw_context& dc, render::font_face font) const;
		// Draws the trailing cells that fit at the row's right end, and answers where the row's text has to end
		int draw_trailing(render::draw_context& dc, const list_item& item, const core::recti& row,
		                  render::font_face font, core::color32 bg, int text_left) const;
		[[nodiscard]] core::color text_color(core::color32 value) const;
		[[nodiscard]] render::font_face list_font() const;
		void update_scrollbar();
		void draw_expand_icon(render::draw_context& dc, int cx, int cy, bool expanded) const;
		void draw_cells(render::draw_context& dc, const list_item& item, const core::recti& bounds,
		                render::font_face font, core::color32 bg) const;
		[[nodiscard]] int centered_row_text_top(const core::recti& bounds) const;
		[[nodiscard]] int first_visible_item() const;
		void extend_selection_to(const list_item_ptr& item);
		void draw_matched_text(render::draw_context& dc, const list_item& item, const core::recti& content_rect,
		                       render::font_face font, core::color32 bg) const;
		void draw_plain_text(render::draw_context& dc, const list_item& item, const core::recti& content_rect,
		                     render::font_face font, core::color32 bg) const;

		// These hooks are application policy, not list mechanics.
		virtual void draw_header(render::draw_context& dc, const core::recti& header_rect) const;
		// Optional visual section placed above row 0 that scrolls off the top with the list.
		[[nodiscard]] virtual int calc_prelude_height(int width) const;
		virtual void draw_prelude(render::draw_context& dc, const core::recti& prelude_rect) const;
		virtual bool on_prelude_pointer_down(core::pointi pt, const pointer_down_event& e);
		virtual bool on_prelude_pointer_move(core::pointi pt, const pointer_move_event& e);
		virtual bool on_prelude_pointer_up(core::pointi pt, const pointer_up_event& e);
		virtual void on_prelude_pointer_leave();
		virtual bool on_prelude_wheel(core::pointi pt, const wheel_event& e);
		virtual void on_sort_changed(int column, bool ascending);
		virtual void on_item_selected(const list_item_ptr& item, bool activated);
		virtual void on_item_activated();
		virtual void zoom(int delta);
		[[nodiscard]] virtual core::color32 item_text_color(const list_item& item) const;

	public:
		explicit list_view(const view_theme& theme, view_context& context = view_context::none(),
		                   text_clipboard& clipboard = text_clipboard::system());
		// The theme outlives the view, so a temporary one is refused.
		template <class... Rest> explicit list_view(const view_theme&&, Rest&&...) = delete;
		~list_view() override;

		[[nodiscard]] list_item_ptr selected_item() const { return _selected_item; }
		void set_columns(std::vector<list_column> columns);
		[[nodiscard]] const std::vector<list_column>& columns() const { return _columns; }
		[[nodiscard]] int sort_column() const { return _sort_column; }
		[[nodiscard]] bool sort_ascending() const { return _sort_ascending; }
		void set_sort(int column, bool ascending);
		[[nodiscard]] int column_at(core::pointi point) const;
		[[nodiscard]] std::vector<core::recti> column_rects(int width) const;
		[[nodiscard]] int column_divider_at(core::pointi point) const;
		void resize_column(int column, int width);
		void fit_column(int column);

		[[nodiscard]] int selected_index() const;
		[[nodiscard]] std::pair<int, int> selected_range() const;
		[[nodiscard]] bool is_selected(int index) const;
		void set_selected(int index);
		[[nodiscard]] bool can_copy_rows() const { return _selected_item != nullptr; }
		[[nodiscard]] virtual std::string row_text(const list_item& item) const;
		[[nodiscard]] std::string selected_rows_text() const;
		bool copy_rows() const;
		virtual bool set_clipboard(std::string_view text) const;
		[[nodiscard]] virtual std::vector<command_ptr> default_popup_menu();

		void navigate_next(bool forward, bool skip_groups = false, bool extend = false);
		[[nodiscard]] int scroll_y() const { return _scroll_offset.y; }
		[[nodiscard]] int prelude_height() const noexcept { return _prelude_height; }
		[[nodiscard]] bool can_scroll() const;
		void scroll_to(int offset);
		void ensure_visible(const list_item_ptr& item);
		[[nodiscard]] list_item_ptr selection_from_point(core::pointi point) const;
		void select_list_item(const list_item_ptr& item, bool activated = true);

		void scroll_column(int width) override;
		using view_base::scroll_column;
		void scroll_vertically_to(int position) override;
		// The selected rows' centres
		void scroll_marks(std::vector<int>& centres) const override;

		// The list is a control: layout and painting are called by the element tree,
		// while input and lifecycle events arrive through on_event.
		core::sizei measure_content(render::measure_context& mc, int width_limit) const override;
		void paint(render::draw_context& dc, bool focused) const override;
		bool on_event(const control_event& e) override;
		std::vector<command_ptr> context_commands(core::pointi loc) override;
		platform::cursor cursor_at(core::pointi loc) const override;

		// Kept public for owners that rebuild rows outside the element tree.
		void layout_list(render::measure_context& mc);
		void layout_list();


	protected:
		bool cancel_column_drag();
		void draw_item(render::draw_context& dc, const list_item_ptr& item, const core::recti& bounds, bool selected,
		               bool hovered) const;
	};
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A two-pane flex-tree element with a draggable splitter bar, which can be the first pane's scrollbar.

#pragma once

#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/elements.h"

namespace ui
{
	class view_theme;
	class view_base;

	class split_element final : public elements
	{
	public:
		enum class orientation
		{
			vertical,
			horizontal,
		};

		static constexpr int base_bar_width = 5;
		static constexpr double min_ratio = 0.05;
		static constexpr double max_ratio = 0.95;
		static constexpr int min_pane_size = 24;

		// The panes are borrowed from what owns them, which may let either go first, and the bar drawn in theme's
		// handle colours, or the standard ones.
		split_element(element* first, element* second, orientation orient = orientation::vertical,
		              double initial_ratio = 0.5);
		split_element(element* first, element* second, orientation orient, double initial_ratio,
		              const view_theme& theme);
		split_element(element* first, element* second, orientation orient, double initial_ratio,
		              const view_theme&& theme) = delete;
		explicit split_element(orientation orient, double initial_ratio = 0.5);
		~split_element() override;

		split_element(const split_element&) = delete;
		split_element& operator=(const split_element&) = delete;

		[[nodiscard]] int bar_width() const noexcept;
		void set_dpi_scale(double scale) noexcept;

		// The bar is the first pane's scrollbar, as Diffractor's divider beside a list is: a column a scrollbar wide
		// at the pane's right edge, which the pane - a view_base - draws as its scroll_column. While the pane scrolls,
		// the column's upper half resizes the panes and the track in its lower half scrolls the pane; while it does
		// not, the whole column resizes them; and the wheel anywhere on it scrolls the pane. A first pane that is no
		// view, unless it names the view it holds through scrolled_view, or a horizontal split, keeps the plain bar.
		void bar_scrolls_first(bool scrolls);
		[[nodiscard]] bool bar_scrolls_first() const noexcept { return _scroll_bar; }
		// The view the column scrolls where the first pane is not that view but holds it against its right edge and
		// bottom, under a header of its own, as a sidebar holds its list under its tabs: the column runs the split's
		// whole height, the handle reaching down beside the header to the view's track, and the first pane draws the
		// column's background beside its header. Borrowed from what owns it; null, the default, for the first pane.
		void scrolled_view(view_base* view);
		[[nodiscard]] view_base* scrolled_view() const noexcept { return _scrolled.get(); }
		// Where a press resizes the panes: the whole bar, or a scrolling pane's column down to its track.
		[[nodiscard]] core::recti resize_rect(core::recti bounds) const noexcept;

		[[nodiscard]] int split_pos(core::recti bounds) const noexcept;
		[[nodiscard]] core::recti bar_rect(core::recti bounds) const noexcept;
		[[nodiscard]] bool hit_test(core::recti bounds, core::pointi point) const noexcept;
		void update_ratio(core::recti bounds, core::pointi point) noexcept;
		bool begin_tracking(core::recti bounds, core::pointi point) noexcept;
		bool track_to(core::recti bounds, core::pointi point) noexcept;
		void end_tracking() noexcept;
		bool update_hover(core::recti bounds, core::pointi point) noexcept;
		void clear_hover() noexcept;

		[[nodiscard]] core::color32 color() const noexcept;
		[[nodiscard]] platform::cursor cursor() const noexcept;
		void draw(render::draw_context& dc, core::recti bounds_in) const;

		[[nodiscard]] double ratio() const noexcept { return _ratio; }
		void ratio(double value) noexcept;
		[[nodiscard]] orientation split_orientation() const noexcept { return _orient; }
		[[nodiscard]] element* first() const noexcept { return _first.get(); }
		[[nodiscard]] element* second() const noexcept { return _second.get(); }
		void children(element* first, element* second);

		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;
		void visit_children(core::function_ref<void(element&)> visit) const override;

	private:
		class split_grip;

		// The view the bar is the scrollbar column of: the first pane, or the view it holds
		[[nodiscard]] view_base* carried() const noexcept;
		[[nodiscard]] int column_width() const noexcept;

		orientation _orient = orientation::vertical;
		double _ratio = 0.5;
		bool _tracking = false;
		bool _hover = false;
		bool _scroll_bar = false;
		double _dpi_scale = 1.0;
		// A scrollbar's width at the scale last laid out, which the column takes
		int _scroll_width = 0;

		// The panes remain ordinary elements owned elsewhere, so controls beneath either side are still found by the
		// frame's normal tree walk and may be swapped; one its owner lets go of is left out.
		platform::borrowed<element> _first;
		platform::borrowed<element> _second;
		std::unique_ptr<split_grip> _grip;
		const view_theme& _theme;
		// The view the first pane holds that the column scrolls, null for the first pane itself
		platform::borrowed<view_base> _scrolled;
		// The pane last given the column, which gives it back when it stops being carried
		platform::borrowed<view_base> _columned;
		void release_columned() noexcept;
	};

	// A single vertical column control combining Diffractor's splitter handle (upper half, or full column when not
	// scrollable) with ui::scroller (lower half when scrollable). Hosted as a ui::control inside any frame_host so
	// input_manager owns pointer capture across sibling panes and window boundaries without losing drag focus.
	class split_scroll_control final : public control
	{
	public:
		struct events
		{
			std::function<int()> read_position;
			std::function<void(int position, bool tracking)> apply_position;
			std::function<void()> on_commit;
			std::function<void(int scroll_y)> apply_scroll;
			std::function<bool(const platform::wheel_event&)> on_wheel;
		};

		explicit split_scroll_control(events e);

		// Syncs the column's scrollbar geometry and marks from the adjacent pane's current content and viewport.
		void sync_scroll(core::sizei content_extent, core::recti client_bounds, int offset_y,
		                 std::vector<int> mark_centres = {}, core::color32 mark_color = 0);

		[[nodiscard]] const scroller& scroll_bar() const noexcept { return _scroller; }
		[[nodiscard]] core::recti handle_bounds() const noexcept { return _handle_bounds; }
		[[nodiscard]] bool tracking_split() const noexcept { return _tracking_split; }
		[[nodiscard]] bool tracking_scroll() const noexcept { return _tracking_scroll; }
		bool cancel_drag();

		bool can_focus() const override { return false; }
		platform::cursor cursor_at(core::pointi loc) const override;
		core::sizei measure_content(render::measure_context& mc, int width_limit) const override;
		void paint(render::draw_context& dc, bool focused) const override;
		bool on_event(const control_event& e) override;

	private:
		void update_scroll_drag(int y);

		events _events;
		scroller _scroller;
		core::recti _handle_bounds;
		bool _hover_handle = false;
		bool _tracking_split = false;
		bool _tracking_scroll = false;
		int _start_split = 0;
		int _split_grab = 0;
		int _start_scroll = 0;
		int _scroll_grab = 0;
	};
}

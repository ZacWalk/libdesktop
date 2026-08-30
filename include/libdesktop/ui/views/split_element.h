// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A two-pane flex-tree element with a draggable splitter bar, which can be the first pane's scrollbar.

#pragma once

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

		split_element(element_ptr first, element_ptr second, orientation orient = orientation::vertical,
		              double initial_ratio = 0.5, const view_theme* theme = nullptr);
		split_element(orientation orient, double initial_ratio = 0.5, element_ptr first = {}, element_ptr second = {},
		              const view_theme* theme = nullptr);
		split_element(element_ptr first, element_ptr second, orientation orient, double initial_ratio,
		              const view_theme& theme);
		split_element(orientation orient, double initial_ratio, element_ptr first, element_ptr second,
		              const view_theme& theme);
		split_element(orientation orient, double initial_ratio, const view_theme& theme);
		~split_element() override;

		split_element(const split_element&) = delete;
		split_element& operator=(const split_element&) = delete;

		[[nodiscard]] int bar_width() const noexcept;
		void set_dpi_scale(double scale) noexcept;

		// The bar is the first pane's scrollbar, as Diffractor's divider beside a list is: a column a scrollbar wide
		// at the pane's right edge, which the pane - a view_base - draws as its scroll_column. While the pane scrolls,
		// the column's upper half resizes the panes and the track in its lower half scrolls the pane; while it does
		// not, the whole column resizes them; and the wheel anywhere on it scrolls the pane. A first pane that is no
		// view, or a horizontal split, keeps the plain bar.
		void bar_scrolls_first(bool scrolls);
		[[nodiscard]] bool bar_scrolls_first() const noexcept { return _scroll_bar; }
		// Where a press resizes the panes: the whole bar, or the upper half of a scrolling pane's column.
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
		[[nodiscard]] const element_ptr& first() const noexcept { return _first; }
		[[nodiscard]] const element_ptr& second() const noexcept { return _second; }
		void children(element_ptr first, element_ptr second) noexcept;

		core::sizei measure(render::measure_context& mc, int width_limit) const override;
		void layout(render::measure_context& mc, core::recti bounds_in) override;
		void render(render::draw_context& dc, core::pointi element_offset) const override;

	private:
		class split_grip;

		// The first pane, while the bar is its scrollbar column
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

		// The panes remain ordinary elements, so controls beneath either side are
		// still found by the frame's normal tree walk.
		element_ptr _first;
		element_ptr _second;
		std::shared_ptr<split_grip> _grip;
		const view_theme* _theme = nullptr;
		// The pane last given the column, which gives it back when it stops being first
		view_base* _columned = nullptr;
	};
}

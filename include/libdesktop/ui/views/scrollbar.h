// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The pixel scrollbar used by portable text views and split controls.

#pragma once

#include "libdesktop/ui.h"

#include <algorithm>

namespace ui
{
	class view_theme;

	// A view-local scrollbar.  It owns only geometry and interaction state; its owner
	// supplies the client rectangle and applies the position through scroll_offset().
	class scrollbar
	{
	public:
		enum class orientation
		{
			vertical,
			horizontal,
		};

		orientation orient = orientation::vertical;
		int content_size = 0;
		int page_size = 0;
		int position = 0;

		bool hover = false;
		bool tracking = false;
		bool hover_tracking = false;
		int tracking_start_mouse = 0;
		int tracking_start_pos = 0;

		static constexpr int base_thumb_thickness = 12;
		static constexpr int base_edge_margin = 4;
		static constexpr int base_hover_track_width = 26;
		static constexpr int base_hit_margin = 32;
		// The narrowest a bar along a window's edge may be: the window's resize border takes the outer 9 pixels at
		// 100% scale before any view hears the pointer, and the bar keeps the rest
		static constexpr int base_min_edge_width = 28;

		double dpi_scale = 1.0;

		constexpr scrollbar() noexcept = default;
		constexpr explicit scrollbar(const orientation o) noexcept : orient(o) {}

		[[nodiscard]] int thumb_thickness() const noexcept
		{
			return static_cast<int>(base_thumb_thickness * dpi_scale);
		}

		[[nodiscard]] int edge_margin() const noexcept { return static_cast<int>(base_edge_margin * dpi_scale); }

		[[nodiscard]] int hover_track_width() const noexcept
		{
			return static_cast<int>(base_hover_track_width * dpi_scale);
		}

		[[nodiscard]] int hit_margin() const noexcept { return static_cast<int>(base_hit_margin * dpi_scale); }

		[[nodiscard]] int min_edge_width() const noexcept { return static_cast<int>(base_min_edge_width * dpi_scale); }

		void set_dpi_scale(double scale) noexcept { dpi_scale = scale; }

		[[nodiscard]] bool can_scroll() const noexcept { return content_size > page_size && page_size > 0; }

		void update(const int content, const int page, const int at) noexcept
		{
			content_size = content;
			page_size = page;
			position = at;
		}

		struct thumb_span
		{
			int start = 0;
			int length = 0;
		};

		// The minimum thumb length must be included before the position is mapped: otherwise
		// the last page can put the thumb beyond the end of a short track.
		[[nodiscard]] thumb_span thumb(int track_start, int track_extent) const noexcept
		{
			if (!can_scroll() || track_extent <= 0) return {track_start, 0};

			const auto length = std::min(track_extent, std::max(core::mul_div(page_size, track_extent, content_size),
			                                                    thumb_thickness()));
			const auto travel = track_extent - length;
			const auto maximum = content_size - page_size;
			return {track_start + core::mul_div(std::clamp(position, 0, maximum), travel, maximum), length};
		}

		[[nodiscard]] int position_for_thumb(int thumb_origin, int track_start, int track_extent) const noexcept;

		[[nodiscard]] core::recti thumb_bounds(core::recti client) const noexcept
		{
			if (orient == orientation::vertical)
			{
				const auto span = thumb(client.top, client.height());
				return {client.right - thumb_thickness() - edge_margin(), span.start, client.right - edge_margin(),
				        span.start + span.length};
			}

			const auto span = thumb(client.left, client.width());
			return {span.start, client.bottom - thumb_thickness() - edge_margin(), span.start + span.length,
			        client.bottom - edge_margin()};
		}

		[[nodiscard]] bool hit_test(core::pointi point, core::recti client) const noexcept
		{
			if (!can_scroll() || point.x < client.left || point.x >= client.right || point.y < client.top ||
			    point.y >= client.bottom)
				return false;
			return orient == orientation::vertical ? point.x >= client.right - hit_margin()
			                                       : point.y >= client.bottom - hit_margin();
		}

		bool begin_tracking(core::pointi point, core::recti client) noexcept;
		int track_to(core::pointi point, core::recti client) const noexcept;
		void end_tracking() noexcept { tracking = false; }
		bool set_hover(bool over) noexcept;

		// These helpers are deliberately window-free: view_base owns capture and invalidation, and the
		// scrollbar only the arithmetic.
		bool handle_mouse_down(core::pointi point, core::recti client) noexcept;
		bool handle_mouse_move(core::pointi point, core::recti client, int& new_position) noexcept;
		bool handle_mouse_up(core::pointi point, core::recti client, int& new_position) noexcept;

		void draw(render::draw_context& dc, core::recti client, const view_theme& theme) const;
		void draw(render::draw_context& dc, core::recti client) const;
	};

	// Composable, non-virtual two-axis scrollable viewport (horizontal + vertical scrollbars, clamping, wheel/trackpad
	// routing, and pointer drag) so new views can compose scrolling directly without inheriting a deep view hierarchy.
	struct scroll_viewport
	{
		scrollbar hscroll{scrollbar::orientation::horizontal};
		scrollbar vscroll{scrollbar::orientation::vertical};
		core::sizei view_extent{};
		core::sizei content_extent{};
		core::pointi offset{};

		[[nodiscard]] core::recti client_rect() const noexcept { return {0, 0, view_extent.cx, view_extent.cy}; }
		[[nodiscard]] int max_scroll_x() const noexcept { return std::max(0, content_extent.cx - view_extent.cx); }
		[[nodiscard]] int max_scroll_y() const noexcept { return std::max(0, content_extent.cy - view_extent.cy); }

		void set_dpi_scale(const double scale) noexcept
		{
			hscroll.set_dpi_scale(scale);
			vscroll.set_dpi_scale(scale);
		}

		void clamp() noexcept
		{
			offset.x = std::clamp(offset.x, 0, max_scroll_x());
			offset.y = std::clamp(offset.y, 0, max_scroll_y());
			hscroll.update(content_extent.cx, view_extent.cx, offset.x);
			vscroll.update(content_extent.cy, view_extent.cy, offset.y);
		}

		bool scroll_to(const core::pointi target) noexcept
		{
			const auto before = offset;
			offset = target;
			clamp();
			return offset != before;
		}

		bool handle_wheel(const platform::wheel_event& e) noexcept
		{
			if (e.delta == 0) return false;
			const auto before = offset;
			if (e.axis == platform::wheel_axis::horizontal || e.keys.shift) offset.x += e.delta;
			else offset.y -= e.delta;
			clamp();
			return offset != before;
		}

		void draw_scrollbars(render::draw_context& dc, const view_theme& theme) const
		{
			const auto client = client_rect();
			vscroll.draw(dc, client, theme);
			hscroll.draw(dc, client, theme);
		}
	};
}

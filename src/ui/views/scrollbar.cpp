// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Scrollbar geometry, capture state, and themed drawing.

#include "libdesktop/ui/views/scrollbar.h"
#include "libdesktop/ui/views/view_theme.h"

#include <algorithm>

namespace
{
	int axis_position(const ui::scrollbar::orientation orientation, const core::pointi point)
	{
		return orientation == ui::scrollbar::orientation::vertical ? point.y : point.x;
	}

	int axis_extent(const ui::scrollbar::orientation orientation, const core::recti client)
	{
		return orientation == ui::scrollbar::orientation::vertical ? client.height() : client.width();
	}
}

bool ui::scrollbar::begin_tracking(const core::pointi point, const core::recti client) noexcept
{
	if (!hit_test(point, client)) return false;

	tracking = true;
	hover_tracking = true;
	tracking_start_mouse = axis_position(orient, point);
	tracking_start_pos = position;
	return true;
}

int ui::scrollbar::track_to(const core::pointi point, const core::recti client) const noexcept
{
	if (!tracking || !can_scroll()) return position;

	const auto extent = axis_extent(orient, client);
	const auto travel = extent - thumb(0, extent).length;
	if (travel <= 0) return position;

	const auto delta_mouse = axis_position(orient, point) - tracking_start_mouse;
	const auto maximum = content_size - page_size;
	const auto start = core::mul_div(std::clamp(tracking_start_pos, 0, maximum), travel, maximum);
	const auto destination = static_cast<int64_t>(start) + delta_mouse;
	if (delta_mouse < 0 && destination <= 0) return 0;
	if (delta_mouse > 0 && destination >= travel) return maximum;
	const auto delta_content = static_cast<int64_t>(delta_mouse) * maximum / travel;
	return static_cast<int>(std::clamp(tracking_start_pos + delta_content, int64_t{0}, static_cast<int64_t>(maximum)));
}

int ui::scrollbar::position_for_thumb(const int thumb_origin, const int track_start,
                                    const int track_extent) const noexcept
{
	if (!can_scroll()) return 0;
	const auto travel = track_extent - thumb(track_start, track_extent).length;
	return travel > 0 ? core::mul_div(std::clamp(thumb_origin - track_start, 0, travel), content_size - page_size,
	                                 travel)
	                  : position;
}

bool ui::scrollbar::set_hover(const bool over) noexcept
{
	if (hover == over) return false;
	hover = over;
	return true;
}

bool ui::scrollbar::handle_mouse_down(const core::pointi point, const core::recti client) noexcept
{
	return begin_tracking(point, client);
}

bool ui::scrollbar::handle_mouse_move(const core::pointi point, const core::recti client, int& new_position) noexcept
{
	if (tracking)
	{
		new_position = track_to(point, client);
		return true;
	}

	set_hover(hit_test(point, client));
	hover_tracking = true;
	return false;
}

bool ui::scrollbar::handle_mouse_up(const core::pointi point, const core::recti client, int& new_position) noexcept
{
	if (!tracking) return false;
	new_position = track_to(point, client);
	end_tracking();
	hover_tracking = false;
	return true;
}

void ui::scrollbar::draw(render::draw_context& dc, const core::recti client, const view_theme& theme) const
{
	if (!can_scroll() || client.is_empty()) return;

	const auto alpha = dc.colors.alpha;
	const auto track = core::color(theme.handle, alpha);
	const auto thumb_color = core::color(tracking ? theme.handle_tracking : theme.handle_hover, alpha);
	const auto tt = thumb_thickness();
	const auto em = edge_margin();
	const auto htw = hover_track_width();
	const auto scaled_pad = std::max(0, core::round(10 * dpi_scale));

	if (orient == orientation::vertical)
	{
		const auto span = thumb(client.top, client.height());
		auto x_pad = 0;
		if (hover || tracking)
		{
			dc.draw_rect({client.right - htw, client.top, client.right, client.bottom}, track);
			x_pad = scaled_pad;
		}
		dc.draw_rect({client.right - tt - em - x_pad, span.start, client.right - em, span.start + span.length},
		             thumb_color);
	}
	else
	{
		const auto span = thumb(client.left, client.width());
		auto y_pad = 0;
		if (hover || tracking)
		{
			dc.draw_rect({client.left, client.bottom - htw, client.right, client.bottom}, track);
			y_pad = scaled_pad;
		}
		dc.draw_rect({span.start, client.bottom - tt - em - y_pad, span.start + span.length, client.bottom - em},
		             thumb_color);
	}
}

void ui::scrollbar::draw(render::draw_context& dc, const core::recti client) const
{
	static const ui::view_theme theme;
	draw(dc, client, theme);
}

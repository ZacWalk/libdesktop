// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A view's vertical scrollbar as a column beside the next pane, and the marks a scrollbar carries.

#include "libdesktop/ui/views/view_base.h"
#include "libdesktop/ui/elements.h"

#include <algorithm>

namespace ui
{
	void view_base::scroll_column(const int width)
	{
		const auto column = std::max(0, width);
		if (_scroll_column == column) return;
		_scroll_column = column;
		_vscroll.hover = _vscroll.tracking = false;
		invalidate();
	}

	core::recti view_base::scroll_column_track() const noexcept
	{
		const auto column = scroll_column_bounds();
		if (column.is_empty() || !_vscroll.can_scroll()) return {};
		// The lower half, short of its ends as Diffractor's track is, so the thumb never meets the handle above it
		constexpr auto inset = 2;
		const auto top = column.top + column.height() / 2 + inset;
		const auto bottom = column.bottom - inset;
		return bottom > top ? core::recti{column.left, top, column.right, bottom} : core::recti{};
	}

	bool view_base::scroll_column_press(const core::pointi point)
	{
		const auto track = scroll_column_track();
		if (!track.contains(point)) return false;

		const auto span = _vscroll.thumb(track.top, track.height());
		if (point.y >= span.start && point.y < span.start + span.length) _column_grab = point.y - span.start;
		else
		{
			// A press on the bare track centres the thumb there, and the drag goes on from the middle of it
			_column_grab = span.length / 2;
			scroll_vertically_to(_vscroll.position_for_thumb(point.y - _column_grab, track.top, track.height()));
		}

		_vscroll.tracking = true;
		_vscroll.hover = true;
		invalidate();
		return true;
	}

	void view_base::scroll_column_drag(const core::pointi point)
	{
		if (!_vscroll.tracking) return;
		const auto track = scroll_column_track();
		if (track.is_empty()) return;
		scroll_vertically_to(_vscroll.position_for_thumb(point.y - _column_grab, track.top, track.height()));
	}

	void view_base::scroll_column_release(const core::pointi point)
	{
		if (!_vscroll.tracking) return;
		scroll_column_drag(point);
		_vscroll.tracking = false;
		_vscroll.hover = scroll_column_track().contains(point);
		invalidate();
	}

	void view_base::scroll_column_hover(const bool over)
	{
		if (_vscroll.set_hover(over)) invalidate();
	}

	void view_base::draw_scroll_column(render::draw_context& dc) const
	{
		const auto column = scroll_column_bounds();
		if (column.is_empty()) return;

		// The column is the pane's own edge, so the pane's background runs on into it
		dc.draw_rect(column, core::color(_theme.tool_background, dc.colors.alpha));
		const auto track = scroll_column_track();
		if (track.is_empty()) return;

		const auto active = _vscroll.hover || _vscroll.tracking;
		const auto inset = active ? std::max(1, core::round(dc.scale_factor)) : core::mul_div(column.width(), 2, 9);
		const core::recti lane{track.left + inset, track.top, track.right - inset, track.bottom};
		dc.draw_rounded_rect(lane, core::color(0x000000, dc.colors.alpha * dc.colors.bg_alpha), dc.padding1);

		const auto span = _vscroll.thumb(track.top, track.height());
		const auto thumb = handle_color(false, active, _vscroll.tracking, dc.frame_has_focus, false,
		                                core::color(dc.colors.background));
		dc.draw_rounded_rect({lane.left + 1, span.start, lane.right - 1, span.start + span.length}, thumb, dc.padding1);
		draw_scroll_marks(dc, lane, span.length);
	}

	void view_base::draw_scroll_marks(render::draw_context& dc, const core::recti lane, const int thumb_length) const
	{
		if (!_vscroll.can_scroll() || lane.is_empty()) return;
		_mark_centres.clear();
		scroll_marks(_mark_centres);
		if (_mark_centres.empty()) return;

		const auto thickness = std::max(2, core::round(2 * dc.scale_factor));
		const auto color = core::color(_theme.focus_handle, dc.colors.alpha);
		// Marks that would touch are drawn as one, so a run of selected rows is one band
		core::recti pending;
		for (const auto centre : _mark_centres)
		{
			const auto mark = scroll_mark_bound(lane, thumb_length, _vscroll.page_size, _vscroll.content_size, centre,
			                                    thickness, false);
			if (mark.is_empty()) continue;
			if (!pending.is_empty() && mark.top <= pending.bottom)
			{
				pending.bottom = std::max(pending.bottom, mark.bottom);
				continue;
			}
			if (!pending.is_empty()) dc.draw_rect(pending, color);
			pending = mark;
		}
		if (!pending.is_empty()) dc.draw_rect(pending, color);
	}
}

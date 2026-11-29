// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Layout and pointer interaction for the two-pane splitter element.

#include "libdesktop/ui/views/split_element.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/views/view_base.h"
#include "libdesktop/ui/views/view_theme.h"

#include <algorithm>
#include <utility>

namespace ui
{
	class split_element::split_grip final : public control
	{
		split_element* _split;
		core::pointi _grab_offset;
		core::pointi _last;
		// A press on the track of the column the bar is, which the pane scrolls by
		bool _scrolling = false;

		bool drag_to(const core::pointi loc)
		{
			if (loc == std::exchange(_last, loc)) return false;
			return _split->track_to(_split->bounds, loc - _grab_offset);
		}

		// The pane lays itself out from its own corner
		static core::pointi in_pane(const view_base& pane, const core::pointi loc)
		{
			return {loc.x - pane.bounds.left, loc.y - pane.bounds.top};
		}

		[[nodiscard]] view_base* scrolled_pane(const core::pointi loc) const
		{
			auto* const pane = _split ? _split->carried() : nullptr;
			return pane && !_split->resize_rect(_split->bounds).contains(loc) ? pane : nullptr;
		}

	public:
		explicit split_grip(split_element& split) : _split(&split)
		{
			traits.focus_on_click = false;
		}

		void detach() { _split = nullptr; }
		bool can_focus() const override { return false; }
		platform::cursor cursor_at(const core::pointi loc) const override
		{
			if (!_split) return platform::cursor::normal;
			return scrolled_pane(loc) ? platform::cursor::up_down : _split->cursor();
		}
		core::sizei measure_content(render::measure_context&, int) const override { return {}; }
		void paint(render::draw_context& dc, bool) const override
		{
			if (!_split) return;
			if (_split->carried())
			{
				// The pane draws the column under it; this is the handle that resizes
				const auto handle = _split->resize_rect(_split->bounds);
				draw_splitter_handle(dc, handle, handle.width(), _split->_hover || _split->_tracking,
				                     _split->_tracking);
				return;
			}
			dc.draw_rect(bounds, core::color(_split->color(), dc.colors.alpha));
		}

		void on_pointer_down(const platform::pointer_event& e) override
		{
			if (!_split) return;
			_last = e.loc;
			if (auto* const pane = scrolled_pane(e.loc))
			{
				_scrolling = pane->scroll_column_press(in_pane(*pane, e.loc));
				return;
			}
			if (!_split->begin_tracking(_split->bounds, e.loc)) return;
			_grab_offset = e.loc - bounds.center();
			invalidate();
		}

		void on_pointer_move(const platform::pointer_event& e) override
		{
			if (!_split) return;
			auto* const pane = _split->carried();
			if (_scrolling)
			{
				_last = e.loc;
				if (pane) pane->scroll_column_drag(in_pane(*pane, e.loc));
				return;
			}
			if (e.captured)
			{
				if (drag_to(e.loc)) invalidate_layout();
				return;
			}
			if (pane) pane->scroll_column_hover(pane->scroll_column_track().contains(in_pane(*pane, e.loc)));
			if (_split->update_hover(_split->bounds, e.loc)) invalidate();
		}

		void on_pointer_up(const platform::pointer_event& e) override
		{
			if (!_split) return;
			if (std::exchange(_scrolling, false))
			{
				if (auto* const pane = _split->carried()) pane->scroll_column_release(in_pane(*pane, e.loc));
				return;
			}
			if (!_split->_tracking) return;
			const auto changed = drag_to(e.loc);
			_split->end_tracking();
			_split->clear_hover();
			if (changed) invalidate_layout();
			else invalidate();
		}

		void on_pointer_leave(const platform::pointer_event&) override
		{
			if (!_split) return;
			if (auto* const pane = _split->carried(); pane && !_scrolling) pane->scroll_column_hover(false);
			if (!_split->_tracking)
			{
				_split->clear_hover();
				invalidate();
			}
		}

		void on_capture_lost() override
		{
			if (!_split) return;
			if (std::exchange(_scrolling, false))
				if (auto* const pane = _split->carried()) pane->scroll_column_release(in_pane(*pane, _last));
			_split->end_tracking();
			_split->clear_hover();
			invalidate();
		}

		// The wheel over the column scrolls the pane it is the scrollbar of
		bool on_wheel(const platform::wheel_event& e) override
		{
			auto* const pane = _split ? _split->carried() : nullptr;
			return pane && pane->on_wheel(e);
		}
	};
}

ui::split_element::split_element(element_ptr first, element_ptr second, const orientation orient,
                                 const double initial_ratio, const view_theme* const theme) :
	_orient(orient), _ratio(initial_ratio), _grip(std::make_shared<split_grip>(*this)),
	_theme(theme)
{
	kind = element_kind::content;
	_children.reserve(3);
	children(std::move(first), std::move(second));
	ratio(initial_ratio);
}

ui::split_element::split_element(const orientation orient, const double initial_ratio, element_ptr first,
                                 element_ptr second, const view_theme* const theme) :
	split_element(std::move(first), std::move(second), orient, initial_ratio, theme)
{
}

ui::split_element::split_element(element_ptr first, element_ptr second, const orientation orient,
                                 const double initial_ratio, const view_theme& theme) :
	split_element(std::move(first), std::move(second), orient, initial_ratio, &theme)
{
}

ui::split_element::split_element(const orientation orient, const double initial_ratio, element_ptr first,
                                 element_ptr second, const view_theme& theme) :
	split_element(std::move(first), std::move(second), orient, initial_ratio, &theme)
{
}

ui::split_element::split_element(const orientation orient, const double initial_ratio, const view_theme& theme)
	: split_element(orient, initial_ratio, {}, {}, &theme)
{
}

ui::split_element::~split_element()
{
	_grip->detach();
	if (_columned) _columned->scroll_column(0);
}

int ui::split_element::bar_width() const noexcept
{
	return static_cast<int>(base_bar_width * _dpi_scale);
}

void ui::split_element::set_dpi_scale(const double scale) noexcept
{
	_dpi_scale = scale;
}

void ui::split_element::bar_scrolls_first(const bool scrolls)
{
	if (_scroll_bar == scrolls) return;
	_scroll_bar = scrolls;
	if (!scrolls && _columned) std::exchange(_columned, nullptr)->scroll_column(0);
}

ui::view_base* ui::split_element::carried() const noexcept
{
	return _scroll_bar && _orient == orientation::vertical ? dynamic_cast<view_base*>(_first.get()) : nullptr;
}

int ui::split_element::column_width() const noexcept
{
	return _scroll_width > 0 ? _scroll_width
	                         : std::max(1, core::round(render::measure_context::base_scroll_width * _dpi_scale));
}

int ui::split_element::split_pos(const core::recti bounds_in) const noexcept
{
	if (_orient == orientation::vertical) return bounds_in.left + static_cast<int>(bounds_in.width() * _ratio);
	return bounds_in.top + static_cast<int>(bounds_in.height() * _ratio);
}

core::recti ui::split_element::bar_rect(const core::recti bounds_in) const noexcept
{
	const auto pos = split_pos(bounds_in);
	if (carried())
	{
		const auto column = column_width();
		return {pos - column / 2, bounds_in.top, pos + column - column / 2, bounds_in.bottom};
	}
	const auto bw = bar_width();
	if (_orient == orientation::vertical) return {pos - bw, bounds_in.top, pos + bw, bounds_in.bottom};
	return {bounds_in.left, pos - bw, bounds_in.right, pos + bw};
}

core::recti ui::split_element::resize_rect(const core::recti bounds_in) const noexcept
{
	auto bar = bar_rect(bounds_in);
	if (const auto* const pane = carried(); pane && pane->vert_scrollbar().can_scroll())
		bar.bottom = bar.top + bar.height() / 2;
	return bar;
}

bool ui::split_element::hit_test(const core::recti bounds_in, const core::pointi point) const noexcept
{
	return resize_rect(bounds_in).contains(point);
}

void ui::split_element::ratio(const double value) noexcept
{
	_ratio = std::clamp(value, min_ratio, max_ratio);
}

void ui::split_element::update_ratio(const core::recti bounds_in, const core::pointi point) noexcept
{
	if (_orient == orientation::vertical)
	{
		if (bounds_in.width() > 0) _ratio = (point.x - bounds_in.left) / static_cast<double>(bounds_in.width());
	}
	else if (bounds_in.height() > 0)
	{
		_ratio = (point.y - bounds_in.top) / static_cast<double>(bounds_in.height());
	}
	ratio(_ratio);
}

bool ui::split_element::begin_tracking(const core::recti bounds_in, const core::pointi point) noexcept
{
	if (!hit_test(bounds_in, point)) return false;
	_tracking = true;
	_hover = true;
	return true;
}

bool ui::split_element::track_to(const core::recti bounds_in, const core::pointi point) noexcept
{
	if (!_tracking) return false;
	update_ratio(bounds_in, point);
	return true;
}

void ui::split_element::end_tracking() noexcept
{
	_tracking = false;
}

bool ui::split_element::update_hover(const core::recti bounds_in, const core::pointi point) noexcept
{
	const auto next = hit_test(bounds_in, point);
	if (_hover == next) return false;
	_hover = next;
	return true;
}

void ui::split_element::clear_hover() noexcept
{
	_hover = false;
}

core::color32 ui::split_element::color() const noexcept
{
	if (_theme)
	{
		if (_tracking) return _theme->handle_tracking;
		if (_hover) return _theme->handle_hover;
		return _theme->handle;
	}

	if (_tracking) return core::rgba(0x11, 0x66, 0xCC);
	if (_hover) return core::rgba(0x66, 0x66, 0x66);
	return core::rgba(0x44, 0x44, 0x44);
}

platform::cursor ui::split_element::cursor() const noexcept
{
	return _orient == orientation::vertical ? platform::cursor::left_right : platform::cursor::up_down;
}

void ui::split_element::draw(render::draw_context& dc, const core::recti bounds_in) const
{
	dc.draw_rect(bar_rect(bounds_in), core::color(color(), dc.colors.alpha));
}

void ui::split_element::children(element_ptr first, element_ptr second) noexcept
{
	// A pane that is no longer first draws its own scrollbar again
	if (_columned && first.get() != static_cast<element*>(_columned))
		std::exchange(_columned, nullptr)->scroll_column(0);
	_first = std::move(first);
	_second = std::move(second);
	_children.clear();
	if (_first) _children.push_back(_first);
	if (_second) _children.push_back(_second);
	_children.push_back(_grip);
}

core::sizei ui::split_element::measure(render::measure_context& mc, const int width_limit) const
{
	const auto first = _first ? _first->measure(mc, width_limit) : core::sizei{};
	const auto second = _second ? _second->measure(mc, width_limit) : core::sizei{};
	const auto gap = carried() ? mc.scroll_width : bar_width() * 2;

	if (_orient == orientation::vertical) return {first.cx + second.cx + gap, std::max(first.cy, second.cy)};
	return {std::max(first.cx, second.cx), first.cy + second.cy + gap};
}

void ui::split_element::layout(render::measure_context& mc, const core::recti bounds_in)
{
	bounds = bounds_in;
	set_dpi_scale(mc.scale_factor);
	_scroll_width = mc.scroll_width;

	auto* const pane = carried();
	if (_columned && _columned != pane) std::exchange(_columned, nullptr)->scroll_column(0);

	// What the bar takes from between the panes, half of it on each side of the split
	const auto half_gap = pane ? column_width() / 2 : bar_width();
	const auto total = _orient == orientation::vertical ? bounds.width() : bounds.height();
	const auto available = std::max(0, total - 2 * half_gap);
	const auto first_requested = _first ? (_orient == orientation::vertical ? _first->flex.min_size.cx
	                                                                        : _first->flex.min_size.cy)
	                                    : 0;
	const auto second_requested = _second ? (_orient == orientation::vertical ? _second->flex.min_size.cx
	                                                                          : _second->flex.min_size.cy)
	                                      : 0;
	const auto first_min = std::max(core::round(min_pane_size * mc.scale_factor),
	                                core::round(first_requested * mc.scale_factor));
	const auto second_min = std::max(core::round(min_pane_size * mc.scale_factor),
	                                 core::round(second_requested * mc.scale_factor));

	if (total > 0 && available > 0)
	{
		const auto lo = std::max(min_ratio, static_cast<double>(first_min + half_gap) / total);
		const auto hi = std::min(max_ratio, 1.0 - static_cast<double>(second_min + half_gap) / total);
		if (lo <= hi) _ratio = std::clamp(_ratio, lo, hi);
	}

	const auto bar = bar_rect(bounds);
	core::recti first_bounds = bounds;
	core::recti second_bounds = bounds;
	if (_orient == orientation::vertical)
	{
		// A pane whose scrollbar the bar is holds the bar as its own right-hand column
		first_bounds.right = std::clamp(pane ? bar.right : bar.left, bounds.left, bounds.right);
		second_bounds.left = std::clamp(bar.right, bounds.left, bounds.right);
	}
	else
	{
		first_bounds.bottom = std::clamp(bar.top, bounds.top, bounds.bottom);
		second_bounds.top = std::clamp(bar.bottom, bounds.top, bounds.bottom);
	}

	if (pane)
	{
		pane->scroll_column(bar.width());
		_columned = pane;
	}

	if (_first) _first->layout(mc, first_bounds);
	if (_second) _second->layout(mc, second_bounds);
	const auto grip = bar.intersection(bounds);
	_grip->is_visible(!grip.is_empty());
	_grip->layout(mc, grip);
}

void ui::split_element::render(render::draw_context& dc, const core::pointi element_offset) const
{
	render_children(dc, element_offset);
}

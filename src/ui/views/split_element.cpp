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
	// The bar, a control the split owns and lays out, so the split is there for as long as it is.
	class split_element::split_grip final : public control
	{
		split_element& _split;
		core::pointi _grab_offset;
		core::pointi _last;
		// A press on the track of the column the bar is, which the pane scrolls by
		bool _scrolling = false;

		bool drag_to(const core::pointi loc)
		{
			if (loc == std::exchange(_last, loc)) return false;
			return _split.track_to(_split.bounds, loc - _grab_offset);
		}

		// The pane lays itself out from its own corner
		static core::pointi in_pane(const view_base& pane, const core::pointi loc)
		{
			return {loc.x - pane.bounds.left, loc.y - pane.bounds.top};
		}

		[[nodiscard]] view_base* scrolled_pane(const core::pointi loc) const
		{
			auto* const pane = _split.carried();
			return pane && !_split.resize_rect(_split.bounds).contains(loc) ? pane : nullptr;
		}

	public:
		explicit split_grip(split_element& split) : _split(split) { traits.focus_on_click = false; }

		bool can_focus() const override { return false; }
		platform::cursor cursor_at(const core::pointi loc) const override
		{
			return scrolled_pane(loc) ? platform::cursor::up_down : _split.cursor();
		}
		core::sizei measure_content(render::measure_context&, int) const override { return {}; }
		void paint(render::draw_context& dc, bool) const override
		{
			if (_split.carried())
			{
				// The pane draws the column under it; this is the handle that resizes
				const auto handle = _split.resize_rect(_split.bounds);
				draw_splitter_handle(dc, handle, handle.width(), _split._hover || _split._tracking, _split._tracking);
				return;
			}
			dc.draw_rect(bounds, core::color(_split.color(), dc.colors.alpha));
		}

		bool on_event(const control_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const pointer_down_event& e)
			{
				_last = e.loc;
				if (auto* const pane = scrolled_pane(e.loc))
				{
					_scrolling = pane->scroll_column_press(in_pane(*pane, e.loc));
					return;
				}
				if (!_split.begin_tracking(_split.bounds, e.loc)) return;
				_grab_offset = e.loc - bounds.center();
				invalidate();
			},
			                    [this](const pointer_move_event& e)
			{
				auto* const pane = _split.carried();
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
				if (_split.update_hover(_split.bounds, e.loc)) invalidate();
			},
			                    [this](const pointer_up_event& e)
			{
				if (std::exchange(_scrolling, false))
				{
					if (auto* const pane = _split.carried()) pane->scroll_column_release(in_pane(*pane, e.loc));
					return;
				}
				if (!_split._tracking) return;
				const auto changed = drag_to(e.loc);
				_split.end_tracking();
				_split.clear_hover();
				if (changed) invalidate_layout();
				else invalidate();
			},
			                    [this](const pointer_leave_event&)
			{
				if (auto* const pane = _split.carried(); pane && !_scrolling) pane->scroll_column_hover(false);
				if (!_split._tracking)
				{
					_split.clear_hover();
					invalidate();
				}
			},
			                    [this](const capture_lost_event&)
			{
				if (std::exchange(_scrolling, false))
					if (auto* const pane = _split.carried()) pane->scroll_column_release(in_pane(*pane, _last));
				_split.end_tracking();
				_split.clear_hover();
				invalidate();
			},
			                    // The wheel over the column scrolls the pane it is the scrollbar of
			                    [this](const wheel_event& e) -> bool
			{
				auto* const pane = _split.carried();
				return pane && pane->send_event(e);
			});
		}
	};

	namespace
	{
		const view_theme& standard_theme()
		{
			static const view_theme theme;
			return theme;
		}
	}
}

ui::split_element::split_element(element* const first, element* const second, const orientation orient,
                                 const double initial_ratio, const view_theme& theme) :
	_orient(orient), _ratio(initial_ratio), _grip(std::make_unique<split_grip>(*this)), _theme(theme)
{
	kind = element_kind::content;
	children(first, second);
	ratio(initial_ratio);
}

ui::split_element::split_element(element* const first, element* const second, const orientation orient,
                                 const double initial_ratio) :
	split_element(first, second, orient, initial_ratio, standard_theme())
{
}

ui::split_element::split_element(const orientation orient, const double initial_ratio) :
	split_element(nullptr, nullptr, orient, initial_ratio, standard_theme())
{
}

ui::split_element::~split_element()
{
	release_columned();
}

void ui::split_element::release_columned() noexcept
{
	auto* const old = _columned.get();
	_columned = nullptr;
	if (old) old->scroll_column(0);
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
	if (!scrolls) release_columned();
}

void ui::split_element::scrolled_view(view_base* const view)
{
	_scrolled = view;
	// A view no longer carried draws its own scrollbar again
	if (_columned && _columned.get() != carried()) release_columned();
}

ui::view_base* ui::split_element::carried() const noexcept
{
	auto* const first = _first.get();
	if (!_scroll_bar || _orient != orientation::vertical || !first) return nullptr;
	if (auto* const view = _scrolled.get()) return view;
	return first->kind == element_kind::control && static_cast<control*>(first)->traits.kind == control_kind::view
	           ? static_cast<view_base*>(first)
	           : nullptr;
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
	{
		// Down to the track in the lower half of the pane's column, which starts lower where the pane is under a
		// header
		const auto track = pane->scroll_column_track();
		bar.bottom = track.is_empty() ? bar.top + bar.height() / 2
		                              : std::clamp(pane->bounds.top + track.top, bar.top, bar.bottom);
	}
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
	if (_tracking) return _theme.handle_tracking;
	if (_hover) return _theme.handle_hover;
	return _theme.handle;
}

platform::cursor ui::split_element::cursor() const noexcept
{
	return _orient == orientation::vertical ? platform::cursor::left_right : platform::cursor::up_down;
}

void ui::split_element::draw(render::draw_context& dc, const core::recti bounds_in) const
{
	dc.draw_rect(bar_rect(bounds_in), core::color(color(), dc.colors.alpha));
}

void ui::split_element::children(element* const first, element* const second)
{
	_first = first;
	_second = second;
	// A pane that is no longer carried draws its own scrollbar again
	if (_columned && _columned.get() != carried()) release_columned();
}

core::sizei ui::split_element::measure(render::measure_context& mc, const int width_limit) const
{
	const auto* const first_pane = _first.get();
	const auto* const second_pane = _second.get();
	const auto first = first_pane ? first_pane->measure(mc, width_limit) : core::sizei{};
	const auto second = second_pane ? second_pane->measure(mc, width_limit) : core::sizei{};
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
	if (_columned && _columned.get() != pane) release_columned();
	auto* const first_pane = _first.get();
	auto* const second_pane = _second.get();

	// What the bar takes from between the panes, half of it on each side of the split
	const auto half_gap = pane ? column_width() / 2 : bar_width();
	const auto total = _orient == orientation::vertical ? bounds.width() : bounds.height();
	const auto available = std::max(0, total - 2 * half_gap);
	const auto first_requested = first_pane ? (_orient == orientation::vertical ? first_pane->flex.min_size.cx
	                                                                            : first_pane->flex.min_size.cy)
	                                        : 0;
	const auto second_requested = second_pane ? (_orient == orientation::vertical ? second_pane->flex.min_size.cx
	                                                                              : second_pane->flex.min_size.cy)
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

	if (first_pane) first_pane->layout(mc, first_bounds);
	if (second_pane) second_pane->layout(mc, second_bounds);
	const auto grip = bar.intersection(bounds);
	_grip->is_visible(!grip.is_empty());
	_grip->layout(mc, grip);
}

void ui::split_element::render(render::draw_context& dc, const core::pointi element_offset) const
{
	if (const auto* const first = _first.get()) first->render(dc, element_offset);
	if (const auto* const second = _second.get()) second->render(dc, element_offset);
	if (_grip) _grip->render(dc, element_offset);
}

void ui::split_element::visit_children(core::function_ref<void(element&)> visit) const
{
	if (auto* const first = _first.get()) visit(*first);
	if (auto* const second = _second.get()) visit(*second);
	if (_grip) visit(*_grip);
}

ui::split_scroll_control::split_scroll_control(events e) : _events(std::move(e))
{
	traits.focus_on_click = false;
	_scroller.moves_pixels = false;
}

void ui::split_scroll_control::sync_scroll(const core::sizei content_extent, const core::recti client_bounds,
                                           const int offset_y, std::vector<int> mark_centres,
                                           const core::color32 mark_color)
{
	const auto can_scroll = content_extent.cy > client_bounds.height() && client_bounds.height() > 0;
	const auto parts = split_scroll_column(bounds, can_scroll);
	_handle_bounds = parts.handle;
	_scroller.layout(content_extent, client_bounds, parts.scroll);
	const auto max_y = std::max(0, content_extent.cy - client_bounds.height());
	_scroller.scroll_offset({0, std::clamp(offset_y, 0, max_y)});
	_scroller.marks(std::move(mark_centres), mark_color);
}

platform::cursor ui::split_scroll_control::cursor_at(const core::pointi loc) const
{
	if (_tracking_split) return platform::cursor::left_right;
	if (_tracking_scroll) return platform::cursor::up_down;
	if (_scroller.can_scroll() && _scroller.scroll_bounds().contains(loc)) return platform::cursor::up_down;
	return platform::cursor::left_right;
}

core::sizei ui::split_scroll_control::measure_content(render::measure_context& mc, int) const
{
	return {mc.scroll_width, 0};
}

void ui::split_scroll_control::paint(render::draw_context& dc, bool) const
{
	if (bounds.is_empty()) return;
	if (!_handle_bounds.is_empty())
		draw_splitter_handle(dc, _handle_bounds, bounds.width(), _hover_handle || _tracking_split, _tracking_split,
		                     false);
	_scroller.draw_scroll(dc);
}

void ui::split_scroll_control::update_scroll_drag(const int y)
{
	const auto max_y = std::max(0, _scroller.scroll_extent().cy - _scroller.client_bounds().height());
	const auto next = std::clamp(_scroller.scrollbar_pos_to_logical(y - _scroll_grab), 0, max_y);
	if (next == _scroller.scroll_offset().y) return;
	_scroller.scroll_offset({0, next});
	if (_events.apply_scroll) _events.apply_scroll(next);
	invalidate();
}

bool ui::split_scroll_control::cancel_drag()
{
	if (_tracking_split)
	{
		_tracking_split = false;
		if (_events.apply_position) _events.apply_position(_start_split, false);
		invalidate();
		return true;
	}
	if (_tracking_scroll)
	{
		_tracking_scroll = false;
		_scroller.scroll_offset({0, _start_scroll});
		_scroller.pointer_state(false, false);
		if (_events.apply_scroll) _events.apply_scroll(_start_scroll);
		invalidate();
		return true;
	}
	return false;
}

bool ui::split_scroll_control::on_event(const control_event& event)
{
	return ui::dispatch(event,
	                    [this](const pointer_down_event& e)
	{
		if (e.button != platform::pointer_button::left) return;
		if (_scroller.can_scroll() && _scroller.scroll_bounds().contains(e.loc))
		{
			_tracking_scroll = true;
			_start_scroll = _scroller.scroll_offset().y;
			const auto thumb = _scroller.thumb_bounds();
			if (thumb.is_empty() || e.loc.y < thumb.top || e.loc.y >= thumb.bottom)
			{
				const auto track = _scroller.track_bounds();
				const auto extent = _scroller.scroll_extent();
				const auto half = extent.cy > 0
				                      ? core::mul_div(_scroller.client_bounds().height(), track.height(), extent.cy) / 2
				                      : 0;
				const auto max_y = std::max(0, extent.cy - _scroller.client_bounds().height());
				const auto jumped = std::clamp(_scroller.scrollbar_pos_to_logical(e.loc.y - half), 0, max_y);
				_scroller.scroll_offset({0, jumped});
				if (_events.apply_scroll) _events.apply_scroll(jumped);
			}
			_scroll_grab = e.loc.y - _scroller.thumb_origin();
			_scroller.pointer_state(true, true);
			invalidate();
			return;
		}
		if (_handle_bounds.contains(e.loc))
		{
			_tracking_split = true;
			_hover_handle = true;
			_start_split = _events.read_position ? _events.read_position() : bounds.center().x;
			_split_grab = e.loc.x - bounds.center().x;
			invalidate();
		}
	},
	                    [this](const pointer_move_event& e)
	{
		if (_tracking_scroll)
		{
			update_scroll_drag(e.loc.y);
			return;
		}
		if (_tracking_split)
		{
			if (_events.apply_position) _events.apply_position(e.loc.x - _split_grab, true);
			return;
		}
		const auto over_handle = _handle_bounds.contains(e.loc);
		const auto over_scroll = _scroller.can_scroll() && _scroller.scroll_bounds().contains(e.loc);
		const auto changed = over_handle != _hover_handle || over_scroll != _scroller.is_active();
		_hover_handle = over_handle;
		_scroller.pointer_state(over_scroll, false);
		if (changed) invalidate();
	},
	                    [this](const pointer_up_event& e)
	{
		if (e.button != platform::pointer_button::left) return;
		if (_tracking_scroll)
		{
			update_scroll_drag(e.loc.y);
			_tracking_scroll = false;
			_scroller.pointer_state(_scroller.can_scroll() && _scroller.scroll_bounds().contains(e.loc), false);
			invalidate();
			return;
		}
		if (_tracking_split)
		{
			_tracking_split = false;
			if (_events.apply_position) _events.apply_position(e.loc.x - _split_grab, false);
			if (_events.on_commit) _events.on_commit();
			_hover_handle = _handle_bounds.contains(e.loc);
			invalidate();
		}
	},
	                    [this](const pointer_leave_event&)
	{
		if (_tracking_split || _tracking_scroll) return;
		const auto changed = _hover_handle || _scroller.is_active();
		_hover_handle = false;
		_scroller.pointer_state(false, false);
		if (changed) invalidate();
	},
	                    [this](const capture_lost_event&)
	{
		const auto was_split = std::exchange(_tracking_split, false);
		const auto was_scroll = std::exchange(_tracking_scroll, false);
		_hover_handle = false;
		_scroller.pointer_state(false, false);
		if (was_split && _events.apply_position) _events.apply_position(_start_split, false);
		if (was_scroll)
		{
			_scroller.scroll_offset({0, _start_scroll});
			if (_events.apply_scroll) _events.apply_scroll(_start_scroll);
		}
		if (was_split || was_scroll) invalidate();
	}, [this](const key_event& e) -> bool
	{
		if (e.key != platform::key::escape || e.keys.has_command_modifier()) return false;
		if (_tracking_split)
		{
			_tracking_split = false;
			if (_events.apply_position) _events.apply_position(_start_split, false);
			invalidate();
			return true;
		}
		if (_tracking_scroll)
		{
			_tracking_scroll = false;
			_scroller.scroll_offset({0, _start_scroll});
			_scroller.pointer_state(false, false);
			if (_events.apply_scroll) _events.apply_scroll(_start_scroll);
			invalidate();
			return true;
		}
		return false;
	}, [this](const wheel_event& e) -> bool { return _events.on_wheel && _events.on_wheel(e); });
}

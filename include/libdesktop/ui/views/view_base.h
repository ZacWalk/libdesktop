// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Control-backed viewport state and scrollbar input shared by text views.

#pragma once

#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/views/scrollbar.h"
#include "libdesktop/ui/views/view_theme.h"

#include <algorithm>
#include <vector>

namespace ui
{
	class view_base : public control
	{
	protected:
		scrollbar _hscroll{scrollbar::orientation::horizontal};
		scrollbar _vscroll{scrollbar::orientation::vertical};

		core::sizei _view_extent = {};
		core::sizei _content_extent = {};
		core::pointi _scroll_offset = {};
		const view_theme& _theme;
		// The vertical scrollbar as a column this wide at the view's right edge, 0 for the thin bar of its own: see
		// scroll_column
		int _scroll_column = 0;
		// Where a drag on the column's thumb took hold of it, from the thumb's start
		int _column_grab = 0;
		// The marks' centres, reused from paint to paint
		mutable std::vector<int> _mark_centres;

		explicit view_base(const view_theme& theme) noexcept : _theme(theme)
		{
			traits.kind = control_kind::view;
			traits.focus_on_click = true;
			// A view lays out its document from its own corner, wherever the tree puts it.
			traits.local_coordinates = true;
		}
		explicit view_base(const view_theme&& theme) = delete;

		void clamp_scroll_offset() noexcept
		{
			_scroll_offset.x = std::clamp(_scroll_offset.x, 0, std::max(0, _content_extent.cx - _view_extent.cx));
			_scroll_offset.y = std::clamp(_scroll_offset.y, 0, std::max(0, _content_extent.cy - _view_extent.cy));
			_hscroll.update(_content_extent.cx, _view_extent.cx, _scroll_offset.x);
			_vscroll.update(_content_extent.cy, _view_extent.cy, _scroll_offset.y);
		}

		[[nodiscard]] core::recti client_rect() const noexcept { return {0, 0, _view_extent.cx, _view_extent.cy}; }

		[[nodiscard]] int max_scroll_y() const noexcept { return std::max(0, _content_extent.cy - _view_extent.cy); }

		void scroll_to(core::pointi offset)
		{
			const auto old = _scroll_offset;
			_scroll_offset = offset;
			clamp_scroll_offset();
			if (_scroll_offset != old) invalidate();
		}

		void draw_scrollbars(render::draw_context& dc) const
		{
			const auto client = client_rect();
			if (_scroll_column > 0) draw_scroll_column(dc);
			else _vscroll.draw(dc, client, _theme);
			_hscroll.draw(dc, client, _theme);
		}

		// The column, background and all: its track, with the thumb and the marks
		void draw_scroll_column(render::draw_context& dc) const;
		// A blue line across the lane for each run of what scroll_marks names, however far it is from view
		void draw_scroll_marks(render::draw_context& dc, core::recti lane, int thumb_length) const;

		// Derived views put document pixels here.  Keeping the hook in the base lets
		// a view remain a normal control while its scroll chrome stays consistent.
		virtual void draw_view(render::draw_context& dc) const { (void)dc; }

	public:
		[[nodiscard]] const scrollbar& vert_scrollbar() const noexcept { return _vscroll; }
		[[nodiscard]] scrollbar& vert_scrollbar() noexcept { return _vscroll; }
		[[nodiscard]] const scrollbar& horiz_scrollbar() const noexcept { return _hscroll; }
		[[nodiscard]] scrollbar& horiz_scrollbar() noexcept { return _hscroll; }
		[[nodiscard]] core::pointi scroll_offset() const noexcept { return _scroll_offset; }
		void scroll_offset(const core::pointi offset) { scroll_to(offset); }
		[[nodiscard]] core::sizei view_extent() const noexcept { return _view_extent; }
		[[nodiscard]] core::sizei content_extent() const noexcept { return _content_extent; }

		// The vertical scrollbar as a column this wide at the view's right edge, as Diffractor's divider beside a
		// list: the split_element holding the view lays the handle that resizes it over the column's upper half, the
		// lower half is the track - its thumb and the marks of scroll_marks - and while nothing scrolls the handle
		// takes the whole column. 0 for the view's own thin scrollbar.
		[[nodiscard]] int scroll_column() const noexcept { return _scroll_column; }
		virtual void scroll_column(int width);
		[[nodiscard]] core::recti scroll_column_bounds() const noexcept
		{
			return _scroll_column > 0
			           ? core::recti{_view_extent.cx - _scroll_column, 0, _view_extent.cx, _view_extent.cy}
			           : core::recti{};
		}
		// The track in the column's lower half, empty while nothing scrolls
		[[nodiscard]] core::recti scroll_column_track() const noexcept;

		// What the handle over the column passes on of the presses on the track, in the view's own coordinates: a
		// press on the thumb drags it from where it was held, one on the bare track jumps there first
		bool scroll_column_press(core::pointi point);
		void scroll_column_drag(core::pointi point);
		void scroll_column_release(core::pointi point);
		// The pointer is over the track, or has left it
		void scroll_column_hover(bool over);

		// Scrolls to a position along the vertical scrollbar, as a drag of its thumb does.
		virtual void scroll_vertically_to(const int position) { scroll_to({_scroll_offset.x, position}); }

		// What a scrollbar marks - the selection, the caret - as centres in the content along the vertical scroll,
		// in order, so what is scrolled out of sight can still be found. Appended to centres, which the caller reuses.
		virtual void scroll_marks(std::vector<int>& centres) const { (void)centres; }

		core::sizei measure_content(render::measure_context& mc, int width_limit) const override
		{
			(void)mc;
			(void)width_limit;
			return {};
		}

		void paint(render::draw_context& dc, const bool focused) const override
		{
			(void)focused;
			if (_theme.window_background != 0)
				dc.draw_rect(client_rect(), core::color(_theme.window_background, dc.colors.alpha));
			draw_view(dc);
			draw_scrollbars(dc);
		}

		bool on_event(const control_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const placed_event& e)
			{
				_view_extent = bounds.extent();
				_hscroll.set_dpi_scale(e.mc().scale_factor);
				_vscroll.set_dpi_scale(e.mc().scale_factor);
				clamp_scroll_offset();
			},
			                    [this](const pointer_down_event& e)
			{
				const auto client = client_rect();
				const auto vertical = _scroll_column > 0 ? scroll_column_press(e.loc)
				                                         : _vscroll.handle_mouse_down(e.loc, client);
				if (vertical || _hscroll.handle_mouse_down(e.loc, client))
				{
					if (auto* const h = host()) h->capture_pointer(true);
					invalidate();
				}
			},
			                    [this](const pointer_move_event& e)
			{
				const auto client = client_rect();
				int position = 0;
				if (_vscroll.tracking)
				{
					if (_scroll_column > 0) scroll_column_drag(e.loc);
					else if (_vscroll.handle_mouse_move(e.loc, client, position))
					{
						_scroll_offset.y = position;
						_vscroll.update(_content_extent.cy, _view_extent.cy, position);
						invalidate();
					}
					return;
				}
				if (_hscroll.tracking)
				{
					if (_hscroll.handle_mouse_move(e.loc, client, position))
					{
						_scroll_offset.x = position;
						_hscroll.update(_content_extent.cx, _view_extent.cx, position);
						invalidate();
					}
					return;
				}

				const auto over = _scroll_column > 0 ? scroll_column_track().contains(e.loc)
				                                     : _vscroll.hit_test(e.loc, client);
				const auto changed = _vscroll.set_hover(over) | _hscroll.set_hover(_hscroll.hit_test(e.loc, client));
				if (changed || e.captured) invalidate();
			},
			                    [this](const pointer_up_event& e)
			{
				const auto client = client_rect();
				int position = 0;
				bool handled = false;
				if (_vscroll.tracking && _scroll_column > 0)
				{
					scroll_column_release(e.loc);
					handled = true;
				}
				else if (_vscroll.tracking)
				{
					handled = _vscroll.handle_mouse_up(e.loc, client, position);
					_scroll_offset.y = position;
					_vscroll.update(_content_extent.cy, _view_extent.cy, position);
				}
				else if (_hscroll.tracking)
				{
					handled = _hscroll.handle_mouse_up(e.loc, client, position);
					_scroll_offset.x = position;
					_hscroll.update(_content_extent.cx, _view_extent.cx, position);
				}
				if (handled)
				{
					if (auto* const h = host()) h->capture_pointer(false);
					invalidate();
				}
			},
			                    [this](const pointer_leave_event&)
			{
				_vscroll.hover_tracking = false;
				_hscroll.hover_tracking = false;
				if (_vscroll.set_hover(false) | _hscroll.set_hover(false)) invalidate();
			},
			                    // A scrollbar dragged when the pointer was taken stays where it was dragged to.
			                    [this](const capture_lost_event&)
			{
				if (!_vscroll.tracking && !_hscroll.tracking) return;
				_vscroll.end_tracking();
				_hscroll.end_tracking();
				_vscroll.hover_tracking = false;
				_hscroll.hover_tracking = false;
				invalidate();
			},
			                    [this](const wheel_event& e) -> bool
			{
				if (e.delta == 0) return false;
				const auto before = _scroll_offset;
				if (e.axis == platform::wheel_axis::horizontal) _scroll_offset.x += e.delta;
				else if (e.keys.shift) _scroll_offset.x += e.delta;
				else _scroll_offset.y -= e.delta;
				clamp_scroll_offset();
				if (_scroll_offset == before) return false;
				invalidate();
				return true;
			}, [this](const scale_changed_event&)
			{
				const auto s = scale();
				_hscroll.set_dpi_scale(s);
				_vscroll.set_dpi_scale(s);
				invalidate();
			});
		}

		platform::cursor cursor_at(const core::pointi loc) const override
		{
			const auto client = client_rect();
			if (_scroll_column > 0 ? scroll_column_track().contains(loc) : _vscroll.hit_test(loc, client))
				return platform::cursor::up_down;
			if (_hscroll.hit_test(loc, client)) return platform::cursor::left_right;
			return platform::cursor::normal;
		}
	};
}

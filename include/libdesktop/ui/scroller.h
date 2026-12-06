// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The scroller, its named section bands and marks, scroll anchors, and scroll_controller.

#pragma once

#include "libdesktop/ui/controller.h"

namespace ui
{
	struct scroller_section
	{
		std::string text;
		icon_index icon = {};
		int y = 0;
	};

	// A stretch of a scrolled list that names itself on the scroll bar - by a short text or an icon - from where it
	// starts in the content. Runs come in order down the list, and one named as the run before it continues that run.
	struct scroller_run
	{
		std::string_view text;
		icon_index icon = {};
		int top = 0;
	};

	// Where a scrolled list stood before its content changed, to stand there again after: the element showing in the
	// view, by id, and how far down the view it showed - or, where the content holds it no longer, how far down the
	// scroll the view was.
	struct scroll_anchor
	{
		element_id item = 0;
		int device_top = 0;
		double scroll_ratio = 0.0;
		bool was_at_start = true;
		bool valid = false;
	};

	// Where marks fall on a scroll bar: lines across it saying where things the content holds lie - what is selected,
	// what is pointed at - however far they are scrolled from what shows. A mark sits where the thumb's centre is while
	// the thing it marks, at a centre in the content's own coordinates along the scroll, is in the middle of the view,
	// so it is under the thumb just while that thing shows. The lane is the track along the scroll and what a mark
	// spans across it; the centres come in order, and marks that would touch are drawn as one.
	[[nodiscard]] inline core::recti scroll_mark_bound(const core::recti lane, const int thumb_length,
	                                                   const int view_extent, const int content_extent,
	                                                   const int centre, const int thickness, const bool horizontal)
	{
		if (lane.is_empty() || content_extent <= view_extent || view_extent <= 0) return {};
		const auto start = horizontal ? lane.left : lane.top;
		const auto length = horizontal ? lane.width() : lane.height();
		const auto thick = std::clamp(thickness, 1, length);
		const auto thumb = std::clamp(thumb_length, 0, length);
		const auto maximum = content_extent - view_extent;
		const auto offset = centre - view_extent / 2;
		const auto mark = start + std::clamp(thumb / 2 + core::mul_div(offset, length - thumb, maximum) - thick / 2, 0,
		                                     length - thick);
		return horizontal ? core::recti(mark, lane.top, mark + thick, lane.bottom)
		                  : core::recti(lane.left, mark, lane.right, mark + thick);
	}

	[[nodiscard]] inline std::vector<core::recti> scroll_mark_bounds(const core::recti lane, const int thumb_length,
	                                                                 const int view_extent, const int content_extent,
	                                                                 const std::span<const int> centres,
	                                                                 const int thickness, const bool horizontal)
	{
		std::vector<core::recti> marks;
		if (lane.is_empty() || content_extent <= view_extent || view_extent <= 0) return marks;

		for (const auto centre : centres)
		{
			const auto mark = scroll_mark_bound(lane, thumb_length, view_extent, content_extent, centre, thickness,
			                                    horizontal);

			if (!marks.empty() && (horizontal ? mark.left <= marks.back().right : mark.top <= marks.back().bottom))
			{
				auto& last = marks.back();
				if (horizontal) last.right = std::max(last.right, mark.right);
				else last.bottom = std::max(last.bottom, mark.bottom);
			}
			else
			{
				marks.push_back(mark);
			}
		}

		return marks;
	}

	class scroller
	{
		friend class scroll_controller;

		core::pointi _offset;
		core::sizei _scroll_extent;
		core::recti _client_bounds;
		core::recti _scroll_bounds;
		std::vector<scroller_section> _sections;
		// Where each run of the list after the first starts in the content, in order, from sections_from_runs: a
		// minimap draws a divider at each.
		std::vector<int> _run_starts;
		// Where marked things lie in the content, by their centres along the scroll, in order, and the colour the
		// scroll bar marks them in.
		std::vector<int> _mark_centres;
		core::color32 _mark_color = 0;
		bool _active = false;
		bool _tracking = false;

		void draw_minimap(render::draw_context& dc, const scroll_map& map) const;
		void draw_marks(render::draw_context& dc, int left, int right) const;
		void draw_window(render::draw_context& dc) const;

	public:
		std::function<void(hover_bubble&, core::pointi)> popup_func;
		std::function<void()> changed_func;
		// The scrolled content holds controls or frames, which its host places again after a scroll.
		bool scroll_child_controls = false;
		// Its client bounds are where its frame shows it, so a scroll moves the pixels there and draws only
		// what it uncovers; false for a scroller drawn among other elements, at an offset only its host
		// knows, whose scroll draws the frame again.
		bool moves_pixels = true;
		// The bar is a minimap of the list, drawn from a scroll_map of it at one scale: its track is no longer than the
		// list drawn to the bar's width, so an entry is no taller for its width on the map than it is in the list, and
		// a short list's map ends short of the bar's foot. draw_scroll draws the map whole as the bar.
		bool minimap = false;

		// How wide a minimap bar is beside a list that wide, whose thumbnails are each about entry_width across with
		// the space beside them: a twentieth of the list, so the bar grows and shrinks with it, from least - room for a
		// band's name - to 48 points; and wider, to twice that, where so many thumbnails sit abreast that the map would
		// give each fewer than the two pixels it needs, one inked and one between it and the next.
		[[nodiscard]] static int minimap_width(int list_width, int entry_width, int least, double scale_factor);

		const core::recti scroll_bounds() const { return _scroll_bounds; }
		core::sizei scroll_extent() const { return _scroll_extent; }
		const std::vector<scroller_section>& sections() const { return _sections; }
		const std::vector<int>& run_starts() const { return _run_starts; }
		const std::vector<int>& mark_centres() const { return _mark_centres; }
		core::color32 mark_color() const { return _mark_color; }
		// The pointer is over the scroll bar, or holds its thumb.
		bool is_active() const { return _active; }
		bool is_tracking() const { return _tracking; }
		// For a host that drives the scroll bar itself, with no scroll_controller: what one would say of the pointer.
		void pointer_state(const bool active, const bool tracking)
		{
			_active = active;
			_tracking = tracking;
		}

		// The painted track. Every mapping between list position and scrollbar position goes through
		// it, so the thumb, the section bands and the hit tests cannot disagree. A minimap's ends where the list does,
		// drawn to the bar's width, when that is short of the bar's foot.
		core::recti track_bounds() const
		{
			constexpr auto inset = 2;
			auto track = _scroll_bounds.height() > inset * 2 ? _scroll_bounds.inflate(0, -inset) : _scroll_bounds;
			if (minimap && _scroll_extent.cx > 0)
			{
				track.bottom = std::min(track.bottom,
				                        track.top + core::mul_div(_scroll_extent.cy, track.width(), _scroll_extent.cx));
			}
			return track;
		}

		// Shared so anything drawn in line with the track sits in the same column as it.
		int track_inset() const
		{
			return !_sections.empty() || _active ? 1 : core::mul_div(_scroll_bounds.width(), 2, 9);
		}

		// The shortest band drawn: shorter it cannot be read or aimed at, and drawn against the band above it, it reads
		// as a second band overlapping it.
		static constexpr int min_band_height = 8;
		// The space between one band and the next.
		static constexpr int band_gap = 2;

		// Section bands in track-relative coordinates, in paint order.
		template <class F> void for_each_band(F&& f) const
		{
			const auto track_height = track_bounds().height();
			if (track_height <= 0) return;

			if (_sections.empty())
			{
				f(0, track_height, static_cast<const scroller_section*>(nullptr));
				return;
			}

			const auto count = _sections.size();
			auto top = 0;

			for (size_t i = 0; i < count; ++i)
			{
				const auto& so = _sections[i];
				// Not std::clamp: top can already have run past the track, and clamp with lo > hi is
				// undefined.
				auto bottom = std::min(std::max(logical_to_scrollbar_pos(so.y), top), track_height);

				// The list runs past its last group -- footer, actions, trailing space -- so the track
				// is closed off rather than stopping short of the position the thumb can reach. What is
				// left over only earns its own band if it is big enough to be one; otherwise the last
				// section keeps it.
				if (i + 1 == count && track_height - bottom - band_gap < min_band_height)
				{
					bottom = track_height;
				}

				if (bottom > top) f(top, bottom, &so);
				top = bottom + band_gap;
			}

			if (track_height - top >= min_band_height)
			{
				f(top, track_height, static_cast<const scroller_section*>(nullptr));
			}
		}

		// Device y the thumb starts at before it is padded out to a usable size. A drag measures its
		// grab from here so scrollbar_pos_to_logical inverts it exactly.
		int thumb_origin() const { return track_bounds().top + logical_to_scrollbar_pos(_offset.y); }

		// The painted thumb. Hit testing shares it so a press lands on what the user aimed at.
		core::recti thumb_bounds() const
		{
			const auto track = track_bounds();
			if (!can_scroll() || track.height() <= 0) return {};

			const auto cy = core::mul_div(track.height(), _client_bounds.height(), _scroll_extent.cy);
			const auto pad = cy >= 20 ? 1 : 10;
			const auto origin = thumb_origin();
			const auto inset = track_inset() + 1;

			return {track.left + inset, std::clamp(origin - pad, track.top, track.bottom), track.right - inset,
			        std::clamp(origin + cy + pad, track.top, track.bottom)};
		}

		void scroll_offset(element_host& host, const int x, const int y)
		{
			const auto cx = _scroll_extent.cx - _client_bounds.width();
			const auto cy = _scroll_extent.cy - _client_bounds.height();
			const auto xx = cx > 0 ? std::clamp(x, 0, cx) : 0;
			const auto yy = cy > 0 ? std::clamp(y, 0, cy) : 0;

			if ((_offset.x != xx || _offset.y != yy) && _scroll_extent.cy > 0)
			{
				const auto delta = _offset.y - yy;
				_offset.x = xx;
				_offset.y = yy;

				if (delta != 0)
				{
					if (moves_pixels) host.frame().scroll(0, delta, _client_bounds);
					else host.frame().invalidate();

					// What is drawn in the scrolled region moved with its pixels; the controls and frames
					// in it are told where they are now.
					if (scroll_child_controls) host.scroll_controls();
				}

				host.frame().invalidate(moves_pixels ? _scroll_bounds : core::recti{});

				if (changed_func)
				{
					changed_func();
				}
			}
		}

		void layout(const core::sizei scroll_extent, const core::recti client_bounds, const core::recti scroll_bounds)
		{
			_scroll_extent = scroll_extent;
			_client_bounds = client_bounds;
			_scroll_bounds = scroll_bounds;

			const auto cx = _scroll_extent.cx - _client_bounds.width();
			const auto cy = _scroll_extent.cy - _client_bounds.height();

			_offset.x = cx > 0 ? std::clamp(_offset.x, 0, cx) : 0;
			_offset.y = cy > 0 ? std::clamp(_offset.y, 0, cy) : 0;
		}

		void sections(std::vector<scroller_section> section_offsets)
		{
			_sections = std::move(section_offsets);
			_run_starts.clear();
		}

		// Names the bands after the runs of the list scrolled, which ends at bottom: a run as long as a band can be is
		// a band of its own, and runs too short to see or aim at fold into the band that follows, which the run filling
		// most of it names - not the one that happens to end at its boundary, which can be a run of one item. Asked
		// once the scroller is laid out, since how long a run shows hangs on the track.
		void sections_from_runs(const std::span<const scroller_run> runs, const int bottom)
		{
			_sections.clear();
			_run_starts.clear();
			if (runs.empty()) return;

			auto run_text = runs.front().text;
			auto run_icon = runs.front().icon;
			auto run_top = runs.front().top;
			auto band_top = 0;
			auto caption_text = run_text;
			auto caption_icon = run_icon;
			auto caption_height = 0;

			const auto close_run = [&](const int run_bottom)
			{
				if (run_bottom - run_top > caption_height)
				{
					caption_height = run_bottom - run_top;
					caption_text = run_text;
					caption_icon = run_icon;
				}
			};

			for (const auto& run : runs)
			{
				if (&run != &runs.front()) _run_starts.push_back(run.top);
				if (core::icmp(run_text, run.text) == 0 && run_icon == run.icon) continue;

				close_run(run.top);
				run_text = run.text;
				run_icon = run.icon;
				run_top = run.top;

				// The band only starts again where a section was kept, so this measures the band as it is drawn.
				if (logical_to_scrollbar_pos(run.top - band_top) > min_band_height)
				{
					_sections.push_back({std::string(caption_text), caption_icon, run.top});
					band_top = run.top;
					caption_height = 0;
				}
			}

			close_run(bottom);

			if (logical_to_scrollbar_pos(bottom - band_top) > min_band_height)
			{
				_sections.push_back({std::string(caption_text), caption_icon, bottom});
			}
		}

		// Marks things the content holds on the scroll bar - what is selected, what is pointed at - by their centres
		// along the scroll, in order, so one scrolled out of sight can still be found.
		void marks(std::vector<int> centres, const core::color32 color)
		{
			_mark_centres = std::move(centres);
			_mark_color = color;
		}

		const core::pointi scroll_offset() const { return _offset; }

		// Moves the offset alone, with no host to tell: what is drawn, and the controls found, follow at the next paint.
		void scroll_offset(const core::pointi offset) { _offset = offset; }

		const core::recti client_bounds() const { return _client_bounds; }

		// An item showing anchors the view; with none, or one out of view, how far it is scrolled does.
		scroll_anchor capture_anchor(const element* item) const;
		// The offset that stands the view where the anchor did: current is what the content holds now with the id the
		// anchor names, or null where it has gone.
		int anchor_offset(const scroll_anchor& anchor, const element* current) const;
		void restore_anchor(element_host& host, const scroll_anchor& anchor, const element* current);

		void reset()
		{
			_offset.x = 0;
			_offset.y = 0;
		}

		// Centres the thumb on a device y. Takes a device y so the caller never has to know where the
		// track begins.
		void scrollbar_to(element_host& host, const int device_y)
		{
			const auto track = track_bounds();
			if (track.height() <= 0 || _scroll_extent.cy <= 0) return;
			const auto half_handle = core::mul_div(_client_bounds.height(), track.height(), _scroll_extent.cy) / 2;
			scroll_offset(host, 0, scrollbar_pos_to_logical(device_y - half_handle));
		}

		// Puts the thumb origin on a device y, so a drag keeps the point it was grabbed by.
		void scrollbar_thumb_to(element_host& host, const int device_y)
		{
			if (track_bounds().height() <= 0 || _scroll_extent.cy <= 0) return;
			scroll_offset(host, 0, scrollbar_pos_to_logical(device_y));
		}

		core::pointi device_to_logical(const core::pointi loc) const { return {loc.x, loc.y + _offset.y}; }

		core::pointi logical_to_device(const core::pointi loc) const { return {loc.x, loc.y - _offset.y}; }

		core::recti logical_to_device(const core::recti bounds) const
		{
			return {{bounds.left, bounds.top - _offset.y}, bounds.extent()};
		}

		void offset(element_host& host, const int x, const int y) { scroll_offset(host, _offset.x + x, _offset.y + y); }

		void draw_scroll(render::draw_context& dc, const scroll_map* map = nullptr) const;

		void scroll_popup(hover_bubble& hover, const core::pointi loc) const
		{
			if (popup_func)
			{
				popup_func(hover, loc);
			}
		}

		bool can_scroll() const { return _scroll_extent.cy > _client_bounds.height() && _client_bounds.height() > 0; }

		void clear()
		{
			_offset = {};
			_scroll_extent = {};
			_client_bounds.clear();
			_scroll_bounds.clear();
			_sections.clear();
			_run_starts.clear();
			_mark_centres.clear();
			popup_func = {};
		}

		int logical_to_scrollbar_pos(const int y) const
		{
			return _scroll_extent.cy > 0 ? core::mul_div(y, track_bounds().height(), _scroll_extent.cy) : 0;
		}

		int scrollbar_pos_to_logical(const int device_y) const
		{
			const auto track = track_bounds();
			return track.height() > 0 ? core::mul_div(device_y - track.top, _scroll_extent.cy, track.height()) : 0;
		}
	};

	class scroll_controller final : public controller
	{
		scroller& _parent;
		// Where the scroller's coordinates sit in the frame: nothing for a host's own, an element's offset
		// for one drawn among other elements.
		core::pointi _origin;
		core::pointi _start;
		// Where in the thumb the drag took hold, so the list does not jump under the pointer.
		int _grab_offset = 0;

	public:
		// The scroller it drives, and where that scroller's coordinates sit in the frame.
		const scroller& scrolled() const { return _parent; }
		core::pointi origin() const { return _origin; }

		scroll_controller(element_host& host, scroller& parent, const core::recti bounds,
		                  const core::pointi origin = {}) : controller(host, bounds), _parent(parent), _origin(origin)
		{
			_parent._active = true;
		}

	protected:
		void released() noexcept override
		{
			if (_parent._tracking) cancel_drag();
			_parent._active = false;
		}

	public:
		// The scroll bar is painted by the view that owns it, never by this controller. Splitting the
		// paint between the two made the bar and its section bands vanish whenever the flag and the
		// active controller disagreed.

		platform::cursor cursor() const override { return platform::cursor::up_down; }

		void update_pos(const int y) const { _parent.scrollbar_thumb_to(_host, y - _origin.y - _grab_offset); }

		bool cancel_drag()
		{
			if (!_parent._tracking) return false;
			_parent.scroll_offset(_host, _start.x, _start.y);
			_parent._tracking = false;
			return true;
		}

		bool on_event(const controller_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_last_loc = e.loc;
				_parent._tracking = true;
				_start = _parent.scroll_offset();

				// Only a press on bare track jumps. A press on the thumb drags it from where it was held.
				const auto thumb = _parent.thumb_bounds();
				const auto y = e.loc.y - _origin.y;

				if (thumb.is_empty() || y < thumb.top || y >= thumb.bottom) _parent.scrollbar_to(_host, y);

				_grab_offset = y - _parent.thumb_origin();
				_host.frame().invalidate();
			},
			                    [this](const pointer_move_event& e)
			{
				_last_loc = e.loc;
				if (_parent._tracking) update_pos(e.loc.y);
			}, [this](const pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				const auto moved = e.loc != _last_loc;
				_last_loc = e.loc;

				// Escape may already have ended the drag and restored the position; do not re-apply it.
				if (_parent._tracking)
				{
					if (moved) update_pos(e.loc.y);
					_parent._tracking = false;
				}

				_host.frame().invalidate();
			}, [this](const escape_event&) -> bool { return cancel_drag(); });
		}

		void popup_from_location(hover_bubble& hover) override
		{
			if (_parent._active)
			{
				_parent.scroll_popup(hover, _last_loc);
			}
		}
	};

	struct split_scroll_column_bounds
	{
		core::recti handle;
		core::recti scroll;
	};

	// Divides a vertical splitter column between the resize handle and the adjacent pane's scrollbar, as Diffractor
	// does: full height for the handle while the pane does not scroll, upper half handle and lower half scrollbar
	// while it does.
	[[nodiscard]] inline split_scroll_column_bounds split_scroll_column(const core::recti column,
	                                                                    const bool can_scroll) noexcept
	{
		if (column.is_empty()) return {};
		if (!can_scroll) return {column, {}};
		const auto mid = column.top + column.height() / 2;
		return {{column.left, column.top, column.right, mid}, {column.left, mid, column.right, column.bottom}};
	}

	// Draggable splitter controller for element_host views, sharing draw_splitter_handle, grab-offset tracking, Escape
	// cancellation and commit callbacks with Diffractor's pane and sidebar dividers.
	class splitter_controller final : public controller
	{
	public:
		struct callbacks
		{
			std::function<int()> read_position;
			std::function<void(int position, bool tracking)> apply_position;
			std::function<void()> on_commit;
			std::function<core::recti()> current_bounds;
			std::function<void(bool active)> on_active_changed;
		};

		splitter_controller(element_host& host, const core::recti bounds, const int thickness, const bool horizontal,
		                    callbacks cb) :
			controller(host, bounds), _thickness(thickness), _horizontal(horizontal), _cb(std::move(cb))
		{
			if (_cb.on_active_changed) _cb.on_active_changed(true);
		}

		void draw(render::draw_context& dc) override
		{
			const auto rect = _cb.current_bounds ? _cb.current_bounds() : _bounds;
			draw_splitter_handle(dc, rect, _thickness, true, _tracking, _horizontal);
		}

		platform::cursor cursor() const override
		{
			return _horizontal ? platform::cursor::up_down : platform::cursor::left_right;
		}

		bool on_event(const controller_event& event) override
		{
			return ui::dispatch(event,
			                    [this](const pointer_down_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				_tracking = true;
				_start = _cb.read_position ? _cb.read_position() : 0;
				const auto rect = _cb.current_bounds ? _cb.current_bounds() : _bounds;
				_grab_offset = _horizontal ? (e.loc.y - rect.center().y) : (e.loc.x - rect.center().x);
				apply(e.loc, true);
			},
			                    [this](const pointer_move_event& e)
			{
				if (_tracking) apply(e.loc, true);
			}, [this](const pointer_up_event& e)
			{
				if (e.button != platform::pointer_button::left) return;
				if (_tracking)
				{
					_tracking = false;
					apply(e.loc, false);
					if (_cb.on_commit) _cb.on_commit();
				}
			}, [this](const escape_event&) -> bool { return cancel(); });
		}

	protected:
		void released() noexcept override
		{
			cancel();
			if (_cb.on_active_changed) _cb.on_active_changed(false);
		}

	private:
		bool cancel() noexcept
		{
			if (!_tracking) return false;
			_tracking = false;
			if (_cb.apply_position) _cb.apply_position(_start, false);
			return true;
		}

		void apply(const core::pointi loc, const bool tracking) const
		{
			if (!_cb.apply_position) return;
			const auto coord = _horizontal ? (loc.y - _grab_offset) : (loc.x - _grab_offset);
			_cb.apply_position(coord, tracking);
		}

		int _thickness = 0;
		bool _horizontal = false;
		bool _tracking = false;
		int _start = 0;
		int _grab_offset = 0;
		callbacks _cb;
	};

}

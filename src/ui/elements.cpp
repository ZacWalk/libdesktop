// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The element tree's out-of-line parts: hit testing through containers, the background an
// element's state paints and fades to, links, and the scroller's track and anchors.

#include "libdesktop/ui.h"
#include "libdesktop/ui/scroll_map.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/text/table_layout.h"

#include "animation_internal.h"

namespace
{
	std::atomic_uint64_t next_element_id = 1;
	std::atomic_uint64_t released_elements = 0;

	// The gestures that name an element they act on, live now: seldom more than one a host. Gestures are made on the
	// UI thread, but an element can be dropped on any, so the list is guarded, and counted to pass it by unlocked.
	struct targeted_gestures
	{
		std::mutex mutex;
		std::vector<std::pair<ui::controller*, ui::element_id>> live;
		std::atomic_size_t count = 0;
	};

	targeted_gestures& gestures()
	{
		static targeted_gestures instance;
		return instance;
	}
}

namespace ui
{
	element_id element::next_id() noexcept
	{
		return next_element_id.fetch_add(1, std::memory_order_relaxed);
	}

	uint64_t elements_released() noexcept
	{
		return released_elements.load(std::memory_order_relaxed);
	}

	bool holds_element(const element& root, const element_id id)
	{
		if (root.id() == id) return true;
		auto found = false;
		root.visit_children([&](element& child)
		{
			if (!found) found = holds_element(child, id);
		});
		return found;
	}

	element* find_element(element& root, const element_id id)
	{
		if (root.id() == id) return &root;
		element* found = nullptr;
		root.visit_children([&](element& child)
		{
			if (!found) found = find_element(child, id);
		});
		return found;
	}

	controller::controller(element_host& host, const element& target, const core::recti bounds) :
		_host(host), _bounds(bounds), _target(target.id())
	{
		auto& g = gestures();
		const std::lock_guard lock(g.mutex);
		g.live.emplace_back(this, _target);
		g.count.store(g.live.size(), std::memory_order_release);
	}

	controller::~controller()
	{
		if (_target == 0) return;
		auto& g = gestures();
		const std::lock_guard lock(g.mutex);
		std::erase(g.live, std::pair{this, _target});
		g.count.store(g.live.size(), std::memory_order_release);
	}

	void element::released() noexcept
	{
		auto& g = gestures();
		if (g.count.load(std::memory_order_acquire) == 0) return;

		std::vector<std::pair<controller*, element_id>> live;
		{
			const std::lock_guard lock(g.mutex);
			live = g.live;
		}

		// Each gesture acting on this element, or on anything under it, goes now, while all of them are still there.
		for (const auto& entry : live)
		{
			if (!holds_element(*this, entry.second)) continue;
			{
				// Letting one gesture go can let another go with it.
				const std::lock_guard lock(g.mutex);
				if (std::ranges::find(g.live, entry) == g.live.end()) continue;
			}
			entry.first->host().drop_controller(*entry.first);
		}
	}

	element::~element() noexcept
	{
		released_elements.fetch_add(1, std::memory_order_relaxed);
		if (is_style_bit_set(element_style::animating)) ui::stop_animation(this);
	}

	void element::render_children(render::draw_context& dc, const core::pointi element_offset) const
	{
		const auto offset = element_offset + children_offset();

		visit_children([&dc, offset](element& c)
		{
			if (c.is_visible()) c.render(dc, offset);
		});
	}

	controller_ptr element::controller_from_location(element_host& host, const core::pointi loc,
	                                                 const core::pointi element_offset, hit_test_context& ctx)
	{
		controller_ptr result;
		if (!bounds.contains(loc - element_offset)) return result;

		const auto offset = element_offset + children_offset();

		visit_children([&](element& c)
		{
			if (!result && c.is_visible()) result = c.controller_from_location(host, loc, offset, ctx);
		});

		return result;
	}

	namespace
	{
		// The fade an element's background takes to the colour its state asks for, keyed by the element: ~element()
		// stops it, and ~element_host_base() stops every one drawing in that host, so neither is gone while it runs.
		struct background_transition
		{
			std::reference_wrapper<element_host_base> view;
			std::reference_wrapper<element> item;
			core::color target;

			bool operator()() const
			{
				auto& e = item.get();
				const auto delta = target - e.background_color;
				if (delta.abs_sum() > core::color::color_epsilon)
				{
					e.background_color += render::animations_enabled() ? delta * ui::animation_step() : delta;
					view.get().invalidate_element(e);
					return true;
				}
				e.style &= ~element_style::animating;
				return false;
			}
		};

		background_transition* running_fade(element* const e)
		{
			if (!e->is_style_bit_set(element_style::animating)) return nullptr;
			auto* const running = ui::detail::running_animation(e);
			if (!running) return nullptr;
			auto* const fade = running->target<background_transition>();
			return fade && &fade->item.get() == e ? fade : nullptr;
		}
	}

	element_host_base::~element_host_base()
	{
		ui::detail::stop_animations_where([this](std::function<bool()>& step)
		{
			const auto* const fade = step.target<background_transition>();
			return fade && &fade->view.get() == this;
		});
	}

	static core::color calc_clr(const element_style& style)
	{
		auto result_clr = core::color();

		const auto tracking = style && element_style::tracking;
		const auto hover = style && element_style::hover;
		const auto selected = style && element_style::selected;
		const auto highlight = style && element_style::highlight;

		if (tracking || hover || selected || highlight)
		{
			result_clr = handle_color(selected || highlight, hover, tracking, true, true);
			result_clr.a = 1.0f;
		}
		else if (style && element_style::checked)
		{
			result_clr.a = style::is_light() ? 0.10f : 0.22f;
		}
		else if (style && element_style::important)
		{
			result_clr = core::color(ui::style::colors.important_background);
			result_clr.a = 1.0f;
		}
		else if (style && element_style::info)
		{
			result_clr = core::color(ui::style::colors.info_background);
			result_clr.a = 1.0f;
		}
		else if (style && element_style::dark_background)
		{
			result_clr.a = 0.777f;
		}
		else if (style && element_style::shaded_background)
		{
			result_clr.a = style::is_light() ? 0.10f : 0.44f;
		}
		else if (style && element_style::background)
		{
			result_clr.a = style::is_light() ? 0.055f : 0.222f;
		}

		return result_clr;
	}

	void element::update_background_color()
	{
		background_color = calc_clr(style);
		if (auto* const fade = running_fade(this)) fade->target = background_color;
	}

	void element::cancel_background_animation()
	{
		if (!is_style_bit_set(element_style::animating)) return;
		const auto* const running = ui::detail::running_animation(this);
		if (running && running->target<background_transition>()) ui::stop_animation(this);
		style &= ~element_style::animating;
	}

	void element::set_style_bit(const element_style mask, const bool state)
	{
		auto new_style = style;

		if (state)
		{
			new_style |= mask;
		}
		else
		{
			new_style &= ~mask;
		}

		if (new_style != style)
		{
			style = new_style;
			update_background_color();
		}
	}

	void element::set_style_bit(const element_style mask, const bool state, element_host_base& view)
	{
		auto new_style = style;

		if (state)
		{
			new_style |= mask;
		}
		else
		{
			new_style &= ~mask;
		}

		if (new_style != style)
		{
			style = new_style;
			const auto bg = calc_clr(style);

			{
				const auto* const transition = running_fade(this);
				const auto previous_target = transition ? transition->target : background_color;
				if (previous_target != bg)
				{
					auto target = bg;
					if (core::is_alpha_zero(background_color.a))
					{
						background_color.r = bg.r;
						background_color.g = bg.g;
						background_color.b = bg.b;
					}
					else if (core::is_alpha_zero(bg.a))
					{
						target = previous_target;
						target.a = 0.0f;
					}

					style |= element_style::animating;
					ui::animate(this, background_transition{view, *this, target});

					view.invalidate(ui::host_invalid::animations);
				}
			}
		}
	}

	void link_element::update_check(const element_event& event)
	{
		if (_command) update_command(*_command);
		const bool is_checked = _command && _command->checked;

		if (is_checked != is_style_bit_set(element_style::checked))
		{
			set_style_bit(element_style::checked, is_checked);
			if (event.host) event.host->invalidate(ui::host_invalid::redraw);
		}
	}

	void link_element::dispatch_event(const element_event& event)
	{
		if (event.type == element_event_type::update_command_state)
		{
			update_check(event);
		}
		else if (event.type == element_event_type::invoke)
		{
			if (_command)
			{
				run_command(_command);
				update_check(event);
			}
			else if (_invoke)
			{
				_invoke();
			}
		}
		else
		{
			text_element_base::dispatch_event(event);
		}
	}

	void link_element::tooltip(hover_bubble& hover, const core::pointi /*loc*/, const core::pointi element_offset) const
	{
		if (_tooltip)
		{
			_tooltip(hover);
		}
		else if (_command)
		{
			hover.command = _command;
		}

		hover.active_bounds = hover.window_bounds = bounds.offset(element_offset);
	}

	controller_ptr link_element::controller_from_location(element_host& host, const core::pointi loc,
	                                                      const core::pointi element_offset, hit_test_context& ctx)
	{
		return default_controller_from_location(*this, host, loc, element_offset, ctx);
	}

	void scroller::draw_scroll(render::draw_context& dc, const scroll_map* map) const
	{
		if (!can_scroll()) return;

		if (map && minimap)
		{
			draw_minimap(dc, *map);
			return;
		}

		const auto text_line_height = dc.text_line_height(render::font_face::dialog);
		const auto sb = track_bounds();
		const auto clr = handle_color(false, _active, _tracking, dc.frame_has_focus, false,
		                              core::color(dc.colors.background));
		const auto bg_clr = core::color(0x000000, dc.colors.alpha * dc.colors.bg_alpha);
		const auto handle_margin = track_inset();
		const auto left = sb.left + handle_margin;
		const auto right = sb.right - handle_margin;
		// The bands are a fixed map of the list, so they read the same whether or not the pointer
		// is over the column. Only the thumb answers the pointer.
		const auto label_color = core::color(dc.colors.foreground, dc.colors.alpha);

		// The thumb is the backdrop of the column, not an overlay on it. It grows with the share of
		// the list on screen, so a short list puts it over most of the sections; drawn last it wiped
		// them out, worst of all under the pointer where it is at its brightest.
		dc.draw_rounded_rect(thumb_bounds(), clr, dc.padding1);

		if (map)
		{
			for_each_band([&](const int top, const int bottom, const scroller_section*)
			{ dc.draw_rounded_rect({left, sb.top + top, right, sb.top + bottom}, bg_clr, dc.padding1); });
			map->draw(dc, sb.top_left(), 0.35f);
		}

		for_each_band([&](const int band_top, const int band_bottom, const scroller_section* so)
		{
			const core::recti rr(left, sb.top + band_top, right, sb.top + band_bottom);

			if (!map) dc.draw_rounded_rect(rr, bg_clr, dc.padding1);

			if (!so) return;

			// An icon needs less room than a text line, so gate each on what it actually costs.
			if (so->icon != icon_index{})
			{
				if (band_bottom - band_top > dc.icon_cxy) draw_icon(dc, so->icon, rr, label_color, {});
			}
			else if (!so->text.empty() && band_bottom - band_top > text_line_height)
			{
				// A name of several words wraps where the band has the height for every line, so the bar need be no
				// wider than its widest word; one that cannot ends in an ellipsis, as a cell too narrow for its text
				// does, rather than being cut with nothing to say so.
				const auto lines = table_layout::wrap_words(dc, so->text, rr.width(), render::font_face::dialog);
				const auto lines_height = static_cast<int>(lines.size()) * text_line_height;

				if (lines.size() > 1 && lines_height < band_bottom - band_top)
				{
					auto top = rr.top + (rr.height() - lines_height) / 2;
					for (const auto& line : lines)
					{
						dc.draw_text(line, core::recti(rr.left, top, rr.right, top + text_line_height),
						             render::font_face::dialog, render::text_style::single_line_center, label_color,
						             {});
						top += text_line_height;
					}
				}
				else
				{
					dc.draw_text(table_layout::fit_text(dc, so->text, rr.width(), render::font_face::dialog), rr,
					             render::font_face::dialog, render::text_style::single_line_center, label_color, {});
				}
			}
		});

		draw_marks(dc, left, right);
	}

	int scroller::minimap_width(const int list_width, const int entry_width, const int least, const double scale_factor)
	{
		const auto most = core::round(48 * scale_factor);
		auto width = std::clamp(list_width / 20, std::min(least, most), most);
		if (entry_width > 0) width = std::max(width, std::min(2 * (list_width / entry_width), 2 * most));
		return width;
	}

	// A minimap is a guide to the list beside it, never as loud as the list: the list drawn small at one scale, on one
	// backdrop, a line across where each run of the list starts - fainter where no band starts with it - each band's
	// name centred on a faint dark band across the map where it starts, and a framed window over the part of the list
	// on screen, as an editor's minimap has, for the thumb.
	void scroller::draw_minimap(render::draw_context& dc, const scroll_map& map) const
	{
		const auto sb = track_bounds();
		const auto bg_clr = core::color(0x000000, dc.colors.alpha * dc.colors.bg_alpha);
		dc.draw_rounded_rect(sb, bg_clr, dc.padding1);
		map.draw(dc, sb.top_left(), 1.0f);

		// Where each band after the first starts: the end of the one before, ahead of the gap between them.
		std::vector<int> band_starts;
		for_each_band([&band_starts](const int top, int, const scroller_section* so)
		{
			if (so && top > 0) band_starts.push_back(top - band_gap);
		});

		const auto thickness = std::max(1, core::round(dc.scale_factor));
		const auto divider = [&](const int y, const float strength)
		{
			dc.draw_rect({sb.left, sb.top + y, sb.right, std::min(sb.top + y + thickness, sb.bottom)},
			             core::color(dc.colors.foreground, dc.colors.alpha * strength));
		};

		// Runs that start closer than this to a divider already drawn are left without one, as lines that close would
		// read as a texture rather than as where anything starts.
		const auto spacing = 4 * thickness;
		auto next_band = band_starts.begin();
		auto last = -spacing;
		for (const auto start : _run_starts)
		{
			const auto y = logical_to_scrollbar_pos(start);
			while (next_band != band_starts.end() && *next_band <= y) last = std::max(last, *next_band++);
			if (y <= 0 || y >= sb.height() || y - last < spacing) continue;
			if (next_band != band_starts.end() && *next_band - y < spacing) continue;
			divider(y, 0.25f);
			last = y;
		}
		for (const auto y : band_starts) divider(y, 0.5f);

		// A band's name, or its icon, is centred on a faint dark band right across the map just below the line its band
		// starts at, heading it without hiding the entries under it.
		const auto text_line_height = dc.text_line_height(render::font_face::dialog);
		const auto label_color = core::color(dc.colors.foreground, dc.colors.alpha * 0.85f);
		const auto heading_color = core::color(0x000000, dc.colors.alpha * 0.25f);
		const auto room = sb.width() - dc.padding1 * 2;
		for_each_band([&](const int band_top, const int band_bottom, const scroller_section* so)
		{
			if (!so || room <= 0) return;
			const auto icon = so->icon != icon_index{};
			const auto height = icon ? dc.icon_cxy : text_line_height;
			const auto top = band_top > 0 ? band_top - band_gap + thickness : 0;
			if ((!icon && so->text.empty()) || band_bottom - top <= height) return;

			const core::recti heading(sb.left, sb.top + top, sb.right, sb.top + top + height);
			dc.draw_rect(heading, heading_color);
			if (icon) draw_icon(dc, so->icon, heading, label_color, {});
			else
				dc.draw_text(table_layout::fit_text(dc, so->text, room, render::font_face::dialog),
				             heading.inflate(-dc.padding1, 0), render::font_face::dialog,
				             render::text_style::single_line_center, label_color, {});
		});

		draw_window(dc);
		draw_marks(dc, sb.left, sb.right);
	}

	// The part of the list on screen, as a window across the bar: it lifts as the pointer comes to the bar and more as
	// it drags, and a faint frame round it keeps it plain to see at rest, over whatever the bar draws under it.
	void scroller::draw_window(render::draw_context& dc) const
	{
		const auto thumb = thumb_bounds();
		if (thumb.is_empty()) return;

		const auto sb = track_bounds();
		const auto thickness = std::max(1, core::round(dc.scale_factor));
		const core::recti shown{sb.left, thumb.top, sb.right, thumb.bottom};
		const auto fill = _tracking ? 0.28f : _active ? 0.2f : 0.14f;
		const auto edge = core::color(dc.colors.foreground, dc.colors.alpha * (_tracking || _active ? 0.6f : 0.42f));
		dc.draw_rect(shown, core::color(dc.colors.foreground, dc.colors.alpha * fill));
		dc.draw_rect({shown.left, shown.top, shown.right, shown.top + thickness}, edge);
		dc.draw_rect({shown.left, shown.bottom - thickness, shown.right, shown.bottom}, edge);
		dc.draw_rect({shown.left, shown.top + thickness, shown.left + thickness, shown.bottom - thickness}, edge);
		dc.draw_rect({shown.right - thickness, shown.top + thickness, shown.right, shown.bottom - thickness}, edge);
	}

	// The marks over the thumb and the bands, so one under the thumb still shows.
	void scroller::draw_marks(render::draw_context& dc, const int left, const int right) const
	{
		if (_mark_centres.empty()) return;
		const auto sb = track_bounds();
		const auto thumb_length = core::mul_div(sb.height(), _client_bounds.height(), _scroll_extent.cy);
		const auto thickness = std::max(2, core::round(2 * dc.scale_factor));
		const auto color = core::color(_mark_color, dc.colors.alpha);

		for (const auto& mark :
		     scroll_mark_bounds({left, sb.top, right, sb.bottom}, thumb_length, _client_bounds.height(),
		                        _scroll_extent.cy, _mark_centres, thickness, false))
		{
			dc.draw_rect(mark, color);
		}
	}

	scroll_anchor scroller::capture_anchor(const element* const item) const
	{
		scroll_anchor result;
		result.valid = !_client_bounds.is_empty();
		result.was_at_start = _offset.y == 0;

		const auto max_scroll = std::max(0, _scroll_extent.cy - _client_bounds.height());
		result.scroll_ratio = max_scroll > 0 ? static_cast<double>(_offset.y) / max_scroll : 0.0;

		if (item)
		{
			const auto logical_bounds = _client_bounds.offset(0, _offset.y);
			if (item->bounds.intersects(logical_bounds))
			{
				result.item = item->id();
				result.device_top = item->bounds.top - _offset.y;
			}
		}

		return result;
	}

	int scroller::anchor_offset(const scroll_anchor& anchor, const element* const current) const
	{
		if (!anchor.valid || anchor.was_at_start) return 0;
		if (anchor.item != 0 && current && current->id() == anchor.item) return current->bounds.top - anchor.device_top;

		const auto max_scroll = std::max(0, _scroll_extent.cy - _client_bounds.height());
		return core::round(anchor.scroll_ratio * max_scroll);
	}

	void scroller::restore_anchor(element_host& host, const scroll_anchor& anchor, const element* const current)
	{
		if (!anchor.valid) return;
		scroll_offset(host, _offset.x, anchor_offset(anchor, current));
	}
}

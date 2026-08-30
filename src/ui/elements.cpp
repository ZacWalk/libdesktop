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

namespace ui
{
	void element::render_children(render::draw_context& dc, const core::pointi element_offset) const
	{
		const auto offset = element_offset + children_offset();

		visit_children([&dc, offset](const element_ptr& c)
		{
			if (c && c->is_visible()) c->render(dc, offset);
		});
	}

	controller_ptr element::controller_from_location(const element_host_ptr& host, const core::pointi loc,
	                                                 const core::pointi element_offset, hit_test_context& ctx)
	{
		controller_ptr result;
		if (!bounds.contains(loc - element_offset)) return result;

		const auto offset = element_offset + children_offset();

		visit_children([&](const element_ptr& c)
		{
			if (!result && c && c->is_visible()) result = c->controller_from_location(host, loc, offset, ctx);
		});

		return result;
	}

	namespace
	{
		// Held weakly: a dialog closed while one of its backgrounds fades goes at once, rather than when the fade
		// ends - or, where nothing steps the animations, at exit, after the statics its destructor uses have gone.
		struct background_transition
		{
			std::weak_ptr<element_host_base> view;
			std::weak_ptr<element> item;
			core::color target;

			bool operator()() const
			{
				const auto v = view.lock();
				const auto e = item.lock();
				if (!v || !e) return false;

				const auto delta = target - e->background_color;
				if (delta.abs_sum() > core::color::color_epsilon)
				{
					e->background_color += render::animations_enabled() ? delta * ui::animation_step() : delta;
					v->invalidate_element(e);
					return true;
				}
				return false;
			}
		};

		// The fade running for an element. One left at its address by an element that has gone is not its own.
		background_transition* running_fade(element* const e)
		{
			auto* const running = ui::detail::running_animation(e);
			if (!running) return nullptr;
			auto* const fade = running->target<background_transition>();
			return fade && fade->item.lock().get() == e ? fade : nullptr;
		}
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
			result_clr.a = 0.22f;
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
			result_clr.a = 0.44f;
		}
		else if (style && element_style::background)
		{
			result_clr.a = 0.222f;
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
		const auto* const running = ui::detail::running_animation(this);
		if (running && running->target<background_transition>()) ui::stop_animation(this);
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

	void element::set_style_bit(const element_style mask, const bool state, const element_host_base_ptr& view,
	                            const element_ptr& e)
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

			if (view)
			{
				const auto* const transition = running_fade(this);
				const auto previous_target = transition ? transition->target : background_color;
				if (previous_target != bg && e)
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

					ui::animate(this, background_transition{view, e, target});

					view->invalidate(ui::host_invalid::animations);
				}
			}
			else
			{
				update_background_color();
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
			event.host->invalidate(ui::host_invalid::redraw);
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

	controller_ptr link_element::controller_from_location(const element_host_ptr& host, const core::pointi loc,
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
			{
				dc.draw_rounded_rect({left, sb.top + top, right, sb.top + bottom}, bg_clr, dc.padding1);
			});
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
						             render::font_face::dialog, render::text_style::single_line_center, label_color, {});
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

		for (const auto& mark : scroll_mark_bounds({left, sb.top, right, sb.bottom}, thumb_length, _client_bounds.height(),
		                                           _scroll_extent.cy, _mark_centres, thickness, false))
		{
			dc.draw_rect(mark, color);
		}
	}

	scroll_anchor scroller::capture_anchor(const element_ptr& element) const
	{
		scroll_anchor result;
		result.valid = !_client_bounds.is_empty();
		result.was_at_start = _offset.y == 0;

		const auto max_scroll = std::max(0, _scroll_extent.cy - _client_bounds.height());
		result.scroll_ratio = max_scroll > 0 ? static_cast<double>(_offset.y) / max_scroll : 0.0;

		if (element)
		{
			const auto logical_bounds = _client_bounds.offset(0, _offset.y);
			if (element->bounds.intersects(logical_bounds))
			{
				result.element = element;
				result.device_top = element->bounds.top - _offset.y;
			}
		}

		return result;
	}

	int scroller::anchor_offset(const scroll_anchor& anchor, const bool element_is_current) const
	{
		if (!anchor.valid || anchor.was_at_start) return 0;
		if (anchor.element && element_is_current) return anchor.element->bounds.top - anchor.device_top;

		const auto max_scroll = std::max(0, _scroll_extent.cy - _client_bounds.height());
		return core::round(anchor.scroll_ratio * max_scroll);
	}

	void scroller::restore_anchor(const element_host_ptr& host, const scroll_anchor& anchor,
	                              const bool element_is_current)
	{
		if (!anchor.valid) return;
		scroll_offset(host, _offset.x, anchor_offset(anchor, element_is_current));
	}

	namespace
	{
		// A polygon moved by an origin: its outline and the points its paint is reckoned from.
		render::polygon_style moved_style(render::polygon_style style, const core::pointi origin)
		{
			style.fill.start = style.fill.start.offset(origin.x, origin.y);
			style.fill.end = style.fill.end.offset(origin.x, origin.y);
			return style;
		}

		void move_outline(const std::span<const core::pointd> outline, const core::pointi origin,
		                  std::vector<core::pointd>& moved)
		{
			moved.clear();
			moved.reserve(outline.size());
			for (const auto point : outline) moved.emplace_back(point.offset(origin.x, origin.y));
		}

		// The geometry a vertices object is handed moves with the context that made it.
		class offset_vertices final : public render::vertices
		{
		public:
			render::vertices_ptr _inner;
			std::shared_ptr<core::pointi> _origin;

			offset_vertices(render::vertices_ptr inner, std::shared_ptr<core::pointi> origin) :
				_inner(std::move(inner)), _origin(std::move(origin))
			{
			}

			void update_bars(const std::span<const render::vertex_rect> bars) override
			{
				std::vector<render::vertex_rect> moved(bars.begin(), bars.end());
				for (auto& r : moved) r.bounds = r.bounds.offset(*_origin);
				_inner->update_bars(moved);
			}

			void update_rects(const std::span<const render::vertex_rect> rects) override
			{
				std::vector<render::vertex_rect> moved(rects.begin(), rects.end());
				for (auto& r : moved) r.bounds = r.bounds.offset(*_origin);
				_inner->update_rects(moved);
			}

			void update_polygons(const std::span<const render::vertex_polygon> polygons) override
			{
				std::vector<std::vector<core::pointd>> outlines(polygons.size());
				std::vector<render::vertex_polygon> moved;
				moved.reserve(polygons.size());

				for (size_t i = 0; i < polygons.size(); ++i)
				{
					move_outline(polygons[i].outline, *_origin, outlines[i]);
					moved.push_back({outlines[i], moved_style(polygons[i].style, *_origin)});
				}

				_inner->update_polygons(moved);
			}
		};
	}

	offset_draw_context::offset_draw_context(render::draw_context& dc, std::shared_ptr<core::pointi> origin) :
		_dc(dc), _origin(std::move(origin))
	{
		scale_factor = dc.scale_factor;
		icon_cxy = dc.icon_cxy;
		padding2 = dc.padding2;
		padding1 = dc.padding1;
		handle_cxy = dc.handle_cxy;
		scroll_width = dc.scroll_width;
		col_widths = dc.col_widths;
		time_now = dc.time_now;
		colors = dc.colors;
		frame_has_focus = dc.frame_has_focus;
	}

	void offset_draw_context::clear(const core::color c)
	{
		_dc.draw_rect(_dc.clip_bounds(), c);
	}

	void offset_draw_context::draw_rounded_rect(const core::recti bounds, const core::color c, const int radius)
	{
		_dc.draw_rounded_rect(to_dc(bounds), c, radius);
	}

	void offset_draw_context::draw_polygon(const std::span<const core::pointd> outline,
	                                       const render::polygon_style& style)
	{
		std::vector<core::pointd> moved;
		move_outline(outline, *_origin, moved);
		_dc.draw_polygon(moved, moved_style(style, *_origin));
	}

	void offset_draw_context::draw_rect(const core::recti bounds, const core::color c)
	{
		_dc.draw_rect(to_dc(bounds), c);
	}

	void offset_draw_context::draw_line(const core::pointd a, const core::pointd b, const core::color c,
	                                    const double width)
	{
		_dc.draw_line(a.offset(_origin->x, _origin->y), b.offset(_origin->x, _origin->y), c, width);
	}

	void offset_draw_context::draw_polyline(const std::span<const core::pointd> points, const core::color c,
	                                        const double width)
	{
		std::vector<core::pointd> moved;
		moved.reserve(points.size());
		for (const auto point : points) moved.emplace_back(point.offset(_origin->x, _origin->y));
		_dc.draw_polyline(std::span<const core::pointd>(moved), c, width);
	}

	void offset_draw_context::draw_ellipse(const core::recti bounds, const core::color c, const double width)
	{
		_dc.draw_ellipse(to_dc(bounds), c, width);
	}

	void offset_draw_context::fill_ellipse(const core::recti bounds, const core::color c)
	{
		_dc.fill_ellipse(to_dc(bounds), c);
	}

	void offset_draw_context::draw_text(const std::string_view text, const core::recti bounds,
	                                    const render::font_face font, const render::text_style style,
	                                    const core::color c, const core::color bg)
	{
		_dc.draw_text(text, to_dc(bounds), font, style, c, bg);
	}

	void offset_draw_context::draw_text(const std::string_view text,
	                                    const std::vector<render::text_highlight_t>& highlights,
	                                    const core::recti bounds, const render::font_face font,
	                                    const render::text_style style, const core::color clr, const core::color bg)
	{
		_dc.draw_text(text, highlights, to_dc(bounds), font, style, clr, bg);
	}

	void offset_draw_context::draw_text(const render::text_layout_ptr& tl, const core::recti bounds,
	                                    const core::color clr, const core::color bg)
	{
		_dc.draw_text(tl, to_dc(bounds), clr, bg);
	}

	void offset_draw_context::draw_border(const core::recti inside, const core::recti outside,
	                                      const core::color c_inside, const core::color c_outside)
	{
		_dc.draw_border(to_dc(inside), to_dc(outside), c_inside, c_outside);
	}

	void offset_draw_context::draw_texture(const render::texture_ptr& t, const core::recti dst, const float alpha,
	                                       const render::texture_sampler sampler)
	{
		_dc.draw_texture(t, to_dc(dst), alpha, sampler);
	}

	void offset_draw_context::draw_texture(const render::texture_ptr& t, const core::recti dst, const core::recti src,
	                                       const float alpha, const render::texture_sampler sampler, const float radius)
	{
		_dc.draw_texture(t, to_dc(dst), src, alpha, sampler, radius);
	}

	void offset_draw_context::draw_texture(const render::texture_ptr& t, const core::quadd& dst, const core::recti src,
	                                       const float alpha, const render::texture_sampler sampler)
	{
		_dc.draw_texture(t, dst.offset(_origin->x, _origin->y), src, alpha, sampler);
	}

	void offset_draw_context::draw_texture(const render::texture_ptr& t, const core::quadd& dst, const core::recti src,
	                                       const float alpha, const render::texture_sampler sampler,
	                                       const render::texture_transform& transform)
	{
		_dc.draw_texture(t, dst.offset(_origin->x, _origin->y), src, alpha, sampler, transform);
	}

	bool offset_draw_context::draw_panorama(const render::texture_ptr& t, const core::recti dst,
	                                        const render::panorama_params& params, const float alpha)
	{
		return _dc.draw_panorama(t, to_dc(dst), params, alpha);
	}

	void offset_draw_context::draw_vertices(const render::vertices_ptr& v)
	{
		const auto moved = std::dynamic_pointer_cast<offset_vertices>(v);
		_dc.draw_vertices(moved ? moved->_inner : v);
	}

	core::sizei offset_draw_context::measure_text(const std::string_view text, const render::font_face font,
	                                              const render::text_style style, const int width, const int height)
	{
		return _dc.measure_text(text, font, style, width, height);
	}

	int offset_draw_context::text_line_height(const render::font_face font)
	{
		return _dc.text_line_height(font);
	}

	int offset_draw_context::text_baseline(const render::font_face font)
	{
		return _dc.text_baseline(font);
	}

	render::texture_ptr offset_draw_context::create_texture()
	{
		return _dc.create_texture();
	}

	render::vertices_ptr offset_draw_context::create_vertices()
	{
		return std::make_shared<offset_vertices>(_dc.create_vertices(), _origin);
	}

	render::text_layout_ptr offset_draw_context::create_text_layout(const render::font_face font)
	{
		return _dc.create_text_layout(font);
	}

	core::recti offset_draw_context::clip_bounds() const
	{
		return _dc.clip_bounds().offset(-_origin->x, -_origin->y);
	}

	void offset_draw_context::clip_bounds(const core::recti r)
	{
		_dc.clip_bounds(to_dc(r));
	}

	void offset_draw_context::restore_clip()
	{
		_dc.restore_clip();
	}
}

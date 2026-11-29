// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The tab strip - its tabs laid along it, drawn in the strip's look or the page look, chosen by a press and
// the keys, and closed by their buttons and a middle click - and the tab view, which shows the page of the tab chosen
// under its strip.

#include "libdesktop/ui.h"
#include "libdesktop/ui/list_selection.h"
#include "libdesktop/ui/text/table_layout.h"
#include "controls_internal.h"

namespace
{
	// In logical units, which the window's scale makes pixels.
	constexpr int tab_padding = 12;
	constexpr int close_size = 16;
	constexpr int strip_padding = 7;
	constexpr int accent_height = 2;
	// How far a tab's fill sits inside its tab in the strip look.
	constexpr int fill_inset = 3;
}

namespace ui
{
	class drawn_tab_strip final : public tab_strip
	{
	public:
		// Where a tab and its close button are, against the strip's top left; the button empty without one.
		struct place
		{
			core::recti tab;
			core::recti close;
		};

		// What a point on the strip is over.
		struct hit
		{
			int tab = -1;
			bool close = false;
			bool add = false;
		};

		std::vector<std::string> _titles;
		int _selected = -1;
		tab_events _events;
		tab_styles _styles;
		int _hot = -1;
		int _hot_close = -1;
		bool _hot_add = false;
		int _pressed_close = -1;
		bool _pressed_add = false;
		int _middle_pressed = -1;

		mutable std::vector<place> _places;
		mutable core::recti _add;
		mutable bool _arranged = false;
		mutable int _arranged_width = -1;
		mutable double _arranged_scale = 0.0;

		drawn_tab_strip(std::vector<std::string> titles, const int selected, tab_events events,
		                const tab_styles& styles) :
			_titles(std::move(titles)), _events(std::move(events)), _styles(styles)
		{
			traits.focus_on_click = styles.takes_keyboard;
			_selected = selected >= 0 && selected < count() ? selected : -1;
		}

		[[nodiscard]] int count() const { return static_cast<int>(_titles.size()); }

		[[nodiscard]] bool has_selected_font() const { return _styles.selected_font != render::font_face{}; }

		[[nodiscard]] render::font_face font_of(const int index) const
		{
			return index == _selected && has_selected_font() ? _styles.selected_font : _styles.font;
		}

		int strip_height(render::measure_context& mc) const
		{
			if (_styles.height > 0) return drawn::scaled(_styles.height, mc.scale_factor);
			auto line = mc.text_line_height(_styles.font);
			if (has_selected_font()) line = std::max(line, mc.text_line_height(_styles.selected_font));
			return line + drawn::scaled(strip_padding, mc.scale_factor) * 2;
		}

		// A tab as wide as its title in either font it is drawn in, so choosing it moves nothing, with room for its
		// close button.
		int natural_width(render::measure_context& mc, const int index) const
		{
			const auto s = mc.scale_factor;
			const auto& title = _titles[static_cast<size_t>(index)];
			auto text = mc.measure_text(title, _styles.font, render::text_style::single_line, 100000).cx;
			if (has_selected_font())
				text = std::max(
					text, mc.measure_text(title, _styles.selected_font, render::text_style::single_line, 100000).cx);
			const auto pad = drawn::scaled(tab_padding, s);
			return text + pad * 2 + (_styles.closable ? drawn::scaled(close_size, s) + pad / 2 : 0);
		}

		void arrange(render::measure_context& mc) const
		{
			const auto width = bounds.width();
			const auto s = mc.scale_factor;
			if (_arranged && _arranged_width == width && _arranged_scale == s) return;

			const auto height = bounds.height();
			const auto pad = drawn::scaled(tab_padding, s);
			const auto close = drawn::scaled(close_size, s);
			const auto add_width = _styles.add_button ? height : 0;
			const auto available = std::max(0, width - add_width);
			const auto n = count();
			std::vector<int> widths(static_cast<size_t>(n), 0);

			if (n > 0 && (_styles.fill || _styles.max_tab_width > 0))
			{
				auto each = available / n;
				if (_styles.max_tab_width > 0) each = std::min(each, drawn::scaled(_styles.max_tab_width, s));
				std::ranges::fill(widths, std::max(1, each));
				// Filling the strip, the last takes what sharing it out left over.
				if (_styles.fill && _styles.max_tab_width <= 0) widths.back() = std::max(1, available - each * (n - 1));
			}
			else if (n > 0)
			{
				auto total = 0;
				for (auto i = 0; i < n; ++i) total += widths[static_cast<size_t>(i)] = natural_width(mc, i);
				// Too many to show whole, each gives up its share of what they lack.
				if (total > available)
					for (auto& w : widths) w = std::max(1, core::mul_div(w, available, total));
			}

			_places.assign(static_cast<size_t>(n), {});
			auto x = 0;

			for (auto i = 0; i < n; ++i)
			{
				const auto w = widths[static_cast<size_t>(i)];
				auto& p = _places[static_cast<size_t>(i)];
				p.tab = {x, 0, x + w, height};
				// A tab too narrow for its button and some of its title keeps the title.
				if (_styles.closable && w >= close + pad * 2)
				{
					const auto right = p.tab.right - pad * 2 / 3;
					const auto top = (height - close) / 2;
					p.close = {right - close, top, right, top + close};
				}
				x += w;
			}

			_add = _styles.add_button ? core::recti(x, 0, std::max(x, std::min(x + add_width, width)), height)
			                          : core::recti{};
			_arranged = true;
			_arranged_width = width;
			_arranged_scale = s;
		}

		// Arranged again where its tabs or its width changed since, by the metrics of the frame that found it.
		void rearrange() const
		{
			if (auto* const mc = metrics()) arrange(*mc);
		}

		hit hit_at(const core::pointi loc) const
		{
			rearrange();
			const auto at = loc - bounds.top_left();
			if (_add.contains(at)) return {-1, false, true};

			for (auto i = 0; i < static_cast<int>(_places.size()); ++i)
			{
				const auto& p = _places[static_cast<size_t>(i)];
				if (p.tab.contains(at)) return {i, p.close.contains(at), false};
			}

			return {};
		}

		// In the frame's client pixels, for whoever works the strip from outside it.
		core::recti in_frame(const core::recti r) const
		{
			return r.is_empty() ? core::recti{} : r.offset(bounds.top_left()).offset(origin());
		}

		void set_tabs(std::vector<std::string> titles, const int selected)
		{
			const auto next = selected >= 0 && selected < static_cast<int>(titles.size()) ? selected : -1;
			if (titles == _titles && next == _selected) return;
			_titles = std::move(titles);
			_selected = next;
			if (_hot >= count() || _hot_close >= count())
			{
				_hot = -1;
				_hot_close = -1;
			}
			_pressed_close = -1;
			_middle_pressed = -1;
			_arranged = false;
			invalidate();
		}

		void select(const int index)
		{
			const auto next = index >= 0 && index < count() ? index : -1;
			if (next == _selected) return;
			_selected = next;
			invalidate();
		}

		// The user's choice, which the owner hears of.
		void choose(const int index)
		{
			if (index < 0 || index >= count() || index == _selected) return;
			_selected = index;
			invalidate();
			report_control_used(*this);
			// Last, because the owner may replace what the strip is among.
			if (const auto selected = _events.selected) selected(index);
		}

		void ask_to_close(const int index)
		{
			report_control_used(*this);
			if (const auto close = _events.close) close(index);
		}

		void ask_to_add()
		{
			report_control_used(*this);
			if (const auto add = _events.add) add();
		}

		// The next or the one before, round from one end to the other.
		bool step_round(const int step)
		{
			if (count() < 2) return false;
			if (_selected < 0) choose(step > 0 ? 0 : count() - 1);
			else choose((_selected + step + count()) % count());
			return true;
		}

		void set_hot(const int tab, const int close, const bool add)
		{
			if (tab == _hot && close == _hot_close && add == _hot_add) return;
			_hot = tab;
			_hot_close = close;
			_hot_add = add;
			invalidate();
		}

		// control

		core::sizei measure_content(render::measure_context& mc, const int width_limit) const override
		{
			const auto height = strip_height(mc);
			const auto limit = std::max(0, width_limit);
			if (_styles.fill) return {limit, height};

			auto width = _styles.add_button ? height : 0;
			for (auto i = 0; i < count(); ++i)
				width += _styles.max_tab_width > 0 ? drawn::scaled(_styles.max_tab_width, mc.scale_factor)
				                                   : natural_width(mc, i);
			return {std::min(width, limit), height};
		}

		bool can_focus() const override { return enabled && _styles.takes_keyboard; }

		void on_placed(render::measure_context& mc) override
		{
			_arranged = false;
			arrange(mc);
		}

		void scale_changed() override { _arranged = false; }

		bool on_key(const char32_t key, const platform::key_state keys) override
		{
			if (keys.alt || count() == 0) return false;

			if (keys.control)
			{
				if (key == platform::keys::TAB) return step_round(keys.shift ? -1 : 1);
				if (key == platform::keys::NEXT) return step_round(1);
				if (key == platform::keys::PRIOR) return step_round(-1);
				return false;
			}

			// The arrows go round from one end to the other, as a radio group's do.
			if (key == platform::keys::LEFT || key == platform::keys::RIGHT)
			{
				if (!step_round(key == platform::keys::LEFT ? -1 : 1)) choose(0);
				return true;
			}

			if (key == platform::keys::HOME || key == platform::keys::END)
			{
				choose(step_list_cursor(_selected, count(), key, 1, true));
				return true;
			}

			return false;
		}

		void on_pointer_move(const platform::pointer_event& e) override
		{
			if (e.captured) return;
			const auto h = hit_at(e.loc);
			set_hot(h.tab, h.close ? h.tab : -1, h.add);
		}

		void on_pointer_leave(const platform::pointer_event& /*e*/) override { set_hot(-1, -1, false); }

		// A middle click on a tab closes it, where the strip's tabs close.
		bool takes(const platform::pointer_event& e) const override
		{
			if (e.button == platform::pointer_button::left) return true;
			return e.button == platform::pointer_button::middle && _styles.closable && hit_at(e.loc).tab >= 0;
		}

		void on_pointer_down(const platform::pointer_event& e) override
		{
			const auto h = hit_at(e.loc);
			if (e.button == platform::pointer_button::middle)
			{
				_middle_pressed = h.tab;
				return;
			}

			if (h.add)
			{
				_pressed_add = true;
				invalidate();
			}
			else if (h.close)
			{
				_pressed_close = h.tab;
				invalidate();
			}
			else if (h.tab >= 0)
			{
				choose(h.tab);
			}
		}

		// A close button or the add button acts on a release over the one pressed, as a push button does.
		void on_pointer_up(const platform::pointer_event& e) override
		{
			if (e.button == platform::pointer_button::middle)
			{
				const auto h = hit_at(e.loc);
				if (std::exchange(_middle_pressed, -1) == h.tab) ask_to_close(h.tab);
				return;
			}

			const auto pressed_close = std::exchange(_pressed_close, -1);
			const auto pressed_add = std::exchange(_pressed_add, false);
			if (pressed_close < 0 && !pressed_add) return;
			invalidate();

			const auto h = hit_at(e.loc);
			if (pressed_close >= 0 && h.close && h.tab == pressed_close) ask_to_close(pressed_close);
			else if (pressed_add && h.add) ask_to_add();
		}

		void on_capture_lost() override
		{
			_pressed_close = -1;
			_pressed_add = false;
			invalidate();
		}

		void paint(render::draw_context& dc, const bool focused) const override
		{
			arrange(dc);

			const auto s = dc.scale_factor;
			const auto alpha = dc.colors.alpha;
			const auto origin = bounds.top_left();
			const auto page_look = _styles.look == tab_look::page;
			const auto ground = dc.colors.background;
			const auto ink = _styles.text ? _styles.text : dc.colors.foreground;
			auto chosen_text = _styles.text ? _styles.text : page_look ? dc.colors.foreground : style::colors.view_text;
			auto other_text = _styles.dim_text ? _styles.dim_text : page_look ? core::average(ink, ground) : ink;
			if (!enabled)
			{
				chosen_text = core::average(chosen_text, ground);
				other_text = core::average(other_text, ground);
			}

			const auto pad = drawn::scaled(tab_padding, s);
			const auto line = std::max(1, drawn::scaled(1, s));
			const auto hover_colour = _styles.hover ? core::color(_styles.hover, alpha) : hover_fill().aa(alpha);
			// A close button the pointer is over stands out from its tab, which the pointer lights too.
			const auto close_colour = core::color(core::lerp(hover_colour.rgb(), ink, 0.12f), hover_colour.a);

			// The strip's foot, which the tabs stand on.
			if (!page_look)
			{
				dc.draw_rect({bounds.left, bounds.bottom - line, bounds.right, bounds.bottom},
				             core::color(core::average(ground, ink), alpha * 0.5f));
			}

			for (auto i = 0; i < count() && i < static_cast<int>(_places.size()); ++i)
			{
				const auto& p = _places[static_cast<size_t>(i)];
				const auto r = p.tab.offset(origin);
				if (r.is_empty()) continue;

				const auto chosen = i == _selected;
				const auto hot = enabled && i == _hot;
				core::recti shape_bounds;

				if (page_look)
				{
					const auto radius = drawn::scaled(_styles.corner_radius, s);
					shape_bounds = {r.left + line, r.top + drawn::scaled(_styles.top_inset, s), r.right - line,
					                r.bottom};
					const auto shape = drawn::rounded_outline(shape_bounds.left, shape_bounds.top, shape_bounds.right,
					                                          shape_bounds.bottom, radius, true);

					if (chosen)
					{
						const auto page = _styles.page ? _styles.page : core::lerp(ground, ink, 0.12f);
						dc.draw_polygon(shape, {.fill = core::color(page, alpha)});
						const auto accent = _styles.accent       ? _styles.accent
						                    : dc.colors.selected ? dc.colors.selected
						                                         : style::colors.dialog_selected_background;
						const auto bar = std::max(1, drawn::scaled(accent_height, s));
						dc.draw_rect({shape_bounds.left + radius / 2, shape_bounds.top, shape_bounds.right - radius / 2,
						              shape_bounds.top + bar},
						             core::color(accent, alpha));
					}
					else if (hot)
					{
						dc.draw_polygon(shape, {.fill = hover_colour});
					}
				}
				else
				{
					const auto inset = drawn::scaled(fill_inset, s);
					shape_bounds = r.inflate(-inset, -inset);
					if (chosen)
						dc.draw_rounded_rect(shape_bounds, selection_fill(dc.frame_has_focus, hot).aa(alpha),
						                     dc.padding1);
					else if (hot) dc.draw_rounded_rect(shape_bounds, hover_colour, dc.padding1);
				}

				const auto close = p.close.offset(origin);
				const auto has_close = !p.close.is_empty();
				auto text_bounds = r.inflate(-pad, 0);
				if (has_close) text_bounds.right = close.left - pad / 2;

				if (text_bounds.width() > 0)
				{
					const auto font = font_of(i);
					dc.draw_text(table_layout::fit_text(dc, _titles[static_cast<size_t>(i)], text_bounds.width(), font),
					             text_bounds, font,
					             has_close ? render::text_style::single_line : render::text_style::single_line_center,
					             core::color(chosen ? chosen_text : other_text, alpha), {});
				}

				if (has_close)
				{
					const auto lit = enabled && (i == _hot_close || i == _pressed_close);
					if (lit) dc.draw_rounded_rect(close, close_colour, drawn::scaled(4, s));
					const auto glyph = core::color(lit      ? style::colors.warning_background
					                               : chosen ? chosen_text
					                                        : other_text,
					                               alpha);
					const auto inset = close.width() * 0.3;
					const auto width = std::max(1.0, 1.3 * s);
					dc.draw_line({close.left + inset, close.top + inset}, {close.right - inset, close.bottom - inset},
					             glyph, width);
					dc.draw_line({close.right - inset, close.top + inset}, {close.left + inset, close.bottom - inset},
					             glyph, width);
				}

				if (chosen && focused) draw_keyboard_ring(dc, shape_bounds, page_look);
			}

			if (!_add.is_empty())
			{
				const auto a = _add.offset(origin);
				const auto box = a.inflate(-drawn::scaled(6, s), -drawn::scaled(6, s));
				if (enabled && (_hot_add || _pressed_add)) dc.draw_rounded_rect(box, hover_colour, drawn::scaled(5, s));
				const auto centre = a.center();
				const auto arm = std::max(3.0, 5.0 * s);
				const auto width = std::max(1.0, 1.4 * s);
				const auto c = core::color(other_text, alpha);
				dc.draw_line({centre.x - arm, static_cast<double>(centre.y)},
				             {centre.x + arm, static_cast<double>(centre.y)}, c, width);
				dc.draw_line({static_cast<double>(centre.x), centre.y - arm},
				             {static_cast<double>(centre.x), centre.y + arm}, c, width);
			}
		}
	};

	class drawn_tab_view final : public tab_view, public std::enable_shared_from_this<drawn_tab_view>
	{
	public:
		std::vector<tab_page> _pages;
		int _selected = -1;
		tab_events _events;
		std::shared_ptr<drawn_tab_strip> _strip;

		drawn_tab_view()
		{
			padding(0);
			margin(0);
		}

		void init(std::vector<tab_page> pages, const int selected, tab_events events, const tab_styles& styles)
		{
			_pages = std::move(pages);
			_events = std::move(events);
			_selected = _pages.empty() ? -1 : std::clamp(selected, 0, count() - 1);

			const auto weak = weak_from_this();
			tab_events strip_events;
			strip_events.selected = [weak](const int index)
			{
				if (const auto self = weak.lock()) self->show(index, true);
			};
			strip_events.close = [weak](const int index)
			{
				if (const auto self = weak.lock()) self->ask_to_close(index);
			};
			strip_events.add = [weak]
			{
				if (const auto self = weak.lock(); self && self->_events.add) self->_events.add();
			};

			_strip = std::make_shared<drawn_tab_strip>(titles(), _selected, std::move(strip_events), styles);
			show_selected();
		}

		[[nodiscard]] int count() const { return static_cast<int>(_pages.size()); }

		[[nodiscard]] element_ptr content(const int index) const
		{
			return index >= 0 && index < count() ? _pages[static_cast<size_t>(index)].content : element_ptr{};
		}

		[[nodiscard]] std::vector<std::string> titles() const
		{
			std::vector<std::string> result;
			result.reserve(_pages.size());
			for (const auto& p : _pages) result.push_back(p.title);
			return result;
		}

		void show_selected() const
		{
			for (auto i = 0; i < count(); ++i)
				if (const auto& c = _pages[static_cast<size_t>(i)].content) c->is_visible(i == _selected);
		}

		// Whether the control with the keyboard is on a page.
		[[nodiscard]] bool holds_keyboard(const element_ptr& page) const
		{
			const auto in = _strip->input();
			const auto focused = in ? in->focused() : control_ptr{};
			if (!page || !focused) return false;

			auto found = false;
			walk_tree(page, {}, true, [&found, &focused](element& e, core::pointi, bool, bool)
			{
				if (&e == focused.get()) found = true;
			});
			return found;
		}

		// The pages shown changed: what goes away gives the keyboard to the strip - or, to a strip that takes none,
		// back to the window - and the window lays them out.
		void changed(const bool keyboard_was_on_page) const
		{
			if (keyboard_was_on_page)
			{
				if (_strip->can_focus()) _strip->focus();
				else if (const auto in = _strip->input()) in->clear_focus();
			}
			_strip->invalidate_layout();
		}

		void show(const int index, const bool by_user)
		{
			if (index < 0 || index >= count()) return;
			_strip->select(index);
			if (index == _selected) return;

			const auto keyboard_was_on_page = holds_keyboard(content(_selected));
			_selected = index;
			show_selected();
			changed(keyboard_was_on_page);
			if (!by_user) return;
			if (const auto selected = _events.selected) selected(index);
		}

		void ask_to_close(const int index)
		{
			if (const auto close = _events.close) close(index);
			else remove(index);
		}

		void remove(const int index)
		{
			if (index < 0 || index >= count()) return;
			const auto keyboard_was_on_page = holds_keyboard(content(index));
			_pages.erase(_pages.begin() + index);
			if (index < _selected) --_selected;
			else if (index == _selected) _selected = std::min(index, count() - 1);
			show_selected();
			_strip->set_tabs(titles(), _selected);
			changed(keyboard_was_on_page);
		}

		void add(tab_page added)
		{
			_pages.push_back(std::move(added));
			if (_selected < 0) _selected = 0;
			show_selected();
			_strip->set_tabs(titles(), _selected);
			changed(false);
		}

		void title(const int index, const std::string_view text)
		{
			if (index < 0 || index >= count()) return;
			_pages[static_cast<size_t>(index)].title = text;
			_strip->set_tabs(titles(), _selected);
			changed(false);
		}

		// element

		core::sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			const auto strip = _strip->measure(mc, width_limit);
			core::sizei tallest;

			for (const auto& p : _pages)
			{
				if (!p.content) continue;
				const auto porch = p.content->porch() * mc.scale_factor;
				const auto extent = p.content->measure(mc, std::max(0, width_limit - porch.cx * 2));
				tallest.cx = std::max(tallest.cx, extent.cx + porch.cx * 2);
				tallest.cy = std::max(tallest.cy, extent.cy + porch.cy * 2);
			}

			return {std::max(strip.cx, tallest.cx), strip.cy + tallest.cy};
		}

		void layout(render::measure_context& mc, const core::recti bounds_in) override
		{
			bounds = bounds_in;
			const auto strip_height = std::min(bounds.height(), _strip->measure(mc, bounds.width()).cy);
			_strip->layout(mc, {bounds.left, bounds.top, bounds.right, bounds.top + strip_height});

			if (const auto shown = content(_selected))
			{
				const auto porch = shown->porch() * mc.scale_factor;
				shown->layout(mc, core::recti(bounds.left, bounds.top + strip_height, bounds.right, bounds.bottom)
				                      .inflate(-porch.cx, -porch.cy));
			}
		}

		void visit_children(const std::function<void(const element_ptr&)>& visit) const override
		{
			visit(_strip);
			for (const auto& p : _pages)
				if (p.content) visit(p.content);
		}

		void dispatch_event(const element_event& event) override
		{
			visit_children([&event](const element_ptr& c) { c->dispatch_event(event); });
		}

		void hover(interaction_context& ic) override
		{
			if (const auto shown = content(_selected)) shown->hover(ic);
		}

		void tooltip(hover_bubble& hover, const core::pointi loc, const core::pointi element_offset) const override
		{
			const auto shown = content(_selected);
			if (shown && shown->is_visible() && shown->bounds.offset(element_offset).contains(loc))
				shown->tooltip(hover, loc, element_offset);
		}

		bool key_from_within(const char32_t key, const platform::key_state keys) override
		{
			if (!keys.control || keys.alt) return false;
			if (key == platform::keys::TAB) return _strip->step_round(keys.shift ? -1 : 1);
			if (key == platform::keys::NEXT) return _strip->step_round(1);
			if (key == platform::keys::PRIOR) return _strip->step_round(-1);
			return false;
		}
	};
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What an owner asks of them, reaching their one implementation directly
///////////////////////////////////////////////////////////////////////////////////////////////////

void ui::tab_strip::tabs(std::vector<std::string> titles, const int selected)
{
	auto* const c = static_cast<drawn_tab_strip*>(this);
	const auto& s = c->_styles;
	// A strip as wide as its tabs is measured again: one of tabs as wide as their titles when a title changes, one of
	// tabs of a width when there are more or fewer.
	const auto remeasure = !s.fill && (s.max_tab_width > 0 ? titles.size() != c->_titles.size() : titles != c->_titles);
	c->set_tabs(std::move(titles), selected);
	if (remeasure) c->invalidate_layout();
}

const std::vector<std::string>& ui::tab_strip::titles() const
{
	return static_cast<const drawn_tab_strip*>(this)->_titles;
}

int ui::tab_strip::selected() const
{
	return static_cast<const drawn_tab_strip*>(this)->_selected;
}

void ui::tab_strip::select(const int index)
{
	static_cast<drawn_tab_strip*>(this)->select(index);
}

const ui::tab_styles& ui::tab_strip::styles() const
{
	return static_cast<const drawn_tab_strip*>(this)->_styles;
}

void ui::tab_strip::styles(const tab_styles& value)
{
	auto* const c = static_cast<drawn_tab_strip*>(this);
	if (c->_styles == value) return;
	c->_styles = value;
	c->traits.focus_on_click = value.takes_keyboard;
	c->_arranged = false;
	c->invalidate();
}

core::recti ui::tab_strip::tab_bounds(const int index) const
{
	const auto* const c = static_cast<const drawn_tab_strip*>(this);
	c->rearrange();
	if (index < 0 || index >= static_cast<int>(c->_places.size())) return {};
	return c->in_frame(c->_places[static_cast<size_t>(index)].tab);
}

core::recti ui::tab_strip::close_bounds(const int index) const
{
	const auto* const c = static_cast<const drawn_tab_strip*>(this);
	c->rearrange();
	if (index < 0 || index >= static_cast<int>(c->_places.size())) return {};
	return c->in_frame(c->_places[static_cast<size_t>(index)].close);
}

core::recti ui::tab_strip::add_bounds() const
{
	const auto* const c = static_cast<const drawn_tab_strip*>(this);
	c->rearrange();
	return c->in_frame(c->_add);
}

int ui::tab_view::selected() const
{
	return static_cast<const drawn_tab_view*>(this)->_selected;
}

void ui::tab_view::select(const int index)
{
	static_cast<drawn_tab_view*>(this)->show(index, false);
}

size_t ui::tab_view::size() const
{
	return static_cast<const drawn_tab_view*>(this)->_pages.size();
}

ui::element_ptr ui::tab_view::page(const int index) const
{
	return static_cast<const drawn_tab_view*>(this)->content(index);
}

void ui::tab_view::add(tab_page added)
{
	static_cast<drawn_tab_view*>(this)->add(std::move(added));
}

void ui::tab_view::remove(const int index)
{
	static_cast<drawn_tab_view*>(this)->remove(index);
}

void ui::tab_view::title(const int index, const std::string_view text)
{
	static_cast<drawn_tab_view*>(this)->title(index, text);
}

ui::tab_strip_ptr ui::tab_view::strip() const
{
	return static_cast<const drawn_tab_view*>(this)->_strip;
}

ui::tab_strip_ptr ui::make_tab_strip(std::vector<std::string> titles, const int selected, tab_events events,
                                     const tab_styles& styles)
{
	return std::make_shared<drawn_tab_strip>(std::move(titles), selected, std::move(events), styles);
}

ui::tab_view_ptr ui::detail::make_tab_view(std::vector<tab_page> pages, const int selected, tab_events events,
                                           const tab_styles& styles)
{
	auto view = std::make_shared<drawn_tab_view>();
	view->init(std::move(pages), selected, std::move(events), styles);
	return view;
}

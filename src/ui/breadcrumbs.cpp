// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Laying out, drawing and pressing the parts of a breadcrumb trail.

#include "libdesktop/ui.h"
#include "libdesktop/ui/breadcrumbs.h"
#include "libdesktop/ui/elements.h"
#include "libdesktop/ui/text/table_layout.h"

namespace ui
{
	namespace
	{
		// Drawn in the text's own face where the application gives no glyph
		constexpr std::string_view separator_text = "\xE2\x80\xBA";
		constexpr std::string_view overflow_text = "\xE2\x80\xA6";

		core::color solid(const core::color32 c, const float alpha = 1.0f)
		{
			return {c, alpha};
		}
	}

	breadcrumbs::breadcrumbs(events e) : _events(std::move(e))
	{
		// A press opens a pick or the box and leaves the keyboard where it was until then
		traits.focus_on_click = false;
	}

	void breadcrumbs::crumbs(std::vector<crumb> value)
	{
		_crumbs = std::move(value);
		_hot = -1;
		if (auto* const mc = metrics()) arrange(*mc);
		invalidate();
	}

	void breadcrumbs::cue(std::string text)
	{
		_cue = std::move(text);
		invalidate();
	}

	void breadcrumbs::hint(std::string text)
	{
		_hint = std::move(text);
		if (auto* const mc = metrics()) arrange(*mc);
		invalidate();
	}

	core::recti breadcrumbs::crumb_bounds(const size_t index) const
	{
		return index < _bounds.size() ? _bounds[index] : core::recti{};
	}

	core::sizei breadcrumbs::measure_content(render::measure_context& mc, const int width_limit) const
	{
		return {width_limit, mc.text_line_height(render::font_face::dialog) + mc.padding2 * 2};
	}

	void breadcrumbs::on_placed(render::measure_context& mc)
	{
		arrange(mc);
	}

	void breadcrumbs::arrange(render::measure_context& mc)
	{
		const auto& glyphs = chrome_icons();
		const auto gap = mc.padding2;
		const auto font = render::font_face::dialog;
		const auto measure = [&](const std::string_view text)
		{
			return mc.measure_text(text, font, render::text_style::single_line, 100000).cx;
		};

		_bounds.assign(_crumbs.size(), {});
		_separators.assign(_crumbs.size(), {});
		_overflow = {};
		_hint_bounds = {};
		_hidden = 0;
		_leading = glyphs.search != icon_index{}
		               ? core::recti(bounds.left + gap / 2, bounds.top, bounds.left + gap / 2 + mc.icon_cxy + gap,
		                             bounds.bottom)
		               : core::recti(bounds.left, bounds.top, bounds.left + gap, bounds.bottom);
		if (bounds.is_empty()) return;

		const auto separator = glyphs.chevron != icon_index{} ? mc.icon_cxy : measure(separator_text) + gap;
		std::vector<int> widths;
		widths.reserve(_crumbs.size());
		auto total = 0;

		for (size_t i = 0; i < _crumbs.size(); ++i)
		{
			widths.push_back(measure(_crumbs[i].text) + gap);
			total += widths.back() + (i > 0 ? separator : 0);
		}

		const auto left = _leading.right;
		auto right = bounds.right - gap;

		// The hint gives way before any part does
		if (!_hint.empty())
		{
			const auto width = measure(_hint);
			if (width + gap * 4 < bounds.width() / 3 && total <= right - width - gap - left)
			{
				_hint_bounds = core::recti(right - width, bounds.top, right, bounds.bottom);
				right = _hint_bounds.left - gap;
			}
		}

		if (_crumbs.empty()) return;

		// The parts nearest the root give way first, behind one that lists them
		const auto space = right - left;
		const auto overflow = (glyphs.more != icon_index{} ? mc.icon_cxy : measure(overflow_text) + gap) + separator;

		while (_hidden + 1 < _crumbs.size() && total > space - (_hidden ? overflow : 0))
		{
			total -= widths[_hidden] + separator;
			++_hidden;
		}

		const auto top = bounds.top + 2;
		const auto bottom = bounds.bottom - 2;
		auto x = left;

		if (_hidden)
		{
			_overflow = core::recti(x, top, x + overflow - separator, bottom);
			x = _overflow.right + separator;
		}

		for (auto i = _hidden; i < _crumbs.size() && x < right; ++i)
		{
			if (i > _hidden)
			{
				_separators[i] = core::recti(x, top, std::min(right, x + separator), bottom);
				x = _separators[i].right;
			}

			const auto width = std::min(widths[i], std::max(0, right - x));
			_bounds[i] = core::recti(x, top, x + width, bottom);
			x = _bounds[i].right;
		}
	}

	void breadcrumbs::paint(render::draw_context& dc, bool) const
	{
		const auto& glyphs = chrome_icons();
		const auto background = style::colors.edit_background;
		const auto text = style::colors.edit_text;
		const auto dim = core::lerp(text, background, 0.45f);
		const auto hover = core::lerp(background, text, 0.15f);
		const auto font = render::font_face::dialog;
		const auto line = dc.text_line_height(font);
		const auto centred = [&](const core::recti r)
		{
			const auto top = r.top + (r.height() - line) / 2;
			return core::recti(r.left, top, r.right, top + line);
		};
		const auto glyph = [&](const icon_index icon, const std::string_view fallback, const core::recti r,
		                       const core::color32 c, const render::font_face face)
		{
			if (icon != icon_index{}) draw_icon(dc, icon, r, solid(c), {}, face);
			else dc.draw_text(fallback, centred(r), font, render::text_style::single_line_center, solid(c), {});
		};

		dc.draw_rounded_rect(bounds, solid(background), dc.padding1);
		if (glyphs.search != icon_index{}) draw_icon(dc, glyphs.search, _leading, solid(dim), {});

		if (_crumbs.empty() && !_cue.empty())
		{
			const auto r = core::recti(_leading.right, bounds.top,
			                           _hint_bounds.is_empty() ? bounds.right - dc.padding2 : _hint_bounds.left,
			                           bounds.bottom);
			dc.draw_text(table_layout::fit_text(dc, _cue, r.width(), font), centred(r), font,
			             render::text_style::single_line, solid(dim), {});
		}

		if (!_overflow.is_empty())
		{
			if (_hot == -2) dc.draw_rounded_rect(_overflow, solid(hover), dc.padding1);
			glyph(glyphs.more, overflow_text, _overflow, dim, render::font_face::icons);
		}

		for (auto i = _hidden; i < _crumbs.size(); ++i)
		{
			const auto& r = _bounds[i];
			if (r.is_empty()) continue;

			if (!_separators[i].is_empty())
				glyph(glyphs.chevron, separator_text, _separators[i], dim, render::font_face::small_icons);
			if (_hot == static_cast<int>(i)) dc.draw_rounded_rect(r, solid(hover), dc.padding1);

			if (r.width() > dc.padding2)
			{
				// The last part is where things are, so it reads brightest
				const auto c = i + 1 == _crumbs.size() ? text : core::lerp(text, background, 0.2f);
				dc.draw_text(table_layout::fit_text(dc, _crumbs[i].text, r.width(), font), centred(r), font,
				             render::text_style::single_line_center, solid(c), {});
			}
		}

		if (!_hint_bounds.is_empty())
			dc.draw_text(_hint, centred(_hint_bounds), font, render::text_style::single_line_far, solid(dim), {});
	}

	int breadcrumbs::crumb_at(const core::pointi loc) const
	{
		if (_overflow.contains(loc)) return -2;

		for (auto i = _hidden; i < _bounds.size(); ++i)
			if (_bounds[i].contains(loc)) return static_cast<int>(i);

		return -1;
	}

	void breadcrumbs::on_pointer_move(const platform::pointer_event& e)
	{
		const auto hot = crumb_at(e.loc);
		if (hot == _hot) return;
		_hot = hot;
		invalidate();
	}

	void breadcrumbs::on_pointer_leave(const platform::pointer_event& /*e*/)
	{
		if (_hot == -1) return;
		_hot = -1;
		invalidate();
	}

	platform::cursor breadcrumbs::cursor_at(const core::pointi loc) const
	{
		return crumb_at(loc) != -1 ? platform::cursor::normal : platform::cursor::text_select;
	}

	void breadcrumbs::on_pointer_down(const platform::pointer_event& e)
	{
		press(e.loc);
	}

	void breadcrumbs::press(const core::pointi loc)
	{
		const auto at = crumb_at(loc);

		if (at == -2) show_hidden();
		else if (at >= 0 && _events.pressed)
			_events.pressed(static_cast<size_t>(at), _bounds[static_cast<size_t>(at)].offset(screen_offset()));
		else if (at == -1 && _events.edit) _events.edit();
	}

	void breadcrumbs::show_hidden()
	{
		const auto input = this->input();
		if (!input) return;

		std::vector<command_ptr> rows;
		const auto anchor = _overflow.offset(screen_offset());

		for (size_t i = 0; i < _hidden && i < _crumbs.size(); ++i)
		{
			auto row = std::make_shared<command>();
			// A name's & is its own in a menu, not a marked letter.
			row->text = escape_mnemonic(_crumbs[i].text);
			row->icon = _crumbs[i].icon;
			row->invoke = [weak = std::weak_ptr(std::static_pointer_cast<breadcrumbs>(shared_from_this())), i, anchor]
			{
				if (const auto self = weak.lock(); self && self->_events.pressed) self->_events.pressed(i, anchor);
			};
			rows.push_back(std::move(row));
		}

		if (!rows.empty()) input->track_menu(anchor, rows);
	}
}

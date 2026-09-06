// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Laying out, drawing and working the rows of a completion list, and the popup that shows it under a
// control.

#include "libdesktop/ui.h"
#include "libdesktop/ui/completion_box.h"
#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/text/table_layout.h"

namespace ui
{
	namespace
	{
		// One detent of the wheel scrolls this many rows
		constexpr int wheel_rows = 3;

		core::color solid(const core::color32 c, const float alpha)
		{
			return {c, alpha};
		}

		// The spans that fall inside text as shown: a fitted text ends sooner than the text the spans were found in
		void add_highlights(std::vector<render::text_highlight_t>& out, const std::vector<core::fuzzy::span>& spans,
		                    const size_t length, const core::color c)
		{
			out.clear();

			for (const auto& s : spans)
			{
				if (s.offset >= length) break;
				out.push_back({s.offset, std::min<uint32_t>(s.length, static_cast<uint32_t>(length - s.offset)), c});
			}
		}
	}

	completion_list::completion_list(options o) : _options(std::move(o))
	{
		padding = {0, 0};
		margin = {0, 0};
	}

	core::color32 completion_list::color(const core::color32 chosen, const core::color32 palette) const
	{
		return chosen != 0 ? chosen : palette;
	}

	void completion_list::show(completion_results results)
	{
		_results = std::move(results);
		_hovered = -1;
		_top = 0;
		_busy = false;
		_icons = std::ranges::any_of(_results.items, [](const completion_item& i) { return i.icon != icon_index{}; });

		const auto count = static_cast<int>(_results.items.size());
		if (_results.selected >= 0 && _results.selected < count) _selected = _results.selected;
		else _selected = _options.auto_select_first && count > 0 ? 0 : -1;

		reveal(_selected);
	}

	void completion_list::clear()
	{
		_results = {};
		_selected = -1;
		_hovered = -1;
		_top = 0;
		_busy = false;
		_icons = false;
	}

	const completion_item* completion_list::selected_item() const
	{
		return _selected >= 0 && _selected < static_cast<int>(_results.items.size())
		           ? &_results.items[static_cast<size_t>(_selected)]
		           : nullptr;
	}

	void completion_list::select(const int row)
	{
		_selected = std::clamp(row, -1, static_cast<int>(_results.items.size()) - 1);
		reveal(_selected);
	}

	void completion_list::step(const int delta, const bool wrap)
	{
		const auto count = static_cast<int>(_results.items.size());
		if (count == 0 || delta == 0) return;

		if (_selected < 0) _selected = delta > 0 ? 0 : count - 1;
		else if (wrap) _selected = ((_selected + delta) % count + count) % count;
		else _selected = std::clamp(_selected + delta, 0, count - 1);

		reveal(_selected);
	}

	void completion_list::page(const int delta)
	{
		const auto count = static_cast<int>(_results.items.size());
		if (count == 0 || delta == 0) return;

		const auto rows = std::max(1, rows_visible() - 1);
		_selected = std::clamp(std::max(_selected, 0) + delta * rows, 0, count - 1);
		reveal(_selected);
	}

	bool completion_list::hover(const int row)
	{
		if (row == _hovered) return false;
		_hovered = row;
		return true;
	}

	int completion_list::rows_visible() const
	{
		return std::min(static_cast<int>(_results.items.size()), static_cast<int>(_options.rows_shown));
	}

	void completion_list::scroll_to(const int row)
	{
		_top = std::clamp(row, 0, std::max(0, static_cast<int>(_results.items.size()) - rows_visible()));
	}

	void completion_list::reveal(const int row)
	{
		if (row < 0) return;
		const auto rows = rows_visible();
		if (row < _top) scroll_to(row);
		else if (row >= _top + rows) scroll_to(row - rows + 1);
	}

	int completion_list::row_height(render::measure_context& mc) const
	{
		return mc.text_line_height(_options.font) + mc.padding1 * 2;
	}

	int completion_list::height(render::measure_context& mc) const
	{
		const auto border = std::max(1, core::round(mc.scale_factor));
		return border * 2 + std::max(1, rows_visible()) * row_height(mc);
	}

	core::sizei completion_list::measure(render::measure_context& mc, const int width_limit) const
	{
		return {width_limit, height(mc)};
	}

	void completion_list::layout(render::measure_context& mc, const core::recti bounds_in)
	{
		bounds = bounds_in;
		_row_height = row_height(mc);
		_border = std::max(1, core::round(mc.scale_factor));
		scroll_to(_top);
	}

	core::recti completion_list::row_bounds(const int row) const
	{
		if (row < _top || row >= _top + rows_visible() || _row_height <= 0) return {};
		const auto y = bounds.top + _border + (row - _top) * _row_height;
		return {bounds.left + _border, y, bounds.right - _border, y + _row_height};
	}

	int completion_list::row_at(const core::pointi loc) const
	{
		if (_row_height <= 0 || !bounds.contains(loc)) return -1;
		const auto y = loc.y - bounds.top - _border;
		if (y < 0) return -1;
		const auto row = _top + y / _row_height;
		return row < _top + rows_visible() ? row : -1;
	}

	bool completion_list::wheel(const core::pointi loc, const core::pointi element_offset, const int delta)
	{
		if (!bounds.offset(element_offset).contains(loc)) return false;
		if (const auto steps = platform::accumulate_wheel_steps(_wheel, delta); steps != 0)
			scroll_to(_top - steps * wheel_rows);
		return true;
	}

	void completion_list::render(render::draw_context& dc, const core::pointi element_offset) const
	{
		const auto alpha = dc.colors.alpha;
		const auto area = bounds.offset(element_offset);
		const auto background = color(_options.background, style::colors.menu_background);
		const auto text = color(_options.text, style::colors.menu_text);
		const auto edge = core::lerp(background, text, 0.25f);

		dc.draw_rect(area, solid(background, alpha));
		dc.draw_border(area.inflate(-_border), area, solid(edge, alpha), solid(edge, alpha));

		if (_results.items.empty())
		{
			const auto& message = _busy                      ? _options.busy_message
			                      : _results.message.empty() ? _options.no_results_message
			                                                 : _results.message;
			const auto line = dc.text_line_height(_options.font);
			const auto top = area.top + _border + (_row_height - line) / 2;
			const auto dim = color(_options.dim_text, core::lerp(text, background, 0.4f));
			dc.draw_text(message, {area.left + dc.padding2, top, area.right - dc.padding2, top + line}, _options.font,
			             render::text_style::single_line, solid(dim, alpha), {});
		}
		else
		{
			const auto last = std::min(static_cast<int>(_results.items.size()), _top + rows_visible());

			for (auto i = _top; i < last; ++i)
			{
				const auto& item = _results.items[static_cast<size_t>(i)];
				const auto new_section = !item.section.empty() &&
				                         (i == 0 || _results.items[static_cast<size_t>(i) - 1].section != item.section);
				draw_row(dc, item, row_bounds(i).offset(element_offset), i == _selected, i == _hovered, new_section,
				         i == 0);
			}

			// Where the rows shown are among them all
			if (static_cast<int>(_results.items.size()) > rows_visible())
			{
				const auto track_top = area.top + _border;
				const auto track = rows_visible() * _row_height;
				const auto count = static_cast<int>(_results.items.size());
				const auto thumb = std::max(_row_height / 2, track * rows_visible() / count);
				const auto y = track_top + (track - thumb) * _top / std::max(1, count - rows_visible());
				const auto width = std::max(2, dc.padding1 - 1);
				dc.draw_rect({area.right - _border - width, y, area.right - _border, y + thumb},
				             solid(core::lerp(background, text, 0.35f), alpha));
			}
		}

		// Answers still being found for what was typed last
		if (_busy)
		{
			const auto accent = color(_options.selection, style::colors.view_selected_background);
			dc.draw_rect({area.left + _border, area.top + _border, area.right - _border,
			              area.top + _border + std::max(2, core::round(2 * dc.scale_factor))},
			             solid(accent, alpha));
		}
	}

	void completion_list::draw_row(render::draw_context& dc, const completion_item& item, const core::recti row,
	                               const bool selected, const bool hovered, const bool new_section,
	                               const bool first) const
	{
		const auto alpha = dc.colors.alpha;
		const auto background = color(_options.background, style::colors.menu_background);
		const auto selection = color(_options.selection, style::colors.view_selected_background);
		const auto plain = color(_options.text, style::colors.menu_text);
		const auto fill = selected ? selection : hovered ? core::lerp(background, plain, 0.1f) : background;
		const auto text = selected ? style::colors.dialog_selected_text : plain;
		const auto dim = selected ? core::lerp(text, fill, 0.25f)
		                          : color(_options.dim_text, core::lerp(plain, background, 0.4f));
		// On a selected row the match is lightened towards the row's text, to read against the selection
		const auto match = color(_options.match, style::colors.match_text);
		const auto highlight = selected ? core::lerp(match, text, 0.45f) : match;
		const auto font = _options.font;
		const auto pad = dc.padding2;
		const auto line = dc.text_line_height(font);
		const auto top = row.top + (row.height() - line) / 2;
		const auto text_rect = [&](const int left, const int right)
		{
			return core::recti(left, top, right, top + line);
		};

		if (selected || hovered) dc.draw_rect(row, solid(fill, alpha));
		if (new_section && !first)
			dc.draw_rect({row.left, row.top, row.right, row.top + std::max(1, core::round(dc.scale_factor))},
			             solid(core::lerp(background, plain, 0.25f), alpha));

		auto x = row.left + pad;
		auto right = row.right - pad;

		if (_icons)
		{
			const core::recti box(x, row.top, x + dc.icon_cxy, row.bottom);
			if (item.icon != icon_index{}) draw_icon(dc, item.icon, box, solid(dim, alpha), {});
			x = box.right + pad;
		}

		const auto draw_trailing = [&](const std::string& value)
		{
			if (value.empty()) return;
			const auto width = dc.measure_text(value, font, render::text_style::single_line, right - x).cx;
			if (width + pad > right - x) return;
			dc.draw_text(value, text_rect(right - width, right), font, render::text_style::single_line,
			             solid(dim, alpha), {});
			right -= width + pad * 2;
		};

		draw_trailing(item.detail);
		if (new_section) draw_trailing(item.section);

		// The text keeps what room it needs, and the description has what is left
		const auto draw_matched = [&](const std::string& value, const std::vector<core::fuzzy::span>& spans,
		                              const core::color32 c, const int left, const int limit) -> int
		{
			if (value.empty() || limit <= left) return 0;
			const auto width = dc.measure_text(value, font, render::text_style::single_line, 100000).cx;
			const auto fits = width <= limit - left;
			const auto shown = fits ? std::string() : table_layout::fit_text(dc, value, limit - left, font);
			const std::string_view drawn = fits ? std::string_view(value) : std::string_view(shown);
			add_highlights(_highlights, spans, drawn.size(), solid(highlight, alpha));
			const auto used = fits ? width : limit - left;
			dc.draw_text(drawn, _highlights, text_rect(left, left + used), font, render::text_style::single_line,
			             solid(c, alpha), {});
			return used;
		};

		const auto used = draw_matched(item.text, item.text_spans, text, x, right);
		if (!item.description.empty())
			draw_matched(item.description, item.description_spans, dim, x + used + pad, right);
	}

	completion_popup::completion_popup(completion_list& list, events e) : _list(list), _events(std::move(e))
	{
	}

	completion_popup::~completion_popup()
	{
		if (_frame) _frame->destroy();
	}

	core::recti completion_popup::frame_place(const control& anchor, render::measure_context& mc,
	                                          const int min_width) const
	{
		const auto box = anchor.frame_bounds();
		const auto width = std::max(box.width(), core::round(min_width * mc.scale_factor));
		const auto left = box.center().x - width / 2;
		return {left, box.bottom, left + width, box.bottom + _list.height(mc)};
	}

	core::recti completion_popup::place(const control& anchor, const int min_width) const
	{
		auto* const mc = anchor.metrics();
		const auto screen = anchor.window_bounds();
		if (!mc || screen.is_empty()) return {};

		// Where it is under the anchor in the frame, on screen
		const auto box = anchor.frame_bounds();
		auto r = frame_place(anchor, *mc, min_width).offset(screen.left - box.left, screen.top - box.top);

		if (const auto work = platform::desktop_bounds(true); !work.is_empty())
		{
			const auto height = r.height();
			if (r.bottom > work.bottom && screen.top - height >= work.top)
				r = core::recti(r.left, screen.top - height, r.right, screen.top);
			if (r.right > work.right) r = r.offset(work.right - r.right, 0);
			if (r.left < work.left) r = r.offset(work.left - r.left, 0);
		}

		return r;
	}

	void completion_popup::show(const control& anchor, const int min_width)
	{
		auto* const host = anchor.host();
		if (!host) return;

		if (!_frame)
			_frame = host->create_popup(*this, {style::colors.menu_background, style::colors.menu_text,
			                                    style::colors.view_selected_background});
		if (!_frame) return;

		const auto r = place(anchor, min_width);
		if (r.is_empty()) return;

		_bounds = r;
		_visible = true;
		_frame->window_bounds(r, true);
		_frame->invalidate();
	}

	void completion_popup::refresh(const control& anchor, const int min_width)
	{
		if (!_visible || !_frame) return;

		if (const auto r = place(anchor, min_width); !r.is_empty() && r != _bounds)
		{
			_bounds = r;
			_frame->window_bounds(r, true);
		}

		_frame->invalidate();
	}

	void completion_popup::hide()
	{
		if (_frame && _visible) _frame->show(false);
		_visible = false;
		_list.hover(-1);
	}

	void completion_popup::invalidate() const
	{
		if (_frame && _visible) _frame->invalidate();
	}

	void completion_popup::on_window_layout(render::measure_context& mc, const core::sizei extent,
	                                        const bool is_minimized)
	{
		if (!is_minimized) _list.layout(mc, core::recti(extent));
	}

	void completion_popup::on_window_paint(render::draw_context& dc)
	{
		_list.render(dc, {});
	}

	bool completion_popup::on_event(const frame_event& event)
	{
		return ui::dispatch(event,
		                    [this](const pointer_move_event& e)
		{
			if (_list.hover(_list.row_at(e.loc))) invalidate();
		},
		                    [this](const pointer_leave_event&)
		{
			if (_list.hover(-1)) invalidate();
		},
		                    [this](const pointer_down_event& e)
		{
			if (e.button != platform::pointer_button::left) return;
			if (const auto row = _list.row_at(e.loc); row >= 0 && _events.chosen) _events.chosen(row);
		}, [this](const wheel_event& e) -> bool
		{
			if (e.axis != platform::wheel_axis::vertical) return false;
			const auto handled = _list.wheel(e.loc, {}, e.delta);
			invalidate();
			return handled;
		});
	}
}

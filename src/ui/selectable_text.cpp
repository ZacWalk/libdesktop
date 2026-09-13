// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Implements selectable_text - wrapped text to read and select, its web and mail addresses links - and the
// selection the selectable texts of a panel share.

#include "libdesktop/ui/selectable_text.h"

#include "libdesktop/core/util.h"
#include "libdesktop/platform/shell.h"
#include "libdesktop/ui/list_selection.h"
#include "text_lines.h"

#include <algorithm>

namespace ui
{
	std::string selectable_texts::selected_text() const
	{
		const auto start = std::min(selection_start(), text.size());
		const auto end = std::min(selection_end(), text.size());
		return text.substr(start, end - start);
	}

	void selectable_texts::select(const std::string_view n, const std::string_view t, const size_t from,
	                              const size_t to)
	{
		if (name != n) name = n;
		if (text != t) text = t;
		anchor = from;
		caret = to;
		focused = true;
	}

	void selectable_texts::select_all() noexcept
	{
		anchor = 0;
		caret = text.size();
	}

	bool selectable_texts::release() noexcept
	{
		const auto had = focused;
		focused = false;
		return had;
	}

	bool selectable_texts::clear() noexcept
	{
		const auto had = has_selection();
		anchor = caret;
		return had;
	}

	// The text shaped a paragraph at a time for the scale it was shaped at, and wrapped to the width laid out last.
	struct selectable_text::laid_out_lines
	{
		double scale = 0.0;
		int line_height = 1;
		int baseline = 0;
		std::vector<detail::shaped_paragraph> paragraphs;
		int width = -1;
		std::vector<detail::text_line> lines;
	};

	namespace
	{
		// The pointer over a selectable text: over one of its links, which a click opens, or over the text around
		// them, which a press puts the caret in and a drag selects. A drag that starts on a link selects too.
		class selectable_text_controller final : public controller
		{
			selectable_text& _text;
			core::pointi _element_offset;
			int _link = -1;
			int _pressed_link = -1;
			bool _tracking = false;
			bool _dragging = false;

			void invalidate() const { _host.invalidate_element(_text); }

			void released() noexcept override
			{
				if (_link >= 0 && _text.hot_link() == _link)
				{
					_text.hot_link(-1);
					invalidate();
				}
			}

			void extend_to(const core::pointi loc)
			{
				const auto at = _text.offset_at(loc, _element_offset);
				const auto& texts = *_text.texts();
				if (_text.holds_selection() && texts.caret == at) return;
				_text.select(_text.holds_selection() ? texts.anchor : at, at);
				invalidate();
			}

			void stop()
			{
				_tracking = false;
				_dragging = false;
				_pressed_link = -1;
			}

		public:
			selectable_text_controller(element_host& host, selectable_text& text, const core::pointi element_offset,
			                           const core::recti bounds, const int link) :
				controller(host, text, bounds), _text(text), _element_offset(element_offset), _link(link)
			{
			}

			platform::cursor cursor() const override
			{
				return _link >= 0 && !_dragging ? platform::cursor::link : platform::cursor::text_select;
			}

			bool on_event(const controller_event& event) override
			{
				return dispatch(
					event,
					[this](const pointer_move_event& e)
				{
					_last_loc = e.loc;

					if (!_tracking)
					{
						if (_text.hot_link() != _link)
						{
							_text.hot_link(_link);
							invalidate();
						}
						return;
					}

					if (!_dragging && is_drag(_start_loc, e.loc))
					{
						_dragging = true;
						_text.hot_link(-1);
					}

					if (_dragging) extend_to(e.loc);
				},
					[this](const pointer_down_event& e)
				{
					if (e.button != platform::pointer_button::left) return;
					const auto at = _text.offset_at(e.loc, _element_offset);
					// Shift extends what is selected from where it was anchored, as in a text field, and opens nothing.
					const auto extend = e.keys.shift && _text.holds_selection();
					_text.select(extend ? _text.texts()->anchor : at, at);
					_tracking = true;
					_dragging = false;
					_pressed_link = e.keys.shift ? -1 : _link;
					invalidate();
				},
					[this](const pointer_up_event& e)
				{
					if (e.button != platform::pointer_button::left || !_tracking) return;
					const auto link = _pressed_link;
					const auto dragged = _dragging;
					stop();

					if (dragged) extend_to(e.loc);
					else if (link >= 0 && _text.link_at(e.loc, _element_offset) == link)
						_text.open_link(static_cast<size_t>(link));
				},
					// The word of the character under the pointer, not of the boundary nearest it: the right half of a
					// word's last letter is nearer the space after it.
					[this](const double_click_event& e)
				{
					if (e.button != platform::pointer_button::left) return;
					stop();
					_text.select_word(_text.offset_at(e.loc, _element_offset, true));
					invalidate();
				}, [this](const escape_event&) -> bool
				{
					if (!_tracking) return false;
					stop();
					return true;
				});
			}
		};
	}

	selectable_text::selectable_text(const std::string_view text, selectable_texts_ptr texts, std::string name,
	                                 const element_options& options, const render::font_face font) :
		element(options), _name(std::move(name)), _texts(std::move(texts)), _font(font)
	{
		set_content_kind(content_kind::selectable_text);
		_model.text(std::string(text));
		if (!_texts) _texts = std::make_shared<selectable_texts>();

		const auto& shown = _model.text();

		// Made again showing other text, it holds none of what was selected in what it showed.
		if (_texts->name == _name && _texts->text != shown)
		{
			_texts->text = shown;
			_texts->anchor = _texts->caret = 0;
		}

		for (const auto& r : core::url_ranges(shown))
			_links.push_back({r.start, r.end, shown.substr(r.start, r.end - r.start)});
	}

	selectable_text::~selectable_text() noexcept = default;

	bool selectable_text::holds_selection() const noexcept
	{
		return _texts->holds(_name, _model.text());
	}

	std::string selectable_text::selected_text() const
	{
		return holds_selection() ? _texts->selected_text() : std::string{};
	}

	void selectable_text::select(const size_t anchor, const size_t caret)
	{
		_texts->select(_name, _model.text(), _model.clamp_boundary(anchor), _model.clamp_boundary(caret));
	}

	void selectable_text::select_word(const size_t offset)
	{
		_model.select_word(offset);
		select(_model.anchor(), _model.caret());
	}

	void selectable_text::open_link(const size_t index) const
	{
		if (index >= _links.size()) return;
		if (_open) _open(_links[index].url);
		else platform::open(std::string_view(_links[index].url));
	}

	const selectable_text::laid_out_lines& selectable_text::laid_out(render::measure_context& mc, const int width) const
	{
		if (!_lines) _lines = std::make_unique<laid_out_lines>();
		auto& l = *_lines;

		if (l.paragraphs.empty() || l.scale != mc.scale_factor)
		{
			const auto& text = _model.text();
			const auto layout = mc.create_text_layout(_font);
			l.scale = mc.scale_factor;
			l.line_height = std::max(1, mc.text_line_height(_font));
			l.baseline = mc.text_baseline(_font);
			l.paragraphs.clear();
			l.width = -1;
			size_t start = 0;

			while (true)
			{
				const auto end = std::min(text.find('\n', start), text.size());
				l.paragraphs.emplace_back(detail::shape_paragraph(mc, layout, _font, _model, start, end));
				if (end >= text.size()) break;
				start = end + 1;
			}
		}

		if (l.width != width)
		{
			l.width = width;
			l.lines.clear();
			for (const auto& p : l.paragraphs) detail::wrap_paragraph(l.lines, _model.text(), p, width);
		}

		return l;
	}

	std::vector<core::recti> selectable_text::link_rects(const size_t index) const
	{
		std::vector<core::recti> result;
		if (!_lines || index >= _links.size()) return result;

		const auto& link = _links[index];
		const auto& l = *_lines;

		for (size_t i = 0; i < l.lines.size(); ++i)
		{
			const auto& line = l.lines[i];
			if (link.end <= line.start || link.start >= line.end) continue;

			const auto top = bounds.top + static_cast<int>(i) * l.line_height;
			const auto left = bounds.left + detail::x_of(line, std::max(link.start, line.start));
			const auto right = bounds.left + detail::x_of(line, std::min(link.end, line.end));
			if (right > left) result.emplace_back(left, top, right, top + l.line_height);
		}

		return result;
	}

	std::vector<core::recti> selectable_text::link_bounds() const
	{
		std::vector<core::recti> result;
		result.reserve(_links.size());

		for (size_t i = 0; i < _links.size(); ++i)
		{
			const auto pieces = link_rects(i);
			result.push_back(pieces.empty() ? core::recti{} : pieces.front());
		}

		return result;
	}

	int selectable_text::link_at(const core::pointi loc, const core::pointi element_offset) const
	{
		const auto at = loc - element_offset;

		for (size_t i = 0; i < _links.size(); ++i)
		{
			for (const auto& piece : link_rects(i))
			{
				if (piece.contains(at)) return static_cast<int>(i);
			}
		}

		return -1;
	}

	size_t selectable_text::offset_at(const core::pointi loc, const core::pointi element_offset,
	                                  const bool character) const
	{
		if (!_lines || _lines->lines.empty()) return 0;

		const auto& l = *_lines;
		const auto at = loc - element_offset - bounds.top_left();
		const auto line_index = at.y < 0 ? size_t{0}
		                                 : std::min(static_cast<size_t>(at.y / l.line_height), l.lines.size() - 1);
		const auto& line = l.lines[line_index];
		if (!character) return detail::offset_at(line, at.x);

		// The last boundary at or before x that starts a character on the line.
		size_t result = line.start;

		for (size_t i = 0; i + 1 < line.offsets.size(); ++i)
		{
			if (line.xs[i] > at.x) break;
			result = line.offsets[i];
		}

		return result;
	}

	core::sizei selectable_text::measure(render::measure_context& mc, const int width_limit) const
	{
		const auto& l = laid_out(mc, std::max(0, width_limit));
		const auto height = static_cast<int>(std::max(size_t{1}, l.lines.size())) * l.line_height;
		if (width_limit > 0) return {width_limit, height};

		auto widest = 0;
		for (const auto& line : l.lines) widest = std::max(widest, detail::text_width(line));
		return {widest, height};
	}

	void selectable_text::layout(render::measure_context& mc, const core::recti bounds_in)
	{
		bounds = bounds_in;
		laid_out(mc, bounds.width());
	}

	void selectable_text::render(render::draw_context& dc, const core::pointi element_offset) const
	{
		render_background(dc, element_offset);

		const auto& l = laid_out(dc, bounds.width());
		const std::string_view text = _model.text();
		const auto drawn = bounds.offset(element_offset);
		const auto alpha = dc.colors.alpha;
		const auto text_color = core::color(dc.colors.foreground, alpha);
		const auto link_color = core::color(link_foreground_color(), alpha);
		const auto selected = has_selection();
		const auto selection_start = selected ? _texts->selection_start() : 0;
		const auto selection_end = selected ? _texts->selection_end() : 0;
		// Without the keyboard the selection is shown dimmed, as a window without the focus shows its own.
		const auto selection_color = core::color(style::colors.dialog_selected_background,
		                                         _texts->focused ? alpha : alpha * 0.5f);
		const auto space = std::max(2, l.line_height / 4);
		const auto thickness = std::max(1, core::round(dc.scale_factor));
		const auto underline = std::clamp(l.baseline + thickness, 0, l.line_height - thickness);
		const auto* const hot = _hot_link >= 0 && static_cast<size_t>(_hot_link) < _links.size()
		                            ? &_links[static_cast<size_t>(_hot_link)]
		                            : nullptr;
		std::vector<render::text_highlight_t> highlights;

		for (size_t i = 0; i < l.lines.size(); ++i)
		{
			const auto& line = l.lines[i];
			const auto top = drawn.top + static_cast<int>(i) * l.line_height;

			// A line that wrapped ends where the next starts, which holds a selection starting there.
			if (selected && selection_start <= line.end && selection_end >= line.start &&
			    (line.paragraph_end || selection_start < line.end))
			{
				const auto left = drawn.left + detail::x_of(line, std::max(selection_start, line.start));
				auto right = drawn.left + detail::x_of(line, std::min(selection_end, line.end));
				// A selection running on past the end of the line shows that it takes the break.
				if (selection_end > line.end) right += space;
				if (right > left) dc.draw_rect({left, top, right, top + l.line_height}, selection_color);
			}

			if (line.end > line.start)
			{
				highlights.clear();

				for (const auto& link : _links)
				{
					if (link.end <= line.start || link.start >= line.end) continue;
					const auto from = std::max(link.start, line.start);
					const auto to = std::min(link.end, line.end);
					highlights.push_back(
						{static_cast<uint32_t>(from - line.start), static_cast<uint32_t>(to - from), link_color});
				}

				const auto line_text = text.substr(line.start, line.end - line.start);
				const core::recti line_bounds{drawn.left, top, drawn.left + detail::text_width(line) + l.line_height,
				                              top + l.line_height};

				if (highlights.empty())
				{
					dc.draw_text(line_text, line_bounds, _font, render::text_style::single_line, text_color, {});
				}
				else
				{
					dc.draw_text(line_text, highlights, line_bounds, _font, render::text_style::single_line, text_color,
					             {});
				}
			}

			if (hot && hot->end > line.start && hot->start < line.end)
			{
				const auto left = drawn.left + detail::x_of(line, std::max(hot->start, line.start));
				const auto right = drawn.left + detail::x_of(line, std::min(hot->end, line.end));
				dc.draw_rect({left, top + underline, right, top + underline + thickness}, link_color);
			}
		}
	}

	void selectable_text::dispatch_event(const element_event& event)
	{
		if (event.type == element_event_type::dpi_changed) _lines.reset();
	}

	bool selectable_text::is_control_area(const core::pointi loc, const core::pointi element_offset) const
	{
		return is_visible() && bounds.contains(loc - element_offset);
	}

	controller_ptr selectable_text::controller_from_location(element_host& host, const core::pointi loc,
	                                                         const core::pointi element_offset, hit_test_context& ctx)
	{
		// Missed, it is cut from where the answer found holds - a tree's own, round the prose it shows - so the pointer
		// reaching it tests again.
		if (!is_visible() || !ctx.occluded(bounds.offset(element_offset))) return nullptr;

		auto region = bounds.offset(element_offset);
		const auto link = link_at(loc, element_offset);

		// Over a link the answer holds for the piece of it under the pointer; around them, until the pointer reaches
		// one.
		for (size_t i = 0; i < _links.size(); ++i)
		{
			for (const auto& piece : link_rects(i))
			{
				const auto piece_drawn = piece.offset(element_offset);
				if (link < 0) ctx.passed_over(piece_drawn);
				else if (static_cast<int>(i) == link && piece_drawn.contains(loc)) region = piece_drawn;
			}
		}

		return std::make_unique<selectable_text_controller>(host, *this, element_offset, region, link);
	}

	selectable_text_hit selectable_text_at(element& root, const core::pointi loc, const core::pointi offset)
	{
		if (!root.is_visible() || !root.bounds.offset(offset).contains(loc)) return {};
		if (root.element_content() == content_kind::selectable_text)
			return {static_cast<selectable_text*>(&root), offset};

		selectable_text_hit found;
		const auto children = offset + root.children_offset();

		root.visit_children([&](element& c)
		{
			if (!found) found = selectable_text_at(c, loc, children);
		});

		return found;
	}
}

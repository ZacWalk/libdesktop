// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The composition functions of compose.h, and the elements only they make: the room a spacer leaves, a line
// down a row, a stack of overlaid elements and a scrolled region.

#include "libdesktop/ui.h"
#include "libdesktop/ui/compose.h"
#include "controls_internal.h"

namespace
{
	// In logical units, as an edit in a drawn dialog is.
	constexpr int input_width = 160;
	constexpr int input_height = 34;
	constexpr int area_height = 96;
	constexpr int slider_height = 24;

	// Each radio_group's buttons are a group of their own, numbered apart from the small ids an application gives the
	// groups it makes itself.
	int next_radio_group()
	{
		static int next = 0x10000;
		return ++next;
	}

	// Room in a line: a fixed length along it, or what the line leaves.
	class spacer_element final : public ui::element
	{
	public:
		explicit spacer_element(const int length)
		{
			padding(0);
			if (length > 0) flex.basis = length;
			else flex.grow = 1.0f;
		}

		core::sizei measure(render::measure_context& /*mc*/, const int /*width_limit*/) const override { return {}; }
	};

	// A line down a row, drawn as divider_element draws one across a column.
	class vertical_rule final : public ui::element
	{
	public:
		vertical_rule() noexcept : element(ui::flex_item::stretch) {}

		core::sizei measure(render::measure_context& mc, const int /*width_limit*/) const override
		{
			return {mc.padding2, 0};
		}

		void render(render::draw_context& dc, const core::pointi element_offset) const override
		{
			const auto width = core::round(1.1 * dc.scale_factor);
			auto line = bounds.offset(element_offset);
			line.left = (line.left + line.right - width) / 2;
			line.right = line.left + width;
			dc.draw_rect(line, core::color(0x000000, dc.colors.alpha / 4.44f));
		}
	};

	// Elements over one another, the first at the back, each filling the stack or as large as it asks at the place
	// its alignment gives it.
	class stack_element final : public ui::elements
	{
		ui::flex_align _align;

	public:
		explicit stack_element(const ui::flex_align align) : _align(align)
		{
			padding(0);
			margin(0);
		}

		core::sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			const auto inset = flex_container.padding * mc.scale_factor;
			core::sizei largest;

			for (const auto& c : _children)
			{
				if (!c->is_visible()) continue;
				const auto porch = c->porch() * mc.scale_factor;
				const auto extent = c->measure(mc, std::max(0, width_limit - (inset.cx + porch.cx) * 2));
				largest.cx = std::max(largest.cx, extent.cx + porch.cx * 2);
				largest.cy = std::max(largest.cy, extent.cy + porch.cy * 2);
			}

			return {largest.cx + inset.cx * 2, largest.cy + inset.cy * 2};
		}

		void layout(render::measure_context& mc, const core::recti bounds_in) override
		{
			update_style_from_children();
			bounds = bounds_in;
			const auto inset = flex_container.padding * mc.scale_factor;

			for (const auto& c : _children)
			{
				if (!c->is_visible()) continue;
				const auto porch = c->porch() * mc.scale_factor;
				const auto slot = bounds.inflate(-inset.cx - porch.cx, -inset.cy - porch.cy);
				const auto align = c->flex.align_self != ui::flex_align::automatic ? c->flex.align_self : _align;

				if (align == ui::flex_align::stretch || align == ui::flex_align::automatic)
				{
					c->layout(mc, slot);
					continue;
				}

				const auto wanted = c->measure(mc, std::max(0, slot.width()));
				const auto cx = std::clamp(wanted.cx, 0, std::max(0, slot.width()));
				const auto cy = std::clamp(wanted.cy, 0, std::max(0, slot.height()));
				const auto place = [align](const int start, const int room, const int size)
				{
					if (align == ui::flex_align::center) return start + (room - size) / 2;
					if (align == ui::flex_align::end) return start + room - size;
					return start;
				};
				const auto x = place(slot.left, slot.width(), cx);
				const auto y = place(slot.top, slot.height(), cy);
				c->layout(mc, core::recti(x, y, x + cx, y + cy));
			}
		}

		// The one in front has the pointer, so they are asked from the front.
		ui::controller_ptr controller_from_location(ui::element_host& host, const core::pointi loc,
		                                            const core::pointi element_offset,
		                                            ui::hit_test_context& ctx) override
		{
			if (!bounds.contains(loc - element_offset)) return nullptr;

			for (auto i = _children.rbegin(); i != _children.rend(); ++i)
			{
				if (!(*i)->is_visible()) continue;
				if (auto result = (*i)->controller_from_location(host, loc, element_offset, ctx)) return result;
			}

			return nullptr;
		}

		bool wheel(const core::pointi loc, const core::pointi element_offset, const int delta) override
		{
			for (auto i = _children.rbegin(); i != _children.rend(); ++i)
				if ((*i)->is_visible() && (*i)->wheel(loc, element_offset, delta)) return true;
			return false;
		}
	};

	// Content scrolled up and down within the room it is given: by the wheel, and by the bar it shows down its right
	// while the content is taller than that room.
	class scroll_element final : public ui::element
	{
		ui::element_ptr _content;
		ui::scroller _scroller;
		// The frame whose host is told of a scroll, so it draws again and finds the controls scrolled where they now
		// are: known once the region has been pointed at or sent an event.
		ui::frame_id _frame = 0;

		[[nodiscard]] ui::element_host* drawn_by() const
		{
			auto* const f = ui::find_frame(_frame);
			return f && f->listener() ? f->listener()->as_element_host() : nullptr;
		}

	public:
		explicit scroll_element(ui::element_ptr content) :
			element(ui::element_options(ui::flex_item::shrink)), _content(std::move(content))
		{
			padding(0);
			_scroller.moves_pixels = false;
			_scroller.scroll_child_controls = true;
		}

		core::sizei measure(render::measure_context& mc, const int width_limit) const override
		{
			if (!_content || !_content->is_visible()) return {};
			const auto porch = _content->porch() * mc.scale_factor;
			const auto extent = _content->measure(mc, std::max(0, width_limit - porch.cx * 2));
			return {extent.cx + porch.cx * 2, extent.cy + porch.cy * 2};
		}

		void layout(render::measure_context& mc, const core::recti bounds_in) override
		{
			bounds = bounds_in;
			if (!_content || !_content->is_visible())
			{
				_scroller.clear();
				return;
			}

			const auto porch = _content->porch() * mc.scale_factor;
			const auto content_height = [&](const int width)
			{
				return _content->measure(mc, std::max(0, width - porch.cx * 2)).cy + porch.cy * 2;
			};

			// Content taller than the room makes way for the bar beside it, and is measured again in what is left.
			auto width = bounds.width();
			auto height = content_height(width);
			const auto reserve = height > bounds.height() ? mc.scroll_width : 0;
			if (reserve)
			{
				width = std::max(0, width - reserve);
				height = content_height(width);
			}

			_content->layout(mc, core::recti(bounds.left + porch.cx, bounds.top + porch.cy,
			                                 bounds.left + width - porch.cx, bounds.top + height - porch.cy));
			_scroller.layout({width, height}, {bounds.left, bounds.top, bounds.right - reserve, bounds.bottom},
			                 {bounds.right - reserve, bounds.top, bounds.right, bounds.bottom});
		}

		void render(render::draw_context& dc, const core::pointi element_offset) const override
		{
			const auto area = bounds.offset(element_offset);
			if (area.is_empty() || !dc.clip_bounds().intersects(area)) return;

			{
				render::scoped_clip clip(dc, area);
				render_children(dc, element_offset);
			}

			if (_scroller.can_scroll())
			{
				ui::offset_draw_context moved(dc, element_offset);
				_scroller.draw_scroll(moved);
			}
		}

		void visit_children(core::function_ref<void(ui::element&)> visit) const override
		{
			if (_content) visit(*_content);
		}

		core::pointi children_offset() const override { return -_scroller.scroll_offset(); }
		bool clips_children() const override { return true; }

		bool reveal_rect(const core::recti target) override
		{
			if (!_scroller.can_scroll() || target.is_empty() || bounds.is_empty()) return false;

			const auto before = _scroller.scroll_offset();
			auto y = before.y;
			const auto visible_top = target.top - y;
			const auto visible_bottom = target.bottom - y;

			if (visible_bottom > bounds.bottom) y = target.bottom - bounds.bottom;
			if (visible_top < bounds.top) y = target.top - bounds.top;

			const auto most = std::max(0, _scroller.scroll_extent().cy - _scroller.client_bounds().height());
			y = std::clamp(y, 0, most);
			if (y == before.y) return false;

			if (auto* const host = drawn_by())
			{
				_scroller.scroll_offset(*host, before.x, y);
			}
			else
			{
				_scroller.scroll_offset({before.x, y});
			}

			return _scroller.scroll_offset() != before;
		}

		void dispatch_event(const ui::element_event& event) override
		{
			if (event.host) _frame = event.host->frame().id();
			if (_content) _content->dispatch_event(event);
		}

		void hover(ui::interaction_context& ic) override
		{
			if (_content) _content->hover(ic);
		}

		void tooltip(ui::hover_bubble& hover, const core::pointi loc, const core::pointi element_offset) const override
		{
			const auto offset = element_offset + children_offset();
			if (_content && _content->is_visible() && _content->bounds.offset(offset).contains(loc))
				_content->tooltip(hover, loc, offset);
		}

		bool is_control_area(const core::pointi loc, const core::pointi element_offset) const override
		{
			if (_scroller.can_scroll() && _scroller.scroll_bounds().offset(element_offset).contains(loc)) return true;
			return element::is_control_area(loc, element_offset);
		}

		bool wheel(const core::pointi loc, const core::pointi element_offset, const int delta) override
		{
			if (element::wheel(loc, element_offset, delta)) return true;
			if (!_scroller.can_scroll() || !bounds.offset(element_offset).contains(loc)) return false;

			const auto before = _scroller.scroll_offset();
			if (auto* const host = drawn_by())
			{
				_scroller.scroll_offset(*host, before.x, before.y - delta);
			}
			else
			{
				// With no host to tell, the offset moves alone: the host that offered the wheel draws it again, and the
				// controls scrolled are found where they are drawn.
				const auto most = std::max(0, _scroller.scroll_extent().cy - _scroller.client_bounds().height());
				_scroller.scroll_offset({before.x, std::clamp(before.y - delta, 0, most)});
			}

			return _scroller.scroll_offset() != before;
		}

		ui::controller_ptr controller_from_location(ui::element_host& host, const core::pointi loc,
		                                            const core::pointi element_offset,
		                                            ui::hit_test_context& ctx) override
		{
			_frame = host.frame().id();
			if (!bounds.offset(element_offset).contains(loc)) return nullptr;

			const auto bar = _scroller.scroll_bounds().offset(element_offset);
			if (_scroller.can_scroll() && ctx.occluded(bar))
				return std::make_unique<ui::scroll_controller>(host, _scroller, bar, element_offset);

			ctx.confine(bounds.offset(element_offset));
			return element::controller_from_location(host, loc, element_offset, ctx);
		}
	};
}

ui::elements_ptr ui::detail::make_flex(const flex_direction direction, const flex_options& options)
{
	auto result = std::make_unique<elements>();
	result->padding(0);
	result->margin(0);

	auto& container = result->flex_container;
	container.direction = direction;
	container.wrap = options.wrap ? flex_wrap::wrap : flex_wrap::no_wrap;
	container.justify = options.justify;
	container.align_items = options.align != flex_align::automatic ? options.align
	                        : direction == flex_direction::column  ? flex_align::stretch
	                                                               : flex_align::center;
	container.gap = {options.gap, options.gap};
	container.padding = {options.padding, options.padding};
	if (options.grow) result->flex.grow = 1.0f;
	return result;
}

ui::elements_ptr ui::detail::make_stack(const flex_align align)
{
	return std::make_unique<stack_element>(align);
}

ui::element_ptr ui::spacer()
{
	return std::make_unique<spacer_element>(0);
}

ui::element_ptr ui::spacer(const int length)
{
	return std::make_unique<spacer_element>(std::max(1, length));
}

ui::element_ptr ui::divider()
{
	return std::make_unique<divider_element>();
}

ui::element_ptr ui::vertical_divider()
{
	return std::make_unique<vertical_rule>();
}

ui::element_ptr ui::scroll(element_ptr content)
{
	return std::make_unique<scroll_element>(std::move(content));
}

namespace
{
	std::unique_ptr<ui::text_element> make_text(const std::string_view words, const render::font_face font,
	                                            const render::text_style style)
	{
		auto result = std::make_unique<ui::text_element>(words, font, style, ui::element_options{});
		// The line it is in spaces it, by its gap.
		result->padding(0);
		return result;
	}
}

std::unique_ptr<ui::text_element> ui::label(const std::string_view words)
{
	return make_text(words, render::font_face::dialog, render::text_style::single_line);
}

std::unique_ptr<ui::text_element> ui::heading(const std::string_view words)
{
	return make_text(words, render::font_face::title, render::text_style::single_line);
}

std::unique_ptr<ui::text_element> ui::text(const std::string_view words)
{
	return make_text(words, render::font_face::dialog, render::text_style::multiline);
}

std::unique_ptr<ui::link_element> ui::link(const std::string_view words, core::move_only_function<void()> on_click)
{
	auto result = std::make_unique<link_element>(words, std::move(on_click), render::font_face::dialog,
	                                             render::text_style::single_line);
	result->padding(0);
	return result;
}

ui::element_ptr ui::icon(const icon_index glyph)
{
	auto result = make_icon_element(glyph, element_options{});
	result->padding(0);
	return result;
}

ui::button_ptr ui::push_button(const std::string_view words, core::move_only_function<void()> on_click,
                               const button_role role)
{
	return push_button(icon_index{}, words, std::move(on_click), role);
}

ui::button_ptr ui::push_button(const icon_index glyph, const std::string_view words,
                               core::move_only_function<void()> on_click, const button_role role)
{
	return detail::make_button(glyph, words, {}, std::move(on_click), role == button_role::primary);
}

ui::button_ptr ui::command_link(const icon_index glyph, const std::string_view title, const std::string_view details,
                                core::move_only_function<void()> on_click)
{
	return detail::make_button(glyph, title, details, std::move(on_click), false);
}

ui::button_ptr ui::checkbox(const std::string_view words, const bool checked,
                            core::move_only_function<void(bool)> on_change)
{
	return detail::make_check_button(checked, words, false, std::move(on_change), radio_group_default);
}

ui::button_ptr ui::radio_button(const std::string_view words, const bool checked,
                                core::move_only_function<void(bool)> on_change, const int group)
{
	return detail::make_check_button(checked, words, true, std::move(on_change), group);
}

ui::elements_ptr ui::radio_group(const std::vector<std::string>& options, const int selected,
                                 core::move_only_function<void(int)> on_change, const flex_direction direction)
{
	const auto group = next_radio_group();
	// Down a column each button is as wide as its label, so the one with the keyboard is lit no wider.
	auto result = detail::make_flex(direction, {.align = direction == flex_direction::column ? flex_align::start
	                                                                                         : flex_align::center});
	const auto shared = on_change ? std::make_shared<core::move_only_function<void(int)>>(std::move(on_change))
	                              : std::shared_ptr<core::move_only_function<void(int)>>{};

	for (size_t i = 0; i < options.size(); ++i)
	{
		const auto index = static_cast<int>(i);
		result->add(radio_button(options[i], index == selected, [shared, index](const bool checked)
		{
			if (checked && shared && *shared) (*shared)(index);
		}, group));
	}

	return result;
}

ui::edit_ptr ui::text_input(const std::string_view words, core::move_only_function<void(const std::string&)> on_change,
                            const edit_styles& styles)
{
	auto result = detail::make_edit(styles, words, std::move(on_change));
	// An edit is as large as its owner makes it, so it is given a size to start from rather than its last one.
	result->flex.basis = 0;
	result->flex.min_size = {input_width, input_height};
	return result;
}

ui::edit_ptr ui::text_area(const std::string_view words, core::move_only_function<void(const std::string&)> on_change,
                           edit_styles styles)
{
	styles.multi_line = true;
	styles.want_return = true;
	auto result = detail::make_edit(styles, words, std::move(on_change));
	result->flex.basis = 0;
	result->flex.min_size = {input_width, area_height};
	return result;
}

ui::slider_control_ptr ui::slider(const int value, const int min, const int max,
                                  core::move_only_function<void(int value, bool tracking)> on_change)
{
	auto result = detail::make_slider(min, max, std::move(on_change));
	result->value(value);
	// As large as its owner makes it, as an edit is.
	result->flex.basis = 0;
	result->flex.min_size = {input_width, slider_height};
	return result;
}

ui::date_time_control_ptr ui::date_input(const core::date_t value,
                                         core::move_only_function<void(core::date_t)> on_change,
                                         const bool include_time)
{
	return detail::make_date_time_control(value, std::move(on_change), include_time);
}

ui::tab_view_ptr ui::detail::make_tabs(std::vector<tab_page> pages, tab_events events, const tab_styles styles)
{
	return detail::make_tab_view(std::move(pages), 0, std::move(events), styles);
}

ui::dropdown_list_ptr ui::dropdown(std::vector<std::string> items, const int selected,
                                   core::move_only_function<void(int)> on_change)
{
	return detail::make_dropdown_list(std::move(items), selected, std::move(on_change));
}

ui::progress_bar_ptr ui::progress(const std::optional<double> fraction)
{
	return detail::make_progress_bar(fraction);
}

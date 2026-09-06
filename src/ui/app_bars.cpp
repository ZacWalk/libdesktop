// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Arrange and draw the title and status bars an application draws round its window's content, and show the
// tooltips of their commands.

#include "libdesktop/ui/app_bars.h"
#include "libdesktop/ui/menu_bar.h"
#include "libdesktop/ui/text/table_layout.h"
#include "controls_internal.h"

namespace
{
	core::sizei toolbar_extent(render::measure_context& mc, ui::toolbar* const bar, const int width_limit)
	{
		return bar ? bar->measure_toolbar(mc, width_limit) : core::sizei{};
	}

	core::sizei toolbar_extent(render::measure_context& mc, const platform::borrowed<ui::toolbar>& bar,
	                           const int width_limit)
	{
		return toolbar_extent(mc, bar.get(), width_limit);
	}

	// Those of the controls borrowed that their owners still hold, in order.
	std::vector<ui::control*> still_held(const std::vector<platform::borrowed<ui::control>>& controls)
	{
		std::vector<ui::control*> result;
		result.reserve(controls.size());
		for (const auto& c : controls)
			if (auto* const control = c.get()) result.push_back(control);
		return result;
	}

	// The palette's bar colours, which the bar's toolbars draw their buttons from too.
	render::color_style bar_colors(const render::color_style& frame)
	{
		auto colors = frame;
		colors.background = ui::style::colors.toolbar_background;
		colors.foreground = ui::style::colors.view_text;
		colors.selected = ui::style::colors.view_selected_background;
		return colors;
	}

	void render_controls(render::draw_context& dc, const std::vector<ui::control*>& controls,
	                     const core::pointi element_offset)
	{
		for (auto* const control : controls)
			if (control && control->is_visible()) control->render(dc, element_offset);
	}

	// Diffractor's logo: a line of the title face and its padding, square.
	int logo_side(render::measure_context& mc)
	{
		return mc.text_line_height(render::font_face::title) + mc.padding2;
	}

	// The artwork at the most of a side it fits, averaged with its colours weighted by their alpha, so the colour a
	// transparent pixel happens to hold does not darken the edges.
	core::const_surface_ptr fit_logo(const core::const_surface_ptr& artwork, const int side)
	{
		if (!artwork || artwork->empty() || side < 1) return {};
		const auto source = artwork->dimensions();
		const auto fitted = core::scale_dimensions(source, core::sizei{side, side});
		if (fitted == source) return artwork;

		const auto weighted = std::make_shared<core::surface>();
		weighted->copy(*artwork, core::recti(source));
		weighted->premultiply_alpha();
		core::surface_ptr result;
		if (!core::area_downscale(weighted, result, fitted) && !core::bilinear_resize(weighted, result, fitted))
			return {};
		if (result) result->unpremultiply_alpha();
		return result;
	}
}

ui::bar_arrangement ui::arrange_bar(const core::recti bounds, const std::span<const bar_slot> slots, const int gap,
                                    const bar_alignment alignment)
{
	// A leading bar is a trailing one seen in a mirror: its slots in reverse, arranged from the right and reflected
	// back, so both ends give way by the same rules.
	if (alignment == bar_alignment::leading)
	{
		const std::vector<bar_slot> reversed(slots.rbegin(), slots.rend());
		const auto mirrored = arrange_bar(bounds, reversed, gap, bar_alignment::trailing);
		const auto reflect = [&bounds](const core::recti r)
		{
			return core::recti(bounds.left + bounds.right - r.right, r.top, bounds.left + bounds.right - r.left,
			                   r.bottom);
		};

		bar_arrangement result;
		result.slots.resize(slots.size());

		for (size_t i = 0; i < slots.size(); ++i)
		{
			const auto placed = mirrored.slots[slots.size() - 1 - i];
			if (!placed.is_empty()) result.slots[i] = reflect(placed);
		}

		result.remainder = reflect(mirrored.remainder);
		return result;
	}

	const auto count = slots.size();
	std::vector<int> widths(count);
	std::vector<bool> shown(count, true);

	for (size_t i = 0; i < count; ++i)
	{
		widths[i] = std::max(0, slots[i].extent.cx);
		shown[i] = widths[i] > 0;
	}

	const auto total = [&]
	{
		auto sum = 0;
		auto visible = 0;

		for (size_t i = 0; i < count; ++i)
		{
			if (!shown[i]) continue;
			sum += widths[i];
			++visible;
		}

		return sum + std::max(0, visible - 1) * gap;
	};

	const auto available = std::max(0, bounds.width());

	for (size_t i = 0; i < count && total() > available; ++i)
	{
		if (slots[i].optional) shown[i] = false;
	}

	for (size_t i = 0; i < count && total() > available; ++i)
	{
		if (!shown[i] || slots[i].min_width <= 0 || slots[i].min_width >= widths[i]) continue;
		widths[i] -= std::min(total() - available, widths[i] - slots[i].min_width);
	}

	// Cut from the leading end. A part past its minimum is no use at any width, so parts go whole, and only the last
	// one standing is clipped to the bar.
	for (size_t i = 0; i < count && total() > available; ++i)
	{
		if (!shown[i]) continue;

		if (std::count(shown.begin() + static_cast<std::ptrdiff_t>(i) + 1, shown.end(), true) > 0)
		{
			shown[i] = false;
		}
		else
		{
			widths[i] = std::max(0, widths[i] - (total() - available));
		}
	}

	bar_arrangement result;
	result.slots.resize(count);

	auto x = bounds.right;
	auto leading = bounds.right;

	for (auto i = count; i-- > 0;)
	{
		if (!shown[i]) continue;

		const auto height = std::min(slots[i].extent.cy, bounds.height());
		const auto top = bounds.top + (bounds.height() - height) / 2;
		result.slots[i] = core::recti(x - widths[i], top, x, top + height);
		leading = x - widths[i];
		x = leading - gap;
	}

	const auto remainder_right = leading == bounds.right ? bounds.right : leading - gap;
	result.remainder = core::recti(bounds.left, bounds.top, std::max(bounds.left, remainder_right), bounds.bottom);
	return result;
}

int ui::address_height(render::measure_context& mc)
{
	return mc.text_line_height(render::font_face::dialog) + mc.padding2 * 2;
}

int ui::title_bar_height(render::measure_context& mc, const int tallest)
{
	return core::mul_div(std::max(tallest, address_height(mc)) + mc.padding2, 6, 5);
}

int ui::status_bar_height(render::measure_context& mc, const int tallest)
{
	return std::max(tallest, mc.text_line_height(render::font_face::dialog) + mc.padding2) + mc.padding2;
}

ui::title_bar_arrangement ui::arrange_title_bar(render::measure_context& mc, const core::recti area,
                                                const title_bar_parts& parts, const bool caption_on_left)
{
	title_bar_arrangement result;
	const auto width_limit = std::max(0, area.width());
	const auto centre_y = [&area](const int height)
	{
		return area.top + (area.height() - height) / 2;
	};
	const auto scale300 = core::round(300 * mc.scale_factor);
	const auto scale1000 = core::round(1000 * mc.scale_factor);

	const auto use_native_caption = parts.native_insets.native_buttons;
	const auto caption_extent = use_native_caption ? core::sizei{} : toolbar_extent(mc, parts.caption, width_limit);
	auto content_left = area.left + std::max(0, parts.native_insets.left);
	auto caption_left = area.right - mc.padding1 - std::max(0, parts.native_insets.right) - caption_extent.cx;
	if (use_native_caption)
	{
		// Native OS caption controls (macOS traffic lights) occupy the reserved insets; do not place custom buttons.
		caption_left = area.right - mc.padding1 - std::max(0, parts.native_insets.right);
	}
	else if (caption_on_left)
	{
		if (parts.caption && caption_extent.cx > 0)
		{
			const auto top = centre_y(caption_extent.cy);
			const auto left = content_left + mc.padding1;
			result.caption = core::recti(left, top, left + caption_extent.cx, top + caption_extent.cy);
			content_left = result.caption.right + mc.padding1;
		}
		caption_left = area.right - mc.padding1 - std::max(0, parts.native_insets.right);
	}
	else if (parts.caption)
	{
		const auto top = centre_y(caption_extent.cy);
		result.caption = core::recti(caption_left, top, caption_left + caption_extent.cx, top + caption_extent.cy);
	}

	const auto menu_extent = toolbar_extent(mc, parts.menu, width_limit);
	const auto menu_space = menu_extent.cx > 0 ? menu_extent.cx + mc.padding1 : 0;
	const auto caption_x = caption_left - menu_space;

	auto* leading = parts.leading.get();
	auto* trailing = parts.trailing.get();
	auto leading_extent = toolbar_extent(mc, leading, width_limit);
	auto trailing_extent = toolbar_extent(mc, trailing, width_limit);
	const auto title_room = parts.title_room > 0 ? parts.title_room : mc.icon_cxy + 2 * mc.padding2;
	const auto toolbar_widths = leading_extent.cx + trailing_extent.cx + caption_extent.cx + (caption_left - caption_x);
	auto address_width = std::clamp((area.width() - toolbar_widths) / 2, scale300, scale1000);
	const auto address_centre = (area.left + area.right) / 2;
	auto address_left = address_centre - address_width / 2;

	if (address_left <= content_left + leading_extent.cx + mc.padding1 ||
	    address_left + address_width + trailing_extent.cx + mc.padding1 >= caption_x)
	{
		// Keep the main menu: it holds the destinations whose buttons no longer fit.
		if (auto* const compact = parts.trailing_compact.get())
		{
			trailing = compact;
			trailing_extent = toolbar_extent(mc, trailing, width_limit);
		}

		const auto right = caption_x - trailing_extent.cx - 2 * mc.padding1;

		auto* const leading_compact = parts.leading_compact.get();
		if (leading_compact && right - (content_left + title_room) - leading_extent.cx < scale300)
		{
			leading = leading_compact;
			leading_extent = toolbar_extent(mc, leading, width_limit);
		}

		const auto left = content_left + title_room + leading_extent.cx + mc.padding1;
		address_width = std::min(address_width, std::max(0, right - left));
		address_left = std::clamp(address_centre - address_width / 2, left, std::max(left, right - address_width));
	}

	const auto address_right = address_left + address_width;
	const auto address_top = centre_y(address_height(mc));
	const core::recti address(address_left, address_top, address_right, address_top + address_height(mc));
	const auto leading_top = centre_y(leading_extent.cy);
	const core::recti leading_bounds(address_left - mc.padding1 - leading_extent.cx, leading_top,
	                                 address_left - mc.padding1, leading_top + leading_extent.cy);
	const auto trailing_top = centre_y(trailing_extent.cy);
	const core::recti trailing_bounds(address_right + mc.padding1, trailing_top,
	                                  address_right + mc.padding1 + trailing_extent.cx,
	                                  trailing_top + trailing_extent.cy);

	if (leading && leading_extent.cx > 0 && leading_bounds.left > content_left && leading_bounds.right < caption_x)
	{
		result.leading = leading;
		result.leading_bounds = leading_bounds;
	}

	if (!address.is_empty() && address.left >= content_left && address.right < caption_x) result.address = address;

	if (trailing && trailing_extent.cx > 0 && trailing_bounds.right < caption_x)
	{
		result.trailing = trailing;
		result.trailing_bounds = trailing_bounds;
	}

	if (menu_space > 0)
	{
		const auto after = result.trailing ? result.trailing_bounds.right : result.address.right;
		const auto max_left = caption_left - menu_space;
		const auto left = after > content_left ? std::min(after + mc.padding1, max_left) : max_left;
		const auto top = centre_y(menu_extent.cy);
		result.menu = core::recti(left, top, left + menu_extent.cx, top + menu_extent.cy);
	}

	const auto title_left = content_left + mc.padding2;
	const auto title_right = result.leading               ? result.leading_bounds.left - mc.padding1
	                         : !result.address.is_empty() ? result.address.left - mc.padding1
	                         : result.trailing            ? result.trailing_bounds.left - mc.padding1
	                         : !result.menu.is_empty()    ? result.menu.left - mc.padding1
	                                                      : caption_x - mc.padding1;
	result.title = core::recti(title_left, area.top, std::max(title_left, title_right), area.bottom);
	return result;
}

std::vector<ui::command_ptr> ui::make_caption_commands(const window_frame& frame, std::function<void()> close)
{
	// The commands can outlast the window, so they find it again by id when they are invoked.
	const auto id = frame.id();
	const auto window = [id]
	{
		return find_window_frame(id);
	};
	const auto& icons = chrome_icons();
	const auto make =
		[](const std::string_view text, const icon_index icon, const caption_glyph glyph, std::function<void()> invoke)
	{
		auto command = std::make_shared<ui::command>();
		command->text = text;
		command->tooltip_text = text;
		command->icon = icon;
		command->caption = glyph;
		command->invoke = std::move(invoke);
		return command;
	};
	const auto system = [window](const platform::sys_command_type type)
	{
		return [window, type]
		{
			if (auto* const f = window()) f->sys_command(type);
		};
	};

	auto minimize = make("Minimize", icons.minimize, caption_glyph::minimize,
	                     system(platform::sys_command_type::minimize));
	auto maximize = make("Maximize", icons.maximize, caption_glyph::maximize,
	                     system(platform::sys_command_type::maximize));
	auto restore = make("Restore", icons.restore, caption_glyph::restore, system(platform::sys_command_type::restore));
	auto close_cmd = make("Close", icons.close, caption_glyph::close, [window, close = std::move(close)]
	{
		if (close) close();
		else if (auto* const f = window()) f->close();
	});

	std::vector<command_ptr> result;
	if (platform::caption_buttons_on_left())
	{
		result = {std::move(close_cmd), std::move(minimize), std::move(maximize), std::move(restore)};
	}
	else
	{
		result = {std::move(minimize), std::move(maximize), std::move(restore), std::move(close_cmd)};
	}
	update_caption_commands(result, frame);
	return result;
}

bool ui::update_caption_commands(const std::vector<command_ptr>& commands, const window_frame& frame)
{
	const auto maximized = frame.is_maximized();
	auto changed = false;
	for (const auto& cmd : commands)
	{
		if (!cmd) continue;
		if (cmd->caption == caption_glyph::maximize)
		{
			changed |= cmd->visible == maximized;
			cmd->visible = !maximized;
		}
		else if (cmd->caption == caption_glyph::restore)
		{
			changed |= cmd->visible != maximized;
			cmd->visible = maximized;
		}
	}
	return changed;
}

ui::title_bar::title_bar(title_bar_parts parts) : _parts(std::move(parts))
{
	padding = {0, 0};
	margin = {0, 0};
	flex = flex_item::stretch;
}

void ui::title_bar::name(const icon_index icon, std::string text)
{
	_icon = icon;
	_name = std::move(text);
}

void ui::title_bar::logo(core::const_surface_ptr artwork)
{
	if (_logo == artwork) return;
	_logo = std::move(artwork);
	_logo_texture.reset();
	_logo_texture_side = 0;
}

void ui::title_bar::address(control* const control)
{
	if (_address.is(control) && _address) return;
	if (auto* const previous = _address.get()) previous->is_visible(false);
	_address = control;
}

void ui::title_bar::navigation(const bool shown, toolbar* const bar)
{
	if (auto* const previous = _task_bar.get(); previous && previous != bar) previous->is_visible(false);
	_navigation = shown;
	_task_bar = bar;
}

std::vector<ui::control*> ui::title_bar::shown() const
{
	return still_held(_shown);
}

bool ui::title_bar::is_caption_area(const core::pointi loc) const
{
	if (!is_visible() || !bounds.contains(loc) || _arranged.address.contains(loc)) return false;
	return std::ranges::none_of(shown(), [&loc](const control* const control)
	{ return control->is_visible() && control->bounds.contains(loc); });
}

core::sizei ui::title_bar::measure(render::measure_context& mc, const int width_limit) const
{
	auto tallest = _logo ? logo_side(mc) : 0;
	for (const auto* const bar : {&_parts.leading, &_parts.trailing, &_parts.menu, &_parts.caption, &_task_bar})
		tallest = std::max(tallest, toolbar_extent(mc, *bar, width_limit).cy);
	if (_parts.native_insets.native_buttons) tallest = std::max(tallest, _parts.native_insets.height);
	return {width_limit, title_bar_height(mc, tallest)};
}

void ui::title_bar::layout(render::measure_context& mc, const core::recti bounds_in)
{
	bounds = bounds_in;
	for (auto* const control : shown()) control->is_visible(false);
	_shown.clear();
	_arranged = {};
	_name_bounds = {};
	_logo_side = 0;
	if (bounds.is_empty()) return;

	const auto place = [this, &mc](control* const control, const core::recti r)
	{
		if (!control || r.is_empty()) return;
		control->is_visible(true);
		control->layout(mc, r);
		_shown.emplace_back(control);
	};
	const auto centre_y = [this](const int height)
	{
		return bounds.top + (bounds.height() - height) / 2;
	};
	const auto width_limit = std::max(0, bounds.width());
	// What the name starts with: the logo, as tall as the bar allows, or else its icon.
	_logo_side = _logo ? std::min(logo_side(mc), bounds.height()) : 0;
	const auto mark = _logo ? _logo_side : mc.icon_cxy;

	core::recti room;
	core::recti task_bounds;
	if (_navigation)
	{
		const auto saved_room = _parts.title_room;
		if (_logo && _parts.title_room <= 0) _parts.title_room = mark + 2 * mc.padding2;
		_arranged = arrange_title_bar(mc, bounds, _parts);
		_parts.title_room = saved_room;
		place(_arranged.leading.get(), _arranged.leading_bounds);
		place(_address.get(), _arranged.address);
		place(_arranged.trailing.get(), _arranged.trailing_bounds);
		room = _arranged.title;
	}
	else
	{
		const auto use_native_caption = _parts.native_insets.native_buttons;
		const auto caption_extent = use_native_caption ? core::sizei{}
		                                               : toolbar_extent(mc, _parts.caption, width_limit);
		auto content_left = bounds.left + std::max(0, _parts.native_insets.left);
		auto right = bounds.right - mc.padding1 - std::max(0, _parts.native_insets.right) - caption_extent.cx;
		if (use_native_caption)
		{
			right = bounds.right - mc.padding1 - std::max(0, _parts.native_insets.right);
		}
		else if (platform::caption_buttons_on_left())
		{
			if (_parts.caption && caption_extent.cx > 0)
			{
				const auto top = centre_y(caption_extent.cy);
				const auto left = content_left + mc.padding1;
				_arranged.caption = core::recti(left, top, left + caption_extent.cx, top + caption_extent.cy);
				content_left = _arranged.caption.right + mc.padding1;
			}
			right = bounds.right - mc.padding1 - std::max(0, _parts.native_insets.right);
		}
		else if (_parts.caption)
		{
			const auto top = centre_y(caption_extent.cy);
			_arranged.caption = core::recti(right, top, right + caption_extent.cx, top + caption_extent.cy);
		}

		const auto task_extent = toolbar_extent(mc, _task_bar, width_limit);
		if (_task_bar && task_extent.cx > 0 && right - mc.padding2 - task_extent.cx >= content_left)
		{
			const auto top = centre_y(task_extent.cy);
			const auto end = right - mc.padding2;
			right = end - task_extent.cx;
			task_bounds = core::recti(right, top, end, top + task_extent.cy);
		}

		const auto more_extent = toolbar_extent(mc, _parts.menu, width_limit);
		if (_parts.menu && more_extent.cx > 0 && right - mc.padding2 - more_extent.cx >= content_left)
		{
			const auto top = centre_y(more_extent.cy);
			const auto end = right - mc.padding2;
			_arranged.menu = core::recti(end - more_extent.cx, top, end, top + more_extent.cy);
			right = _arranged.menu.left;
		}

		// When the app already separates its main menu into _parts.menu, hide navigation-only _parts.trailing
		// during tasks unless an explicit trailing_compact toolbar was supplied for task mode.
		auto* const menu = _parts.trailing_compact ? _parts.trailing_compact.get()
		                   : _parts.menu           ? nullptr
		                                           : _parts.trailing.get();
		const auto menu_extent = toolbar_extent(mc, menu, width_limit);
		if (menu && menu_extent.cx > 0 && right - menu_extent.cx - mc.padding1 > content_left)
		{
			const auto top = centre_y(menu_extent.cy);
			_arranged.trailing = menu;
			_arranged.trailing_bounds = core::recti(right - mc.padding1 - menu_extent.cx, top, right - mc.padding1,
			                                        top + menu_extent.cy);
			right = _arranged.trailing_bounds.left;
		}

		const auto name_left = content_left + mc.padding2;
		room = core::recti(name_left, bounds.top, std::max(name_left, right - mc.padding1), bounds.bottom);
		place(_arranged.trailing.get(), _arranged.trailing_bounds);
		_arranged.title = room;
	}

	place(_parts.menu.get(), _arranged.menu);
	place(_task_bar.get(), task_bounds);
	place(_parts.caption.get(), _arranged.caption);

	// The name: its logo or icon always where there is room for it, and as much of its text as fits.
	const auto mark_width = _logo || _icon != icon_index{} ? mark + mc.padding2 : 0;
	const auto text_room = std::max(0, room.width() - mark_width);
	_shown_name = text_room > mc.padding2 ? table_layout::fit_text(mc, _name, text_room, render::font_face::title)
	                                      : std::string{};
	const auto text_width = _shown_name.empty() ? 0
	                                            : mc.measure_text(_shown_name, render::font_face::title,
	                                                              render::text_style::single_line, text_room)
	                                                  .cx;
	const auto height = std::max(mc.text_line_height(render::font_face::title), _logo_side);
	const auto top = centre_y(height);
	_name_bounds = room.width() >= mark_width
	                   ? core::recti(room.left, top, room.left + std::min(room.width(), mark_width + text_width),
	                                 top + height)
	                   : core::recti{};
}

void ui::title_bar::render(render::draw_context& dc, const core::pointi element_offset) const
{
	const auto saved = dc.colors;
	dc.colors = bar_colors(saved);
	const auto area = bounds.offset(element_offset);
	dc.draw_rect(area, drawn::solid(style::colors.toolbar_background, dc.colors.alpha));

	if (!_name_bounds.is_empty())
	{
		const auto name_area = _name_bounds.offset(element_offset);
		auto x = name_area.left;
		if (_logo)
		{
			const auto top = area.top + (area.height() - _logo_side) / 2;
			render_logo(dc, core::recti(x, top, x + _logo_side, top + _logo_side));
			x += _logo_side + dc.padding2;
		}
		else if (_icon != icon_index{})
		{
			const core::recti icon(x, area.top, x + dc.icon_cxy, area.bottom);
			draw_icon(dc, _icon, icon, drawn::solid(style::colors.dialog_selected_background, dc.colors.alpha), {});
			x = icon.right + dc.padding2;
		}
		if (!_shown_name.empty())
			dc.draw_text(_shown_name, core::recti(x, name_area.top, name_area.right, name_area.bottom),
			             render::font_face::title, render::text_style::single_line,
			             drawn::solid(style::colors.view_text, dc.colors.alpha), {});
	}

	render_controls(dc, shown(), element_offset);
	dc.colors = saved;
}

// Reduced once for the size it is shown at, and again only when that changes.
void ui::title_bar::render_logo(render::draw_context& dc, const core::recti box) const
{
	if (box.is_empty()) return;
	if (!_logo_texture || _logo_texture_side != box.width())
	{
		_logo_texture.reset();
		_logo_texture_side = 0;
		const auto fitted = fit_logo(_logo, box.width());
		auto texture = fitted ? dc.create_texture() : nullptr;
		if (texture && texture->update(fitted) != render::texture_update_result::failed)
		{
			_logo_texture = std::move(texture);
			_logo_texture_side = box.width();
		}
	}

	if (_logo_texture)
		dc.draw_texture(_logo_texture, core::scale_dimensions(_logo->dimensions(), box), dc.colors.alpha,
		                render::texture_sampler::point);
}

void ui::title_bar::dispatch_event(const element_event& event)
{
	if (event.type != element_event_type::free_graphics_resources) return;
	_logo_texture.reset();
	_logo_texture_side = 0;
}

void ui::title_bar::visit_children(core::function_ref<void(element&)> visit) const
{
	for (auto* const control : shown()) visit(*control);
}

ui::title_bar_ptr ui::make_title_bar(const window_frame& frame, title_bar_parts parts, const icon_index icon,
                                     std::string name, control* const address, const command_ptr& global_menu)
{
	parts.native_insets = frame.native_titlebar_insets();
	auto bar = std::make_unique<title_bar>(std::move(parts));
	bar->name(icon, std::move(name));
	bar->logo(platform::load_app_icon());
	if (address) bar->address(address);
	if (global_menu) publish_app_menu_bar(global_menu);
	return bar;
}

ui::status_bar::status_bar() noexcept
{
	padding = {0, 0};
	margin = {0, 0};
	flex = flex_item::stretch;
}

void ui::status_bar::leading(std::vector<part> parts)
{
	for (const auto& p : _leading)
		if (auto* const control = p.control.get()) control->is_visible(false);
	_leading = std::move(parts);
}

void ui::status_bar::trailing(std::vector<part> parts)
{
	for (const auto& p : _trailing)
		if (auto* const control = p.control.get()) control->is_visible(false);
	_trailing = std::move(parts);
}

std::vector<ui::control*> ui::status_bar::shown() const
{
	return still_held(_shown);
}

void ui::status_bar::text(std::string text)
{
	_text = std::move(text);
}

void ui::status_bar::progress(const std::optional<double> fraction)
{
	_progress = fraction;
}

core::sizei ui::status_bar::measure(render::measure_context& mc, const int width_limit) const
{
	auto tallest = 0;
	for (const auto* parts : {&_leading, &_trailing})
		for (const auto& p : *parts)
			if (auto* const c = p.control.get(); c && c->traits.kind == control_kind::toolbar)
				tallest = std::max(tallest, static_cast<toolbar*>(c)->measure_toolbar(mc, width_limit).cy);
	return {width_limit, status_bar_height(mc, tallest)};
}

void ui::status_bar::layout(render::measure_context& mc, const core::recti bounds_in)
{
	bounds = bounds_in;
	for (auto* const control : shown()) control->is_visible(false);
	_shown.clear();
	_text_bounds = {};
	if (bounds.is_empty()) return;

	const auto control_height = mc.text_line_height(render::font_face::dialog) + mc.padding2;
	const auto width_limit = std::max(0, bounds.width());
	const auto slots_of = [&](const std::vector<part>& parts)
	{
		std::vector<bar_slot> slots;
		slots.reserve(parts.size());
		for (const auto& p : parts)
		{
			bar_slot slot;
			auto* const control = p.control.get();
			if (control && control->traits.kind == control_kind::toolbar)
				slot.extent = static_cast<toolbar*>(control)->measure_toolbar(mc, width_limit);
			else if (control) slot.extent = {core::round(p.width * mc.scale_factor), control_height};
			slot.optional = p.optional;
			slots.push_back(slot);
		}
		return slots;
	};
	const auto place = [this, &mc](const std::vector<part>& parts, const bar_arrangement& arranged)
	{
		for (size_t i = 0; i < parts.size(); ++i)
		{
			auto* const control = parts[i].control.get();
			if (!control || arranged.slots[i].is_empty()) continue;
			control->is_visible(true);
			control->layout(mc, arranged.slots[i]);
			_shown.emplace_back(control);
		}
	};

	// The trailing parts keep clear of the corner the window is resized by.
	const core::recti inner(bounds.left + mc.padding2, bounds.top, bounds.right - mc.padding1 - 2 * mc.handle_cxy,
	                        bounds.bottom);
	const auto trailing = arrange_bar(inner, slots_of(_trailing), mc.padding1);
	auto leading_area = trailing.remainder;
	leading_area.left = inner.left;
	const auto leading = arrange_bar(leading_area, slots_of(_leading), mc.padding1, bar_alignment::leading);
	place(_leading, leading);
	place(_trailing, trailing);
	_text_bounds = leading.remainder;
}

void ui::status_bar::render(render::draw_context& dc, const core::pointi element_offset) const
{
	const auto saved = dc.colors;
	dc.colors = bar_colors(saved);
	const auto alpha = dc.colors.alpha;
	dc.draw_rect(bounds.offset(element_offset), drawn::solid(style::colors.toolbar_background, alpha));

	auto text_area = _text_bounds.offset(element_offset);
	if (_progress && text_area.width() > core::round(160 * dc.scale_factor))
	{
		const auto width = core::round(64 * dc.scale_factor);
		const auto height = std::max(2, core::round(6 * dc.scale_factor));
		const auto top = text_area.top + (text_area.height() - height) / 2;
		const core::recti track(text_area.left, top, text_area.left + width, top + height);
		drawn::draw_progress(dc, track, *_progress,
		                     drawn::solid(core::average(style::colors.toolbar_background, style::colors.view_text),
		                                  alpha * 0.5f),
		                     drawn::solid(style::colors.view_selected_background, alpha));
		text_area.left = track.right + dc.padding2;
	}

	if (!_text.empty() && text_area.width() > 0)
	{
		const auto line = dc.text_line_height(render::font_face::dialog);
		const auto top = text_area.top + (text_area.height() - line) / 2;
		dc.draw_text(table_layout::fit_text(dc, _text, text_area.width()),
		             core::recti(text_area.left, top, text_area.right, top + line), render::font_face::dialog,
		             render::text_style::single_line, drawn::solid(style::colors.view_text, alpha), {});
	}

	render_controls(dc, shown(), element_offset);
	dc.colors = saved;
}

void ui::status_bar::visit_children(core::function_ref<void(element&)> visit) const
{
	for (auto* const control : shown()) visit(*control);
}

void ui::command_tooltips::hover(const frame& frame, const command_ptr& command, const core::recti window_bounds)
{
	if (command == _command && window_bounds == _bounds) return;
	_frame = frame.id();
	_command = command;
	_bounds = window_bounds;
	_since = core::now_ms();
	hide();
}

ui::element_ptr ui::make_command_tooltip(const command& c)
{
	auto heading = c.tooltip_text.empty() ? parse_mnemonic(c.text).text : c.tooltip_text;
	if (heading.empty()) return {};
	if (const auto keys = primary_accelerator_text(c); !keys.empty()) heading += "  (" + keys + ")";

	auto content = std::make_unique<elements>();
	content->add(std::make_unique<text_element>(heading, render::font_face::dialog, render::text_style::multiline,
	                                            element_options(flex_item::line_break)));
	if (!c.enable && !c.disabled_reason.empty())
		content->add(std::make_unique<text_element>(c.disabled_reason, render::font_face::dialog,
		                                            render::text_style::multiline,
		                                            element_options(flex_item::line_break)));
	return content;
}

void ui::command_tooltips::tick()
{
	if (_shown || !_command || is_command_active() || core::now_ms() - _since < delay.count()) return;
	auto* const f = find_frame(_frame);
	if (!f) return;

	auto content = make_command_tooltip(*_command);
	if (!content) return;
	if (!_bubble) _bubble = f->create_bubble();
	if (!_bubble) return;
	_bubble->show(std::move(content), _bounds, -1, hover_bubble::default_preferred_size, false);
	_shown = true;
}

void ui::command_tooltips::hide()
{
	if (_bubble && _shown) _bubble->hide();
	_shown = false;
}

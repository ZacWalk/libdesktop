// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: SDL's native window boundary. It owns no drawing surface: render binds a device to the
// SDL_Window* returned here, while this file translates SDL input and window state into neutral events.

#include "window_internal.h"
#include "clipboard_internal.h"
#include "../posix/system.h"
#include "../threads_internal.h"
#include "../window_metrics.h"

#include <SDL3/SDL.h>

#include <cstdio>

namespace
{
	std::map<SDL_SystemCursor, SDL_Cursor*> system_cursors;
	int windows_accepting_drops = 0;

	// SDL has no switch for one window: a drag is accepted on every window while it reports file and text drops. With
	// no window that wants one it reports neither, so the desktop shows a drag nowhere to land rather than one that is
	// taken and dropped.
	void update_drop_support()
	{
		const auto accepting = windows_accepting_drops > 0;
		SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, accepting);
		SDL_SetEventEnabled(SDL_EVENT_DROP_TEXT, accepting);
	}

	platform::key_state key_state_of(const SDL_Keymod mod)
	{
		platform::key_state result;
		result.control = (mod & SDL_KMOD_CTRL) != 0;
		result.shift = (mod & SDL_KMOD_SHIFT) != 0;
		result.alt = (mod & SDL_KMOD_ALT) != 0;
		// SDL reports AltGr - a layout's third level - apart from Alt; what it types arrives as text.
		result.alt_graph = (mod & SDL_KMOD_MODE) != 0;
		result.meta = (mod & SDL_KMOD_GUI) != 0;
		return result;
	}

	// SDL's offscreen video driver: a display with no screen, whose windows no one sees.
	bool is_offscreen_driver()
	{
		const auto* const driver = SDL_GetCurrentVideoDriver();
		return driver && (std::string_view(driver) == "offscreen" || std::string_view(driver) == "dummy");
	}

	platform::key to_key(const SDL_Keycode key)
	{
		using enum platform::key;
		if (key >= SDLK_A && key <= SDLK_Z)
			return static_cast<platform::key>(std::to_underlying(a) + static_cast<uint16_t>(key - SDLK_A));
		if (key >= SDLK_0 && key <= SDLK_9)
			return static_cast<platform::key>(std::to_underlying(d0) + static_cast<uint16_t>(key - SDLK_0));
		if (key >= SDLK_F1 && key <= SDLK_F12)
			return static_cast<platform::key>(std::to_underlying(f1) + static_cast<uint16_t>(key - SDLK_F1));
		if (key >= SDLK_F13 && key <= SDLK_F24)
			return static_cast<platform::key>(std::to_underlying(f13) + static_cast<uint16_t>(key - SDLK_F13));
		if (key >= SDLK_KP_1 && key <= SDLK_KP_9)
			return static_cast<platform::key>(std::to_underlying(numpad1) + static_cast<uint16_t>(key - SDLK_KP_1));

		switch (key)
		{
		case SDLK_KP_0: return numpad0;
		case SDLK_BACKSPACE: return backspace;
		case SDLK_TAB: return tab;
		case SDLK_RETURN:
		case SDLK_KP_ENTER: return enter;
		case SDLK_LSHIFT:
		case SDLK_RSHIFT: return shift;
		case SDLK_LCTRL:
		case SDLK_RCTRL: return control;
		case SDLK_LALT:
		case SDLK_RALT: return alt;
		case SDLK_PAUSE: return pause;
		case SDLK_CAPSLOCK: return caps_lock;
		case SDLK_ESCAPE: return escape;
		case SDLK_SPACE: return space;
		case SDLK_PAGEUP: return page_up;
		case SDLK_PAGEDOWN: return page_down;
		case SDLK_END: return end;
		case SDLK_HOME: return home;
		case SDLK_LEFT: return left;
		case SDLK_UP: return up;
		case SDLK_RIGHT: return right;
		case SDLK_DOWN: return down;
		case SDLK_PRINTSCREEN: return print_screen;
		case SDLK_INSERT: return insert;
		case SDLK_DELETE: return del;
		case SDLK_LGUI: return left_meta;
		case SDLK_RGUI: return right_meta;
		case SDLK_APPLICATION: return menu;
		case SDLK_KP_MULTIPLY: return numpad_multiply;
		case SDLK_KP_PLUS: return numpad_add;
		case SDLK_KP_MINUS: return numpad_subtract;
		case SDLK_KP_PERIOD: return numpad_decimal;
		case SDLK_KP_DIVIDE: return numpad_divide;
		case SDLK_NUMLOCKCLEAR: return num_lock;
		case SDLK_SCROLLLOCK: return scroll_lock;
		case SDLK_AC_BACK: return browser_back;
		case SDLK_AC_FORWARD: return browser_forward;
		case SDLK_AC_REFRESH: return browser_refresh;
		case SDLK_AC_STOP: return browser_stop;
		case SDLK_AC_SEARCH: return browser_search;
		case SDLK_AC_BOOKMARKS: return browser_favorites;
		case SDLK_AC_HOME: return browser_home;
		case SDLK_MUTE: return volume_mute;
		case SDLK_VOLUMEDOWN: return volume_down;
		case SDLK_VOLUMEUP: return volume_up;
		case SDLK_MEDIA_NEXT_TRACK: return media_next_track;
		case SDLK_MEDIA_PREVIOUS_TRACK: return media_prev_track;
		case SDLK_MEDIA_STOP: return media_stop;
		case SDLK_MEDIA_PLAY_PAUSE: return media_play_pause;
		case SDLK_SEMICOLON: return semicolon;
		case SDLK_EQUALS: return equal;
		case SDLK_COMMA: return comma;
		case SDLK_MINUS: return minus;
		case SDLK_PERIOD: return period;
		case SDLK_SLASH: return slash;
		case SDLK_GRAVE: return grave;
		case SDLK_LEFTBRACKET: return left_bracket;
		case SDLK_BACKSLASH: return backslash;
		case SDLK_RIGHTBRACKET: return right_bracket;
		case SDLK_APOSTROPHE: return apostrophe;
		default: return none;
		}
	}

	void apply_cursor(const platform::cursor cursor)
	{
		if (cursor == platform::cursor::none)
		{
			SDL_HideCursor();
			return;
		}

		auto system = SDL_SYSTEM_CURSOR_DEFAULT;
		switch (cursor)
		{
		case platform::cursor::link:
		case platform::cursor::hand_up:
		case platform::cursor::hand_down: system = SDL_SYSTEM_CURSOR_POINTER; break;
		case platform::cursor::text_select: system = SDL_SYSTEM_CURSOR_TEXT; break;
		case platform::cursor::move:
		case platform::cursor::size_all: system = SDL_SYSTEM_CURSOR_MOVE; break;
		case platform::cursor::left_right: system = SDL_SYSTEM_CURSOR_EW_RESIZE; break;
		case platform::cursor::up_down: system = SDL_SYSTEM_CURSOR_NS_RESIZE; break;
		case platform::cursor::zoom:
		case platform::cursor::select: system = SDL_SYSTEM_CURSOR_CROSSHAIR; break;
		default: break;
		}

		auto& native = system_cursors[system];
		if (!native) native = SDL_CreateSystemCursor(system);
		if (native) SDL_SetCursor(native);
		SDL_ShowCursor();
	}

	platform::pointer_button pointer_button_of(const uint8_t button)
	{
		switch (button)
		{
		case SDL_BUTTON_LEFT: return platform::pointer_button::left;
		case SDL_BUTTON_MIDDLE: return platform::pointer_button::middle;
		case SDL_BUTTON_RIGHT: return platform::pointer_button::right;
		case SDL_BUTTON_X1: return platform::pointer_button::x1;
		default: return platform::pointer_button::x2;
		}
	}

	bool is_pointer_button(const uint8_t button)
	{
		return button == SDL_BUTTON_LEFT || button == SDL_BUTTON_MIDDLE || button == SDL_BUTTON_RIGHT ||
		       button == SDL_BUTTON_X1 || button == SDL_BUTTON_X2;
	}

	using platform::sdl_detail::display_geometry;
	using platform::sdl_detail::displays;
	using platform::sdl_detail::physical_rect;

	int64_t overlap_area(const SDL_Rect& a, const SDL_Rect& b)
	{
		const auto left = std::max(a.x, b.x);
		const auto top = std::max(a.y, b.y);
		const auto right = std::min(a.x + a.w, b.x + b.w);
		const auto bottom = std::min(a.y + a.h, b.y + b.h);
		return static_cast<int64_t>(std::max(0, right - left)) * std::max(0, bottom - top);
	}

	const display_geometry* display_for(const SDL_Rect& requested, const std::vector<display_geometry>& all)
	{
		if (all.empty()) return nullptr;
		const display_geometry* result = &all.front();
		int64_t largest = -1;
		for (const auto& display : all)
		{
			const auto area = overlap_area(requested, display.bounds);
			if (area > largest)
			{
				largest = area;
				result = &display;
			}
		}
		return result;
	}

	float scale_for_bounds(const core::recti bounds, const std::vector<display_geometry>& all)
	{
		const auto* const display = platform::sdl_detail::display_at(bounds, all);
		return display ? display->scale : 1.0f;
	}

	core::recti default_window_bounds(const core::sizei client_size = {})
	{
		const auto all = displays();
		if (all.empty())
			return client_size.is_empty() ? core::recti{0, 0, 1440, 810}
			                              : core::recti{0, 0, std::max(1, client_size.cx), std::max(1, client_size.cy)};
		const auto primary = SDL_GetPrimaryDisplay();
		const auto* chosen = &all.front();
		for (const auto& display : all)
			if (display.id == primary)
			{
				chosen = &display;
				break;
			}
		const auto width = client_size.is_empty() ? std::max(320, chosen->usable.w * 3 / 4)
		                                          : std::max(1, core::round(client_size.cx / chosen->scale));
		const auto height = client_size.is_empty() ? std::max(200, chosen->usable.h * 3 / 4)
		                                           : std::max(1, core::round(client_size.cy / chosen->scale));
		const auto ox = chosen->physical_usable.left + core::round((chosen->usable.w - width) * chosen->scale) / 2;
		const auto oy = chosen->physical_usable.top + core::round((chosen->usable.h - height) * chosen->scale) / 2;
		return {ox, oy, ox + core::round(width * chosen->scale), oy + core::round(height * chosen->scale)};
	}
}

namespace platform
{
	std::string_view placement_setting_name()
	{
		return "window_placement";
	}

	std::optional<window_placement> read_placement(const setting_file_ptr& store, const std::string_view name)
	{
		if (!store) return std::nullopt;
		std::string value;
		if (!store->read({}, name.empty() ? placement_setting_name() : name, value)) return std::nullopt;

		int x = 0;
		int y = 0;
		int cx = 0;
		int cy = 0;
		int maximized = 0;
		if (std::sscanf(value.c_str(), "%d %d %d %d %d", &x, &y, &cx, &cy, &maximized) != 5) return std::nullopt;

		constexpr auto minimum_width = 320;
		constexpr auto minimum_height = 200;
		const auto all = displays();
		if (all.empty() || cx < minimum_width || cy < minimum_height) return std::nullopt;

		const SDL_Rect requested{x, y, cx, cy};
		const auto* const display = display_for(requested, all);
		if (!display || cx > display->usable.w || cy > display->usable.h) return std::nullopt;

		const auto on_display = overlap_area(requested, display->bounds) > 0;
		if (!on_display)
		{
			x = display->usable.x + (display->usable.w - cx) / 2;
			y = display->usable.y + (display->usable.h - cy) / 2;
		}
		else
		{
			x = std::clamp(x, display->usable.x, display->usable.x + display->usable.w - cx);
			y = std::clamp(y, display->usable.y, display->usable.y + display->usable.h - cy);
		}

		const auto left = display->physical_bounds.left + core::round((x - display->bounds.x) * display->scale);
		const auto top = display->physical_bounds.top + core::round((y - display->bounds.y) * display->scale);
		return window_placement{{left, top, left + core::round(cx * display->scale),
		                         top + core::round(cy * display->scale)},
		                        maximized != 0};
	}

	void defer_window_moves(const std::span<const window_move> moves)
	{
		const auto same_bounds = [](const core::recti a, const core::recti b)
		{
			return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
		};
		for (const auto& move : moves)
		{
			if (!move.target) continue;
			if (same_bounds(move.target->bounds(), move.bounds) && move.target->is_visible() == move.visible) continue;
			move.target->set_bounds(move.bounds, move.visible);
		}
	}

	bool child_windows()
	{
		return false;
	}

	window_ptr create_window(const window_options& options, window_events& events)
	{
		if (options.kind() == window_kind::child || !SDL_WasInit(SDL_INIT_VIDEO)) return {};

		auto result = std::make_unique<sdl_detail::sdl_window>(options, events);
		if (!result->valid()) return {};

		sdl_detail::register_window(result.get());
		result->notify_created();
		return result;
	}
}

namespace platform::sdl_detail
{
	void layout_physical_displays(std::vector<display_geometry>& all)
	{
		if (all.empty()) return;

		const auto uniform_scale = std::ranges::all_of(all, [&](const display_geometry& d)
		{ return std::abs(d.scale - all.front().scale) < 0.001f; });

		for (auto& d : all)
		{
			if (uniform_scale)
			{
				d.physical_bounds = physical_rect(d.bounds, d.scale);
			}
			else
			{
				const auto pw = std::max(1, core::round(d.bounds.w * d.scale));
				const auto ph = std::max(1, core::round(d.bounds.h * d.scale));
				d.physical_bounds = {d.bounds.x, d.bounds.y, d.bounds.x + pw, d.bounds.y + ph};
			}
		}

		if (!uniform_scale)
		{
			// Anchor from the display nearest the origin (typically primary at 0,0) and pack any neighbour whose
			// scaled extent would overlap an adjacent display in mixed-DPI setups (e.g. macOS 2x Retina + 1x monitor).
			std::vector<size_t> order(all.size());
			for (size_t i = 0; i < order.size(); ++i) order[i] = i;
			std::ranges::sort(order, [&](const size_t a, const size_t b)
			{
				const auto da = static_cast<int64_t>(all[a].bounds.x) * all[a].bounds.x +
				                static_cast<int64_t>(all[a].bounds.y) * all[a].bounds.y;
				const auto db = static_cast<int64_t>(all[b].bounds.x) * all[b].bounds.x +
				                static_cast<int64_t>(all[b].bounds.y) * all[b].bounds.y;
				return da < db;
			});

			std::vector<size_t> placed;
			placed.reserve(all.size());
			for (const auto idx : order)
			{
				auto& d = all[idx];
				const auto pw = d.physical_bounds.width();
				const auto ph = d.physical_bounds.height();
				auto px = d.bounds.x;
				auto py = d.bounds.y;

				for (const auto p_idx : placed)
				{
					const auto& p = all[p_idx];
					const auto v_overlap = d.bounds.y < p.bounds.y + p.bounds.h && d.bounds.y + d.bounds.h > p.bounds.y;
					const auto h_overlap = d.bounds.x < p.bounds.x + p.bounds.w && d.bounds.x + d.bounds.w > p.bounds.x;
					if (v_overlap && d.bounds.x >= p.bounds.x + p.bounds.w)
					{
						px = p.physical_bounds.right + core::round((d.bounds.x - (p.bounds.x + p.bounds.w)) * d.scale);
						py = p.physical_bounds.top + core::round((d.bounds.y - p.bounds.y) * p.scale);
					}
					else if (v_overlap && d.bounds.x + d.bounds.w <= p.bounds.x)
					{
						px = p.physical_bounds.left - pw -
						     core::round((p.bounds.x - (d.bounds.x + d.bounds.w)) * d.scale);
						py = p.physical_bounds.top + core::round((d.bounds.y - p.bounds.y) * p.scale);
					}
					else if (h_overlap && d.bounds.y >= p.bounds.y + p.bounds.h)
					{
						py = p.physical_bounds.bottom + core::round((d.bounds.y - (p.bounds.y + p.bounds.h)) * d.scale);
						px = p.physical_bounds.left + core::round((d.bounds.x - p.bounds.x) * p.scale);
					}
					else if (h_overlap && d.bounds.y + d.bounds.h <= p.bounds.y)
					{
						py = p.physical_bounds.top - ph -
						     core::round((p.bounds.y - (d.bounds.y + d.bounds.h)) * d.scale);
						px = p.physical_bounds.left + core::round((d.bounds.x - p.bounds.x) * p.scale);
					}
				}

				d.physical_bounds = {px, py, px + pw, py + ph};
				placed.push_back(idx);
			}
		}

		for (auto& d : all)
		{
			const auto ux = d.physical_bounds.left + core::round((d.usable.x - d.bounds.x) * d.scale);
			const auto uy = d.physical_bounds.top + core::round((d.usable.y - d.bounds.y) * d.scale);
			d.physical_usable = {ux, uy, ux + core::round(d.usable.w * d.scale),
			                     uy + core::round(d.usable.h * d.scale)};
		}
	}

	std::vector<display_geometry> displays()
	{
		std::vector<display_geometry> result;
		int count = 0;
		auto* const ids = SDL_GetDisplays(&count);
		if (!ids) return result;
		for (auto i = 0; i < count; ++i)
		{
			display_geometry geometry;
			geometry.id = ids[i];
			geometry.scale = std::max(0.5f, SDL_GetDisplayContentScale(geometry.id));
			if (!SDL_GetDisplayBounds(geometry.id, &geometry.bounds)) continue;
			if (!SDL_GetDisplayUsableBounds(geometry.id, &geometry.usable)) geometry.usable = geometry.bounds;
			result.push_back(geometry);
		}
		SDL_free(ids);
		layout_physical_displays(result);
		return result;
	}

	core::recti physical_rect(const SDL_Rect& rect, const float scale)
	{
		return {core::round(rect.x * scale), core::round(rect.y * scale), core::round((rect.x + rect.w) * scale),
		        core::round((rect.y + rect.h) * scale)};
	}

	core::pointi sdl_point_to_physical(const float x, const float y, const std::vector<display_geometry>& all)
	{
		if (all.empty()) return {core::round(x), core::round(y)};
		const display_geometry* chosen = &all.front();
		int64_t best_dist = INT64_MAX;
		for (const auto& d : all)
		{
			const auto dx = x < d.bounds.x                 ? d.bounds.x - x
			                : x >= d.bounds.x + d.bounds.w ? x - (d.bounds.x + d.bounds.w - 1)
			                                               : 0.0f;
			const auto dy = y < d.bounds.y                 ? d.bounds.y - y
			                : y >= d.bounds.y + d.bounds.h ? y - (d.bounds.y + d.bounds.h - 1)
			                                               : 0.0f;
			const auto dist = static_cast<int64_t>(dx * dx + dy * dy);
			if (dist < best_dist)
			{
				best_dist = dist;
				chosen = &d;
				if (dist == 0) break;
			}
		}
		return {chosen->physical_bounds.left + core::round((x - chosen->bounds.x) * chosen->scale),
		        chosen->physical_bounds.top + core::round((y - chosen->bounds.y) * chosen->scale)};
	}

	core::pointi physical_point_to_sdl(const core::pointi p, const std::vector<display_geometry>& all, float& scale_out)
	{
		if (all.empty())
		{
			scale_out = 1.0f;
			return p;
		}
		const display_geometry* chosen = &all.front();
		int64_t best_dist = INT64_MAX;
		for (const auto& d : all)
		{
			const auto dx = p.x < d.physical_bounds.left     ? d.physical_bounds.left - p.x
			                : p.x >= d.physical_bounds.right ? p.x - (d.physical_bounds.right - 1)
			                                                 : 0;
			const auto dy = p.y < d.physical_bounds.top       ? d.physical_bounds.top - p.y
			                : p.y >= d.physical_bounds.bottom ? p.y - (d.physical_bounds.bottom - 1)
			                                                  : 0;
			const auto dist = static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dy) * dy;
			if (dist < best_dist)
			{
				best_dist = dist;
				chosen = &d;
				if (dist == 0) break;
			}
		}
		scale_out = chosen->scale;
		return {chosen->bounds.x + core::round((p.x - chosen->physical_bounds.left) / chosen->scale),
		        chosen->bounds.y + core::round((p.y - chosen->physical_bounds.top) / chosen->scale)};
	}

	const display_geometry* display_at(const core::recti physical, const std::vector<display_geometry>& all)
	{
		const display_geometry* result = all.empty() ? nullptr : &all.front();
		int64_t largest = -1;
		for (const auto& display : all)
		{
			const auto bounds = display.physical_bounds.is_empty() ? physical_rect(display.bounds, display.scale)
			                                                       : display.physical_bounds;
			const auto overlap = physical.intersection(bounds);
			const auto area = static_cast<int64_t>(std::max(0, overlap.width())) * std::max(0, overlap.height());
			if (area > largest)
			{
				largest = area;
				result = &display;
			}
		}
		return result;
	}

	SDL_Surface* load_window_icon(const std::span<const uint8_t> data)
	{
		if (data.empty()) return nullptr;
		auto* const stream = SDL_IOFromConstMem(data.data(), data.size());
		return stream ? SDL_LoadBMP_IO(stream, true) : nullptr;
	}

	platform::key_state key_state_from_sdl(const SDL_Keymod mod)
	{
		return ::key_state_of(mod);
	}

	platform::key key_from_sdl(const SDL_Keycode key)
	{
		return ::to_key(key);
	}

	namespace
	{
		sdl_window* as_sdl_window(platform::window* const w) noexcept
		{
			return w && w->backend() == platform::window_backend::sdl ? static_cast<sdl_window*>(w) : nullptr;
		}
	}

	sdl_window::sdl_window(const platform::window_options& options, platform::window_events& events) :
		platform::window(platform::window_backend::sdl), _kind(options.kind()), _events(events),
		_parent(as_sdl_window(options.parent) ? as_sdl_window(options.parent)->id() : 0),
		_minimum_client(options.minimum_client()), _title(options.title),
		_can_focus(options.can_focus() || options.menu()), _layered(options.layered()), _offscreen(options.offscreen),
		_drawn_caption(options.drawn_caption()), _resizable(options.resizable()), _container(options.container()),
		_accepts_drops(options.accepts_drops()), _maximized(options.maximized() && !options.offscreen)
	{
		_resize_scale = options.resize_scale();
		if (!SDL_WasInit(SDL_INIT_VIDEO)) return;

		const auto kind = options.kind();
		const auto initial_bounds = options.bounds.is_empty() && kind == window_kind::app
		                                ? default_window_bounds(options.client_size)
		                                : options.bounds;
		_bounds = initial_bounds;
		_restored = initial_bounds;
		const auto initial_scale = scale_for_bounds(initial_bounds, displays());
		const auto requested_width = std::max(1, core::round(initial_bounds.width() / initial_scale));
		const auto requested_height = std::max(1, core::round(initial_bounds.height() / initial_scale));
		SDL_WindowFlags flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;

		if (kind == window_kind::app || kind == window_kind::dialog)
		{
			// On macOS, a drawn_caption app window keeps native frame/shadows/traffic lights via
			// NSWindowStyleMaskFullSizeContentView instead of SDL_WINDOW_BORDERLESS (which strips shadows & corners).
#ifdef __APPLE__
			const bool use_native_caption = options.drawn_caption() && kind == window_kind::app && !options.offscreen &&
			                                !is_offscreen_driver();
			if ((options.drawn_caption() && !use_native_caption) || kind == window_kind::dialog)
				flags |= SDL_WINDOW_BORDERLESS;
#else
			const bool use_native_caption = false;
			if (options.drawn_caption() || kind == window_kind::dialog) flags |= SDL_WINDOW_BORDERLESS;
#endif
			if (options.resizable()) flags |= SDL_WINDOW_RESIZABLE;
			if (!options.can_focus() || options.offscreen) flags |= SDL_WINDOW_NOT_FOCUSABLE;
			_sdl = SDL_CreateWindow(_title.c_str(), requested_width, requested_height, flags);
			if (_sdl && use_native_caption)
			{
				if (!platform::sys::configure_native_drawn_caption(_sdl, _titlebar_insets))
					SDL_SetWindowBordered(_sdl, false);
			}
			if (_sdl && options.parent)
			{
				if (auto* parent = as_sdl_window(options.parent); parent && parent->_sdl)
				{
					SDL_SetWindowParent(_sdl, parent->_sdl);
					if (kind == window_kind::dialog) SDL_SetWindowModal(_sdl, true);
				}
			}
		}
		else if (kind == window_kind::presentation)
		{
			// A top-level window rather than a popup, which Wayland would keep by its parent's window. A utility window
			// has no taskbar entry of its own: it shows what the application's window shows.
			flags |= SDL_WINDOW_BORDERLESS | SDL_WINDOW_NOT_FOCUSABLE | SDL_WINDOW_UTILITY;
			_sdl = SDL_CreateWindow(_title.c_str(), requested_width, requested_height, flags);
			if (_sdl)
				if (auto* parent = as_sdl_window(options.parent); parent && parent->_sdl)
					SDL_SetWindowParent(_sdl, parent->_sdl);
		}
		else if (kind == window_kind::popup)
		{
			auto* parent = as_sdl_window(options.parent);
			if (!parent || !parent->_sdl) return;

			const auto no_focus_popup = (!options.menu() && !options.can_focus()) || options.layered();
			if (no_focus_popup) flags |= SDL_WINDOW_NOT_FOCUSABLE;
			if (options.layered()) flags |= SDL_WINDOW_TRANSPARENT;

			const auto parent_density = std::max(0.5f, parent->_density);
			const auto origin = parent->screen_origin();
			const auto offset_x = options.bounds.is_empty()
			                          ? 0
			                          : core::round((options.bounds.left - origin.x) / parent_density);
			const auto offset_y = options.bounds.is_empty()
			                          ? 0
			                          : core::round((options.bounds.top - origin.y) / parent_density);
			// options.bounds / client_size are physical pixels; divide once by parent_density (not by initial_scale
			// first, which would quarter popup sizes on 2x Retina displays).
			const auto phys_w = options.bounds.is_empty() ? options.client_size.cx : options.bounds.width();
			const auto phys_h = options.bounds.is_empty() ? options.client_size.cy : options.bounds.height();
			const auto width = std::max(1, core::round(phys_w / parent_density));
			const auto height = std::max(1, core::round(phys_h / parent_density));
			_sdl = SDL_CreatePopupWindow(parent->_sdl, offset_x, offset_y, width, height,
			                             flags | (no_focus_popup ? SDL_WINDOW_TOOLTIP : SDL_WINDOW_POPUP_MENU));

			// SDL's offscreen video driver has no popup windows. A popup no display shows is a borderless window of its
			// own instead, where the popup would be, drawn and captured as any window and given input as a popup is. It
			// stays out of sight as an offscreen window does, since that driver gives a window it shows the keyboard.
			if (!_sdl && (options.offscreen || is_offscreen_driver()))
			{
				_sdl = SDL_CreateWindow(_title.c_str(), width, height,
				                        flags | SDL_WINDOW_BORDERLESS | SDL_WINDOW_UTILITY);
				_stand_in = _sdl != nullptr;
				if (_stand_in)
				{
					_offscreen = true;
					int x = 0;
					int y = 0;
					SDL_GetWindowPosition(parent->_sdl, &x, &y);
					SDL_SetWindowPosition(_sdl, x + offset_x, y + offset_y);
				}
			}
		}

		if (!_sdl)
		{
			core::log("platform", std::string("Cannot create a window: ") + SDL_GetError());
			return;
		}

		if (_kind == window_kind::app)
		{
			const auto data = embedded_resource_data("app-icon.bmp");
			if (auto* const icon = load_window_icon(data))
			{
				if (!SDL_SetWindowIcon(_sdl, icon))
					core::log("platform", std::string("Window icon unavailable: ") + SDL_GetError());
				SDL_DestroySurface(icon);
			}
			else if (!data.empty())
				core::log("platform", std::string("Cannot decode the window icon: ") + SDL_GetError());
		}

		_id = SDL_GetWindowID(_sdl);
		SDL_SetWindowHitTest(_sdl, &sdl_window::hit_test_callback, this);
		if (!_can_focus || _offscreen) SDL_SetWindowFocusable(_sdl, false);

		if (_accepts_drops)
		{
			_drop_counted = true;
			++windows_accepting_drops;
		}
		update_drop_support();

		// Leave surface / GPU creation to render::window_device so SDL windows are not locked out of SDL_GPU (Metal/Vulkan).

		update_metrics(false);
		sync_geometry(false);

		auto minimum = _minimum_client;
		if (minimum.is_empty() && _kind == window_kind::app) minimum = {320, 200};
		if (!minimum.is_empty())
		{
			SDL_SetWindowMinimumSize(_sdl, std::max(1, core::round(minimum.cx / _density)),
			                         std::max(1, core::round(minimum.cy / _density)));
		}

		if (!initial_bounds.is_empty()) set_bounds(initial_bounds, _offscreen ? false : options.visible);
		else if (options.visible && !_offscreen) show(true);
		if (options.maximized() && !options.offscreen)
		{
			SDL_MaximizeWindow(_sdl);
			_maximized = true;
		}
		if (options.layered()) SDL_SetWindowOpacity(_sdl, 1.0f);
	}

	sdl_window::~sdl_window()
	{
		destroy();
	}

	sdl_window* sdl_window::parent_native() const
	{
		return _parent ? window_for(_parent) : nullptr;
	}

	platform::window* sdl_window::root()
	{
		// SDL has no native child windows; mirror the Windows root contract by walking only
		// child kinds, not an owned dialog or popup's owner chain.
		if (_kind != window_kind::child) return this;
		auto* result = this;
		for (auto* parent = parent_native(); parent; parent = parent->parent_native()) result = parent;
		return result;
	}

	platform::native_window_handle sdl_window::native_handle() const
	{
		return {platform::native_window_kind::sdl, _sdl};
	}

	void sdl_window::update_metrics(const bool tell_events)
	{
		const auto old_scale = _scale;
		_scale = std::max(0.5, static_cast<double>(SDL_GetWindowDisplayScale(_sdl)));
		_density = std::max(0.5f, SDL_GetWindowPixelDensity(_sdl));
		if (_titlebar_insets.native_buttons) platform::sys::refresh_native_titlebar_insets(_sdl, _titlebar_insets);
		if (tell_events && old_scale != _scale)
		{
			_events.on_event(platform::window_scale_event{_scale});
		}
	}

	void sdl_window::sync_geometry(const bool tell_events)
	{
		if (!_sdl) return;

		int cx = 0;
		int cy = 0;
		SDL_GetWindowSizeInPixels(_sdl, &cx, &cy);
		_extent = {std::max(0, cx), std::max(0, cy)};

		const auto flags = SDL_GetWindowFlags(_sdl);
		_minimized = (flags & SDL_WINDOW_MINIMIZED) != 0;
		_maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
		_occluded = (flags & SDL_WINDOW_OCCLUDED) != 0;
		_full_screen = (flags & SDL_WINDOW_FULLSCREEN) != 0;
		if (_drawn_caption && _kind == window_kind::app && !_offscreen)
			platform::sys::refresh_native_titlebar_insets(_sdl, _titlebar_insets);
		if ((flags & SDL_WINDOW_HIDDEN) != 0 && !_offscreen) _visible = false;

		_bounds = core::recti(screen_origin(), _extent);
		if (!_maximized && !_minimized && !_full_screen && !_extent.is_empty()) _restored = _bounds;

		if (tell_events) notify_size(true);
	}

	void sdl_window::notify_size(const bool force)
	{
		if (!force && !_extent.is_empty()) return;
		_events.on_event(platform::window_size_event{_extent, _minimized});
	}

	core::pointi sdl_window::point_from_window(const float x, const float y) const
	{
		return {core::round(x * _density), core::round(y * _density)};
	}

	core::pointi sdl_window::screen_origin() const
	{
		if (!_sdl) return _bounds.top_left();
		int x = 0;
		int y = 0;
		SDL_GetWindowPosition(_sdl, &x, &y);
		const auto all = displays();
		if (all.empty()) return {core::round(x * _density), core::round(y * _density)};
		return sdl_point_to_physical(static_cast<float>(x), static_cast<float>(y), all);
	}

	SDL_HitTestResult sdl_window::hit_test(const core::pointi p) const
	{
		if (!_sdl) return SDL_HITTEST_NORMAL;
		// Skip the manual inner resize band when the OS supplies a native resizable frame (macOS full-size content
		// view with traffic lights), so it never steals edge clicks or overlaps the native caption buttons.
		if (_drawn_caption && !_titlebar_insets.native_buttons && _resizable && !_maximized && !_full_screen)
		{
			using enum detail::resize_edge;
			switch (detail::resize_edge_at(_extent, p, _scale * std::max(1.0, _resize_scale)))
			{
			case left: return SDL_HITTEST_RESIZE_LEFT;
			case right: return SDL_HITTEST_RESIZE_RIGHT;
			case top: return SDL_HITTEST_RESIZE_TOP;
			case bottom: return SDL_HITTEST_RESIZE_BOTTOM;
			case top_left: return SDL_HITTEST_RESIZE_TOPLEFT;
			case top_right: return SDL_HITTEST_RESIZE_TOPRIGHT;
			case bottom_left: return SDL_HITTEST_RESIZE_BOTTOMLEFT;
			case bottom_right: return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
			case none: break;
			}
		}

		if (!_drawn_caption && _kind != window_kind::dialog) return SDL_HITTEST_NORMAL;
		const auto region = _events.hit_test(p);
		if (region == platform::hit_region::caption) return SDL_HITTEST_DRAGGABLE;
		return SDL_HITTEST_NORMAL;
	}

	SDL_HitTestResult SDLCALL sdl_window::hit_test_callback(SDL_Window*, const SDL_Point* area, void* data)
	{
		const auto* const window = static_cast<const sdl_window*>(data);
		return window && area ? window->hit_test(
									window->point_from_window(static_cast<float>(area->x), static_cast<float>(area->y)))
		                      : SDL_HITTEST_NORMAL;
	}

	void sdl_window::update_caption_hover(const core::pointi loc, platform::window_events& events)
	{
		if (!_drawn_caption) return;
		const auto maximize = events.hit_test(loc) == platform::hit_region::maximize_button;
		if (maximize == _caption_hover) return;
		_caption_hover = maximize;
		events.on_event(platform::window_caption_button_event{maximize ? platform::caption_button_action::hover
		                                                               : platform::caption_button_action::leave,
		                                                      loc});
	}

	void sdl_window::paint_now()
	{
		if (!_dirty || !_sdl || (!_visible && !_offscreen) || _minimized || (_occluded && !_offscreen)) return;
		const auto damage = _damage;
		_damage = {};
		_dirty = false;
		_events.on_event(platform::window_paint_event{damage});
	}

	void sdl_window::destroy()
	{
		// What hears the window go may let go of it there, which then lasts until this returns.
		const platform::dispatch_scope dispatching;
		if (_destroyed) return;
		_destroyed = true;
		_timers.clear();
		release_capture(false);

		// The snapshot keeps ids: destroying a child can release its frame and recursively destroy grandchildren, so a
		// window in it may have gone by its turn.
		std::vector<SDL_WindowID> children;
		for (auto* const candidate : windows())
		{
			if (candidate != this && _id != 0 && candidate->_parent == _id) children.push_back(candidate->id());
		}
		for (const auto child : children)
			if (auto* const window = window_for(child)) window->destroy();

		auto* const sdl = _sdl;
		unregister_window(this);
		_id = 0;
		_visible = false;
		release_drops();
		// Notify listeners while _sdl is still live so GPU swapchains unclaim before SDL_DestroyWindow runs.
		_events.on_event(platform::window_destroyed_event{});
		if (sdl)
		{
			_sdl = nullptr;
			SDL_DestroyWindow(sdl);
		}
	}

	void sdl_window::shutdown_native()
	{
		destroy();
	}

	void sdl_window::native_destroyed()
	{
		if (_destroyed) return;
		_destroyed = true;
		_timers.clear();
		_sdl = nullptr;
		unregister_window(this);
		_id = 0;
		_visible = false;
		release_drops();
		_events.on_event(platform::window_destroyed_event{});
	}

	void sdl_window::set_bounds(const core::recti bounds, const bool visible)
	{
		if (!_sdl) return;
		_bounds = bounds;

		if (!bounds.is_empty())
		{
			if (_kind == platform::window_kind::popup)
			{
				auto* parent = parent_native();
				if (parent && parent->_sdl)
				{
					const auto density = std::max(0.5f, parent->_density);
					const auto origin = parent->screen_origin();
					int x = 0;
					int y = 0;
					if (_stand_in) SDL_GetWindowPosition(parent->_sdl, &x, &y);
					SDL_SetWindowPosition(_sdl, x + core::round((bounds.left - origin.x) / density),
					                      y + core::round((bounds.top - origin.y) / density));
					SDL_SetWindowSize(_sdl, std::max(1, core::round(bounds.width() / density)),
					                  std::max(1, core::round(bounds.height() / density)));
				}
			}
			else
			{
				// Bounds are physical screen pixels. Map the top-left origin through the display layout so
				// mixed-DPI multi-monitor setups (such as a 2x Retina display beside a 1x monitor) land at the
				// exact SDL point coordinates without distorting across displays.
				const auto all = displays();
				float target_scale = 1.0f;
				const auto sdl_pos = all.empty() ? core::pointi{core::round(bounds.left / _density),
				                                                core::round(bounds.top / _density)}
				                                 : physical_point_to_sdl(bounds.top_left(), all, target_scale);
				const auto density = std::max(0.5f, all.empty() ? _density : target_scale);
				SDL_SetWindowPosition(_sdl, sdl_pos.x, sdl_pos.y);
				if (std::abs(density - _density) > 0.001f)
				{
					SDL_SyncWindow(_sdl);
					update_metrics(false);
				}
				SDL_SetWindowSize(_sdl, std::max(1, core::round(bounds.width() / density)),
				                  std::max(1, core::round(bounds.height() / density)));
			}

			// SDL gives a window its size once the display server has answered. An agent works the window the moment
			// the call returns, as it does a Windows window that SetWindowPos has sized, so the answer is waited for.
			if (_offscreen) SDL_SyncWindow(_sdl);
		}

		if (visible) show(true);
		else show(false);
		const auto old_extent = _extent;
		const auto id = _id;
		sync_geometry(false);
		if (old_extent != _extent)
		{
			notify_size(true);
			if (window_for(id) != this) return;
		}
		invalidate({});
	}

	void sdl_window::show(const bool show_window)
	{
		if (!_sdl) return;
		if (show_window)
		{
			if (_offscreen)
			{
				// Shown to the application, as Windows' cloaked window is - it is laid out, painted and hit - and
				// never to the desktop.
				SDL_HideWindow(_sdl);
				_visible = true;
				invalidate({});
				return;
			}
			SDL_ShowWindow(_sdl);
			_visible = true;
			invalidate({});
		}
		else
		{
			SDL_HideWindow(_sdl);
			_visible = false;
		}
	}

	void sdl_window::set_resize_scale(const double scale)
	{
		_resize_scale = scale;
	}

	void sdl_window::set_title(const std::string_view text)
	{
		_title = text;
		if (_sdl) SDL_SetWindowTitle(_sdl, _title.c_str());
	}

	void sdl_window::set_dark_caption(const bool dark)
	{
		if (_sdl && !_offscreen) platform::sys::set_native_dark_caption(_sdl, dark);
	}

	void sdl_window::focus()
	{
		if (_sdl && !_offscreen && _can_focus && _enabled)
		{
			SDL_RaiseWindow(_sdl);
		}
	}

	void sdl_window::capture(const bool capture_mouse)
	{
		if (!_sdl || _capture == capture_mouse) return;
		_capture = capture_mouse;
		SDL_CaptureMouse(capture_mouse);
	}

	void sdl_window::release_capture(const bool notify)
	{
		if (!_capture) return;
		_capture = false;
		SDL_CaptureMouse(false);
		if (notify)
		{
			_events.on_event(platform::window_cancel_mode_event{});
		}
	}

	void sdl_window::set_cursor(const platform::cursor cursor)
	{
		_cursor = cursor;
		apply_cursor(cursor);
	}

	core::pointi sdl_window::cursor_location() const
	{
		if (!_sdl) return {-1, -1};
		float x = 0;
		float y = 0;
		if (SDL_GetMouseFocus() == _sdl)
		{
			SDL_GetMouseState(&x, &y);
			return point_from_window(x, y);
		}
		SDL_GetGlobalMouseState(&x, &y);
		const auto all = displays();
		const auto screen = all.empty() ? core::pointi{core::round(x * _density), core::round(y * _density)}
		                                : sdl_point_to_physical(x, y, all);
		return screen_to_client(screen);
	}

	core::pointi sdl_window::client_to_screen(const core::pointi p) const
	{
		return p + screen_origin();
	}

	core::pointi sdl_window::screen_to_client(const core::pointi p) const
	{
		return p - screen_origin();
	}

	void sdl_window::invalidate(const core::recti bounds)
	{
		if (!_sdl) return;
		const auto client = core::recti(0, 0, _extent.cx, _extent.cy);
		const auto area = bounds.is_empty() ? client : bounds.intersection(client);
		if (!bounds.is_empty() && area.is_empty()) return;
		_damage = bounds.is_empty() || _damage.is_empty() ? area : _damage.make_union(area);
		_dirty = true;
	}

	void sdl_window::scroll(const int, const int, const core::recti bounds)
	{
		invalidate(bounds);
	}

	uint64_t sdl_window::next_timer_due() const
	{
		uint64_t result = UINT64_MAX;
		for (const auto& [id, timer] : _timers) result = std::min(result, timer.due);
		return result;
	}

	void sdl_window::start_timer(const uint32_t id, const std::chrono::milliseconds interval)
	{
		if (id == 0 || interval <= std::chrono::milliseconds::zero())
		{
			stop_timer(id);
			return;
		}
		const auto period = static_cast<uint64_t>(std::max<uint32_t>(1, platform::detail::backend_ms(interval)));
		_timers[id] = {id, period, SDL_GetTicks() + period};
	}

	void sdl_window::stop_timer(const uint32_t id)
	{
		_timers.erase(id);
	}

	void sdl_window::fire_timers(const uint64_t now)
	{
		std::vector<uint32_t> due;
		for (const auto& [id, timer] : _timers)
		{
			if (timer.due <= now) due.push_back(id);
		}

		for (const auto id : due)
		{
			auto found = _timers.find(id);
			if (found == _timers.end()) continue;
			found->second.due = std::max(found->second.due + found->second.period, now + 1);
			_events.on_event(platform::window_timer_event{id});
		}
	}

	void sdl_window::sys_command(const platform::sys_command_type command)
	{
		if (!_sdl) return;
		switch (command)
		{
		case platform::sys_command_type::minimize: SDL_MinimizeWindow(_sdl); break;
		case platform::sys_command_type::maximize: SDL_MaximizeWindow(_sdl); break;
		case platform::sys_command_type::restore: SDL_RestoreWindow(_sdl); break;
		case platform::sys_command_type::activate:
			if (SDL_GetWindowFlags(_sdl) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(_sdl);
			SDL_ShowWindow(_sdl);
			if (!SDL_RaiseWindow(_sdl)) core::log("window", SDL_GetError());
			break;
		}
	}

	void sdl_window::full_screen(const bool full)
	{
		if (_sdl) SDL_SetWindowFullscreen(_sdl, full);
		_full_screen = full;
	}

	void sdl_window::set_text_input(const bool active, const core::recti caret)
	{
		if (!_sdl) return;
		_text_area = caret;
		if (active && !caret.is_empty())
		{
			const SDL_Rect area{core::round(caret.left / _density), core::round(caret.top / _density),
			                    std::max(1, core::round(caret.width() / _density)),
			                    std::max(1, core::round(caret.height() / _density))};
			SDL_SetTextInputArea(_sdl, &area, 0);
		}

		if (_text_input == active) return;
		_text_input = active;
		if (active) SDL_StartTextInput(_sdl);
		else SDL_StopTextInput(_sdl);
	}

	void sdl_window::save_placement(const platform::setting_file_ptr& store, const std::string_view name)
	{
		if (!store || !_sdl || _kind == window_kind::child) return;
		int x = 0;
		int y = 0;
		int cx = 0;
		int cy = 0;
		SDL_GetWindowPosition(_sdl, &x, &y);
		SDL_GetWindowSize(_sdl, &cx, &cy);
		const auto maximized = (SDL_GetWindowFlags(_sdl) & SDL_WINDOW_MAXIMIZED) != 0;
		store->write({}, name.empty() ? placement_setting_name() : name,
		             std::format("{} {} {} {} {}", x, y, cx, cy, maximized ? 1 : 0));
	}

	bool sdl_window::is_hidden_from_desktop() const
	{
		// SDL's offscreen video driver hides every window; on a display, an offscreen window is never shown.
		return _sdl && _offscreen && (SDL_GetWindowFlags(_sdl) & SDL_WINDOW_HIDDEN) != 0 &&
		       SDL_GetKeyboardFocus() != _sdl;
	}

	platform::window_placement sdl_window::placement() const
	{
		return {_maximized || _minimized || _full_screen ? _restored : _bounds, _maximized};
	}

	bool sdl_window::post_key(const platform::key key, const bool down, const bool repeat)
	{
		if (!_sdl || key == platform::key::none) return false;
		const auto keycode = sdl_key_for(key);

		SDL_Keymod modifier = SDL_KMOD_NONE;
		switch (keycode)
		{
		case SDLK_LSHIFT: modifier = SDL_KMOD_LSHIFT; break;
		case SDLK_RSHIFT: modifier = SDL_KMOD_RSHIFT; break;
		case SDLK_LCTRL: modifier = SDL_KMOD_LCTRL; break;
		case SDLK_RCTRL: modifier = SDL_KMOD_RCTRL; break;
		case SDLK_LALT: modifier = SDL_KMOD_LALT; break;
		case SDLK_RALT: modifier = SDL_KMOD_RALT; break;
		case SDLK_LGUI: modifier = SDL_KMOD_LGUI; break;
		case SDLK_RGUI: modifier = SDL_KMOD_RGUI; break;
		default: break;
		}
		// As SDL reports a modifier's own event: held in its press, released in its release.
		if (down) _posted_mods = static_cast<SDL_Keymod>(_posted_mods | modifier);
		else _posted_mods = static_cast<SDL_Keymod>(_posted_mods & ~modifier);

		SDL_Event event{};
		event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
		event.key.timestamp = SDL_GetTicksNS();
		event.key.windowID = _id;
		SDL_Keymod ignored = SDL_KMOD_NONE;
		// The key between left Shift and Z on ISO keyboards is known by its position, as the window reads it.
		event.key.scancode = key == platform::key::oem_102 ? SDL_SCANCODE_NONUSBACKSLASH
		                                                   : SDL_GetScancodeFromKey(keycode, &ignored);
		event.key.key = keycode;
		event.key.mod = _posted_mods;
		event.key.down = down;
		event.key.repeat = down && repeat;
		return SDL_PushEvent(&event);
	}

	bool sdl_window::post_pointer(const platform::pointer_action action, const platform::pointer_button button,
	                              const core::pointi loc)
	{
		if (!_sdl) return false;
		uint8_t sdl_button = SDL_BUTTON_LEFT;
		switch (button)
		{
		case platform::pointer_button::left: sdl_button = SDL_BUTTON_LEFT; break;
		case platform::pointer_button::middle: sdl_button = SDL_BUTTON_MIDDLE; break;
		case platform::pointer_button::right: sdl_button = SDL_BUTTON_RIGHT; break;
		case platform::pointer_button::x1: sdl_button = SDL_BUTTON_X1; break;
		case platform::pointer_button::x2: sdl_button = SDL_BUTTON_X2; break;
		}

		// Client pixels are SDL's window points at the window's pixel density.
		const auto density = std::max(0.5f, _density);
		const auto x = static_cast<float>(loc.x) / density;
		const auto y = static_cast<float>(loc.y) / density;
		SDL_Event event{};
		if (action == platform::pointer_action::leave)
		{
			_posted_buttons = 0;
			event.type = SDL_EVENT_WINDOW_MOUSE_LEAVE;
			event.window.timestamp = SDL_GetTicksNS();
			event.window.windowID = _id;
			return SDL_PushEvent(&event);
		}
		if (action == platform::pointer_action::move)
		{
			event.type = SDL_EVENT_MOUSE_MOTION;
			event.motion.timestamp = SDL_GetTicksNS();
			event.motion.windowID = _id;
			event.motion.state = _posted_buttons;
			event.motion.x = x;
			event.motion.y = y;
			return SDL_PushEvent(&event);
		}

		const auto down = action != platform::pointer_action::up;
		if (down) _posted_buttons |= SDL_BUTTON_MASK(sdl_button);
		else _posted_buttons &= ~SDL_BUTTON_MASK(sdl_button);
		event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
		event.button.timestamp = SDL_GetTicksNS();
		event.button.windowID = _id;
		event.button.button = sdl_button;
		event.button.down = down;
		// SDL counts a double click's second press as a press of two clicks.
		event.button.clicks = action == platform::pointer_action::double_click ? 2 : 1;
		event.button.x = x;
		event.button.y = y;
		return SDL_PushEvent(&event);
	}

	bool sdl_window::post_focus(const bool focused)
	{
		if (!_sdl) return false;
		SDL_Event event{};
		event.type = focused ? SDL_EVENT_WINDOW_FOCUS_GAINED : SDL_EVENT_WINDOW_FOCUS_LOST;
		event.window.timestamp = SDL_GetTicksNS();
		event.window.windowID = _id;
		return SDL_PushEvent(&event);
	}

	void sdl_window::release_drops()
	{
		_dropping = false;
		_dropped.clear();
		if (!_drop_counted) return;

		_drop_counted = false;
		--windows_accepting_drops;
		update_drop_support();
	}

	// SDL names a drag's files only as they are dropped, so while one is over the window there is the pointer alone:
	// drag_over is given data that offers nothing, with the position and the keys. The files of a drop are gathered and
	// handed over once, when SDL ends it, where it last was; a drag that ends with none has left, or carried text. SDL
	// takes every drag as a copy and cannot tell the source what the window would do, so the effect the handler answers
	// is not reported.
	void sdl_window::handle_drop(const SDL_Event& event, platform::window_events& events)
	{
		if (!_accepts_drops || !_enabled)
		{
			_dropping = false;
			_dropped.clear();
			return;
		}

		const auto begin = [this]
		{
			_dropping = true;
			_drop_location.reset();
			_dropped.clear();
		};

		switch (event.type)
		{
		case SDL_EVENT_DROP_BEGIN: begin(); break;
		case SDL_EVENT_DROP_POSITION:
		{
			if (!_dropping) begin();
			platform::note_user_action();
			const auto location = point_from_window(event.drop.x, event.drop.y);
			_drop_location = location;
			const sdl_detail::file_list_data nothing({}, false);
			events.drag_over(nothing, key_state_of(SDL_GetModState()), location);
			break;
		}
		case SDL_EVENT_DROP_FILE:
		{
			if (!event.drop.data) break;
			if (!_dropping) begin();

			if (auto path = sdl_detail::file_path_from_native(event.drop.data))
			{
				_dropped.push_back(*path);
			}
			else
			{
				core::log("window", std::format("A dropped path is not one this reads: {}", event.drop.data));
			}
			break;
		}
		case SDL_EVENT_DROP_COMPLETE:
		{
			if (!_dropping) break;
			_dropping = false;

			auto files = std::move(_dropped);
			_dropped.clear();
			const auto location = _drop_location.value_or(point_from_window(event.drop.x, event.drop.y));
			_drop_location.reset();

			if (files.empty())
			{
				events.on_event(platform::window_drag_leave_event{});
				break;
			}

			platform::note_user_action();
			sdl_detail::file_list_data data(std::move(files), false);
			events.drag_drop(data, key_state_of(SDL_GetModState()), location);
			break;
		}
		default: break;
		}
	}

	void sdl_window::handle_event(const SDL_Event& event)
	{
		if (_destroyed) return;
		auto* const events = &_events;

		switch (event.type)
		{
		case SDL_EVENT_WINDOW_SHOWN:
			if (_offscreen) SDL_HideWindow(_sdl);
			else _visible = true;
			break;
		case SDL_EVENT_WINDOW_HIDDEN:
			if (!_offscreen) _visible = false;
			break;
		case SDL_EVENT_WINDOW_MOVED: sync_geometry(false); break;
		case SDL_EVENT_WINDOW_RESIZED:
		case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
		case SDL_EVENT_WINDOW_METAL_VIEW_RESIZED:
		{
			const auto id = _id;
			sync_geometry(true);
			if (window_for(id) != this) break;
			invalidate({});
			break;
		}
		case SDL_EVENT_WINDOW_EXPOSED:
			_occluded = false;
			invalidate({});
			break;
		case SDL_EVENT_WINDOW_MINIMIZED:
			_minimized = true;
			sync_geometry(true);
			break;
		case SDL_EVENT_WINDOW_MAXIMIZED:
		{
			const auto id = _id;
			_maximized = true;
			_minimized = false;
			sync_geometry(true);
			if (window_for(id) != this) break;
			invalidate({});
			break;
		}
		case SDL_EVENT_WINDOW_RESTORED:
		{
			const auto id = _id;
			_minimized = false;
			_maximized = false;
			sync_geometry(true);
			if (window_for(id) != this) break;
			invalidate({});
			break;
		}
		case SDL_EVENT_WINDOW_OCCLUDED: _occluded = true; break;
		case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
		{
			const auto id = _id;
			update_metrics(true);
			if (window_for(id) != this) break;
			sync_geometry(true);
			invalidate({});
			break;
		}
		case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
		case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
		case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
		{
			const auto id = _id;
			update_metrics(true);
			if (window_for(id) != this) break;
			sync_geometry(true);
			invalidate({});
			break;
		}
		case SDL_EVENT_WINDOW_FOCUS_GAINED:
			if (!_can_focus) break;
			_has_focus = true;
			events->on_event(platform::window_activated_event{true});
			events->on_event(platform::window_focus_event{true});
			break;
		case SDL_EVENT_WINDOW_FOCUS_LOST:
			_has_focus = false;
			_caption_pressed = false;
			if (_text_input)
			{
				SDL_StopTextInput(_sdl);
				_text_input = false;
			}
			release_capture(true);
			events->on_event(platform::window_activated_event{false});
			events->on_event(platform::window_focus_event{false});
			break;
		case SDL_EVENT_WINDOW_MOUSE_LEAVE:
		{
			const auto captured = _capture;
			const auto caption_hover = _caption_hover;
			if (caption_hover)
			{
				_caption_hover = false;
				events->on_event(
					platform::window_caption_button_event{platform::caption_button_action::leave, cursor_location()});
			}
			if (!captured)
				events->on_event(platform::window_pointer_event{platform::pointer_action::leave});
			break;
		}
		case SDL_EVENT_WINDOW_CLOSE_REQUESTED: events->on_event(platform::window_close_event{}); break;
		case SDL_EVENT_WINDOW_DESTROYED: native_destroyed(); break;
		case SDL_EVENT_MOUSE_MOTION:
		{
			platform::note_user_action();
			const auto loc = point_from_window(event.motion.x, event.motion.y);
			update_caption_hover(loc, *events);
			events->on_event(platform::window_pointer_event{platform::pointer_action::move,
			                                                platform::pointer_button::left, loc,
			                                                key_state_of(SDL_GetModState())});
			break;
		}
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
		{
			if (!is_pointer_button(event.button.button) || !_enabled) break;
			platform::note_user_action();
			const auto loc = point_from_window(event.button.x, event.button.y);
			const auto button = pointer_button_of(event.button.button);
			const auto down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
			const auto caption_region = _drawn_caption ? events->hit_test(loc) : platform::hit_region::client;
			if (_drawn_caption && button == platform::pointer_button::left &&
			    (caption_region == platform::hit_region::maximize_button || (!down && _caption_pressed)))
			{
				if (down)
				{
					_caption_pressed = true;
					events->on_event(
						platform::window_caption_button_event{platform::caption_button_action::press, loc});
				}
				else if (_caption_pressed)
				{
					_caption_pressed = false;
					events->on_event(
						platform::window_caption_button_event{platform::caption_button_action::release, loc});
				}
				break;
			}
			if (down && button == platform::pointer_button::left) capture(true);
			if (down)
			{
				const auto action = event.button.clicks >= 2 ? platform::pointer_action::double_click
				                                             : platform::pointer_action::down;
				events->on_event(
					platform::window_pointer_event{action, button, loc, key_state_of(SDL_GetModState())});
			}
			else
			{
				const auto screen = client_to_screen(loc);
				const auto id = _id;
				events->on_event(platform::window_pointer_event{platform::pointer_action::up, button, loc,
				                                                key_state_of(SDL_GetModState())});
				if (button == platform::pointer_button::left && window_for(id) == this) release_capture(false);
				if (button == platform::pointer_button::right)
					events->on_event(platform::window_context_menu_event{screen, false});
			}
			break;
		}
		case SDL_EVENT_MOUSE_WHEEL:
		{
			if (!_enabled) break;
			// On macOS, SDL sets SDL_MOUSEWHEEL_FLIPPED when Natural Scrolling is enabled and event.wheel already
			// carries the natural scroll direction; negating it would invert scrolling opposite to system settings.
#ifdef __APPLE__
			constexpr float flip = 1.0f;
#else
			const auto flip = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
#endif
			const auto loc = point_from_window(event.wheel.mouse_x, event.wheel.mouse_y);
			const auto keys = key_state_of(SDL_GetModState());
			const auto dy = static_cast<int>(std::lround(event.wheel.y * flip * 120.0f));
			const auto dx = static_cast<int>(std::lround(event.wheel.x * flip * 120.0f));
			if (dy != 0) events->on_event(platform::window_wheel_event{loc, dy, platform::wheel_axis::vertical, keys});
			if (dx != 0)
				events->on_event(platform::window_wheel_event{loc, dx, platform::wheel_axis::horizontal, keys});
			break;
		}
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
		{
			// The key between left Shift and Z on ISO keyboards is VK_OEM_102 on Windows; its keycode is whatever the
			// layout prints there, so it is known by its position.
			const auto key = event.key.scancode == SDL_SCANCODE_NONUSBACKSLASH ? platform::key::oem_102
			                                                                   : to_key(event.key.key);
			if (key == platform::key::none || !_enabled) break;
			auto keys = key_state_of(event.key.mod);
			keys.repeat = event.type == SDL_EVENT_KEY_DOWN && event.key.repeat;
			platform::note_user_action();
			const auto system = platform::alt_activates_menu_bar && (keys.alt || key == platform::key::f10);
			if (event.type == SDL_EVENT_KEY_DOWN)
			{
				if (event.key.key == SDLK_APPLICATION ||
				    (event.key.key == SDLK_F10 && (event.key.mod & SDL_KMOD_SHIFT)))
				{
					events->on_event(platform::window_context_menu_event{{-1, -1}, true});
					break;
				}
				events->on_event(platform::window_key_down_event{key, keys, system});
			}
			else
			{
				events->on_event(platform::window_key_up_event{key, keys, system});
			}
			break;
		}
		case SDL_EVENT_TEXT_INPUT:
			if (_enabled && event.text.text) events->on_event(platform::window_text_event{event.text.text});
			break;
		case SDL_EVENT_TEXT_EDITING:
			if (_enabled)
			{
				events->on_event(platform::window_text_editing_event{event.edit.text ? std::string_view(event.edit.text)
				                                                                     : std::string_view{},
				                                                     event.edit.start, event.edit.length});
			}
			break;
		case SDL_EVENT_DROP_BEGIN:
		case SDL_EVENT_DROP_POSITION:
		case SDL_EVENT_DROP_FILE:
		case SDL_EVENT_DROP_TEXT:
		case SDL_EVENT_DROP_COMPLETE: handle_drop(event, *events); break;
		case SDL_EVENT_PINCH_BEGIN:
		case SDL_EVENT_PINCH_UPDATE:
		case SDL_EVENT_PINCH_END:
		{
			const auto begins = event.type == SDL_EVENT_PINCH_BEGIN;
			int delta = 0;
			if (begins || event.type == SDL_EVENT_PINCH_END)
			{
				_pinch_pending = 0.0;
			}
			else
			{
				// Accumulate sub-unit pinch deltas across updates so slow Mac trackpad pinches don't round away.
				_pinch_pending += (static_cast<double>(event.pinch.scale) - 1.0) * 120.0;
				delta = static_cast<int>(std::trunc(_pinch_pending));
				_pinch_pending -= delta;
				if (delta == 0) break;
			}
			events->on_event(platform::gesture_event{platform::pinch_gesture{cursor_location(), delta, begins}});
			break;
		}
		default: break;
		}
	}
}

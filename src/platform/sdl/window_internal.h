// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The SDL window's state, which the window and the event loop share.

#pragma once

#include "libdesktop/platform.h"

#include <SDL3/SDL.h>

namespace platform::sdl_detail
{
	SDL_Surface* load_window_icon(std::span<const uint8_t> data);

	class sdl_window final : public platform::window
	{
		struct timer
		{
			uint32_t id = 0;
			uint64_t period = 0;
			uint64_t due = 0;
		};

		SDL_Window* _sdl = nullptr;
		SDL_WindowID _id = 0;
		platform::window_kind _kind = platform::window_kind::popup;
		platform::window_events& _events;
		// The window that owns this one, by its id: none once it has gone.
		SDL_WindowID _parent = 0;
		core::recti _bounds;
		core::sizei _extent;
		core::sizei _minimum_client;
		std::string _title;
		platform::cursor _cursor = platform::cursor::normal;
		std::map<uint32_t, timer> _timers;
		bool _visible = false;
		bool _enabled = true;
		bool _can_focus = true;
		bool _layered = false;
		bool _offscreen = false;
		bool _drawn_caption = false;
		bool _resizable = true;
		bool _container = false;
		bool _accepts_drops = false;
		bool _has_focus = false;
		bool _capture = false;
		bool _minimized = false;
		bool _maximized = false;
		bool _occluded = false;
		bool _full_screen = false;
		bool _text_input = false;
		bool _caption_hover = false;
		bool _caption_pressed = false;
		bool _dirty = false;
		bool _destroyed = false;
		// A popup made as a borderless window of its own, where SDL has no popup windows: placed in screen coordinates,
		// where its parent is plus where in its parent it opens, rather than in its parent's.
		bool _stand_in = false;
		// Where the window returns when restored: its bounds the last time it was neither maximized, minimized nor
		// full screen, which SDL keeps no record of.
		core::recti _restored;
		// What posted input holds down, as the events a keyboard and mouse send carry it.
		SDL_Keymod _posted_mods = SDL_KMOD_NONE;
		SDL_MouseButtonFlags _posted_buttons = 0;
		// The drop in progress here: whether SDL has begun one, where it last was, and the files it has named.
		bool _dropping = false;
		bool _drop_counted = false;
		std::optional<core::pointi> _drop_location;
		std::vector<core::file_path> _dropped;
		core::recti _damage;
		core::recti _text_area;
		double _scale = 1.0;
		double _resize_scale = 1.0;
		float _density = 1.0f;
		// Sub-detent remainder of trackpad pinch updates so slow macOS pinches do not round to zero.
		double _pinch_pending = 0.0;
		platform::titlebar_insets _titlebar_insets;

		void update_metrics(bool tell_events);
		void sync_geometry(bool tell_events);
		void notify_size(bool force = false);
		void paint_now();
		void update_caption_hover(core::pointi loc, platform::window_events& events);
		void handle_event(const SDL_Event& event);
		void handle_drop(const SDL_Event& event, platform::window_events& events);
		void release_drops();
		void native_destroyed();
		void release_capture(bool notify);
		core::pointi point_from_window(float x, float y) const;
		core::pointi screen_origin() const;
		static SDL_HitTestResult SDLCALL hit_test_callback(SDL_Window* window, const SDL_Point* area, void* data);

		friend void register_window(sdl_window* window);
		friend void unregister_window(sdl_window* window);
		friend sdl_window* window_for(SDL_WindowID id);
		friend std::vector<sdl_window*> windows();

	public:
		sdl_window(const platform::window_options& options, platform::window_events& events);
		~sdl_window() override;

		bool valid() const { return _sdl != nullptr; }
		SDL_Window* native() const { return _sdl; }
		sdl_window* parent_native() const;
		SDL_WindowID id() const { return _id; }
		bool dirty() const { return _dirty; }
		bool can_focus() const { return _can_focus; }
		bool has_capture() const { return _capture; }
		bool accepts_input() const { return _enabled && !_destroyed; }
		uint64_t next_timer_due() const;
		void fire_timers(uint64_t now);
		void dispatch(const SDL_Event& event) { handle_event(event); }
		SDL_HitTestResult hit_test(core::pointi p) const;
		core::pointi event_location(float x, float y) const { return point_from_window(x, y); }
		void shutdown_native();
		void notify_created() { _events.on_event(platform::window_created_event{this}); }

		platform::native_window_handle native_handle() const override;
		platform::window_kind kind() const override { return _kind; }
		void destroy() override;
		core::recti bounds() const override { return _bounds; }
		void set_bounds(core::recti bounds, bool visible) override;
		core::sizei client_extent() const override { return _extent; }
		void show(bool show) override;
		bool is_visible() const override { return _visible && !_destroyed; }
		void enable(bool enable) override { _enabled = enable; }
		bool is_enabled() const override { return _enabled && !_destroyed; }
		void set_title(std::string_view text) override;
		std::string title() const override { return _title; }
		void focus() override;
		bool has_focus() const override { return _has_focus; }
		void capture(bool capture) override;
		void set_cursor(platform::cursor cursor) override;
		core::pointi cursor_location() const override;
		core::pointi client_to_screen(core::pointi p) const override;
		core::pointi screen_to_client(core::pointi p) const override;
		double scale() const override { return _scale; }
		void set_resize_scale(double scale) override;
		void invalidate(core::recti bounds = {}) override;
		void update_now() override { paint_now(); }
		void scroll(int dx, int dy, core::recti bounds) override;
		void start_timer(uint32_t id, std::chrono::milliseconds interval) override;
		void stop_timer(uint32_t id) override;
		platform::window* root() override;
		bool is_minimized() const override { return _minimized; }
		bool is_maximized() const override { return _maximized; }
		bool is_occluded() const override
		{
			return _offscreen ? !_sdl || _minimized : _occluded || _minimized || !_visible;
		}
		bool is_hidden_from_desktop() const override;
		platform::window_placement placement() const override;
		void sys_command(platform::sys_command_type command) override;
		void full_screen(bool full) override;
		platform::titlebar_insets native_titlebar_insets() const override { return _titlebar_insets; }
		bool is_full_screen() const override { return _full_screen; }
		void set_text_input(bool active, core::recti caret) override;
		void save_placement(const platform::setting_file_ptr& store, std::string_view name) override;
		void set_dark_caption(bool dark) override;
		bool post_key(platform::key k, bool down, bool repeat) override;
		bool post_pointer(platform::pointer_action action, platform::pointer_button button, core::pointi loc) override;
		bool post_focus(bool focused) override;
	};

	// The event loop owns the SDL-ID map; window.cpp uses these hooks without depending on its
	// application state or naming UI/render types.
	platform::key_state key_state_from_sdl(SDL_Keymod mod);
	platform::key key_from_sdl(SDL_Keycode key);
	// The SDL keycode for a platform key code: key_from_sdl's inverse.
	SDL_Keycode sdl_key_for(platform::key key);

	void register_window(sdl_window* window);
	void unregister_window(sdl_window* window);
	sdl_window* window_for(SDL_WindowID id);
	std::vector<sdl_window*> windows();
	// Refreshes cached primary-display metrics on the UI thread so worker threads never call AppKit/Cocoa APIs.
	void refresh_display_metrics();

	// A display as SDL gives it - its bounds and usable area in SDL's coordinates, its content scale, and its
	// non-overlapping physical-pixel placement (matching Windows' Per-Monitor-V2 virtual desktop even when two
	// displays carry different scales, such as a Retina display beside a 1x monitor).
	struct display_geometry
	{
		SDL_DisplayID id = 0;
		SDL_Rect bounds{};
		SDL_Rect usable{};
		float scale = 1.0f;
		core::recti physical_bounds;
		core::recti physical_usable;
	};

	std::vector<display_geometry> displays();
	// Assigns non-overlapping physical_bounds and physical_usable to a list of SDL displays (pure geometry, testable
	// without a display server).
	void layout_physical_displays(std::vector<display_geometry>& all);
	core::recti physical_rect(const SDL_Rect& rect, float scale);
	core::pointi sdl_point_to_physical(float x, float y, const std::vector<display_geometry>& all);
	core::pointi physical_point_to_sdl(core::pointi p, const std::vector<display_geometry>& all, float& scale_out);
	// The display that a rectangle of physical pixels overlaps most, the first where it overlaps none; null where there
	// are no displays.
	const display_geometry* display_at(core::recti physical, const std::vector<display_geometry>& all);
}

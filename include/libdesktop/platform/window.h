// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A native window and the events it reports. The platform never draws into a window -
// render binds a device to it - and knows nothing of what is shown there: ui's frames and an
// application that draws for itself both implement window_events.

#pragma once

#include "libdesktop/core.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/platform/settings.h"

namespace platform
{
	enum class window_kind
	{
		// The application's top-level window: its caption, its place on the taskbar, and the system's
		// messages - power, session, theme and devices - reported as system_event.
		app,
		// An owned top-level window over another. A modal wait is the caller's (run_modal_loop).
		dialog,
		// An owned popup that never activates: a menu, a completion list, a tooltip or a bubble.
		popup,
		// A region of its parent with a native surface of its own, where child_windows() is true.
		child,
		// A borderless top-level window owned by the application's window, at the bounds it is given - a monitor's -
		// in that monitor's scale, that never takes the keyboard: what the application shows on another screen.
		presentation,
	};

	// Windows gives a child window a surface of its own; SDL does not, so there a caller composes
	// child regions into its parent's surface itself.
	bool child_windows();

	// What a point in a window with a drawn caption is, as its events answer it. The resize edges are
	// the platform's own, from the window's state and DPI, and are never asked.
	enum class hit_region
	{
		client,
		// A drawn control is under the pointer, not a caption drag target.
		control,
		caption,
		// Reported to the system as the maximize button, which is what Windows 11 offers snap
		// layouts over; its hover, press and release arrive as caption_button events.
		maximize_button,
	};

	enum class pointer_button
	{
		left,
		middle,
		right,
		x1,
		x2
	};

	enum class caption_button_action
	{
		hover,
		leave,
		press,
		release
	};

	// What the pointer did: moved, a button pressed, let go or pressed twice, or left the window. What ui::send_pointer
	// and window::post_pointer give, as the system gives it.
	enum class pointer_action
	{
		move,
		down,
		up,
		double_click,
		leave
	};

	// The pointer, at every layer alike - a frame's host, the controller it hit tests to and a drawn control each
	// hear one - in the receiver's own client pixels. A press, a release and a double click name their button; every
	// button reaches each, so a receiver that answers one button checks which.
	struct pointer_event
	{
		core::pointi loc{};
		pointer_button button = pointer_button::left;
		key_state keys{};
		// Moving while a press made over the receiver holds the pointer: it hears it wherever it goes until the button
		// is let go.
		bool captured = false;
	};

	// The wheel turned, or a touchpad scrolled, along axis: delta in the platform's units, 120 to a detent, positive
	// turning the wheel away from the user.
	struct wheel_event
	{
		core::pointi loc{};
		int delta = 0;
		wheel_axis axis = wheel_axis::vertical;
		key_state keys{};
	};

	struct window_placement
	{
		core::recti bounds;
		bool maximized = false;
	};

	// The native placement setting name is platform-specific while the UI remains portable.
	std::string_view placement_setting_name();
	std::optional<window_placement> read_placement(const setting_file_ptr& store, std::string_view name);

	struct window_options
	{
		window_kind kind = window_kind::popup;
		// The owner of a dialog or popup, or the parent of a child; null for the application's window.
		class window* parent = nullptr;
		// Screen coordinates, or the parent's client coordinates for a child.
		core::recti bounds;
		// Initial client size in physical client pixels when bounds is empty.
		core::sizei client_size;
		bool visible = false;
		// A real window that paints without appearing or taking focus.
		bool offscreen = false;
		bool maximized = false;
		// An owned popup menu; each platform preserves its native menu focus behaviour.
		bool menu = false;
		// Additional UI scale (for example the large-text preference) used by the resize grab band.
		double resize_scale = 1.0;
		// Whether an ordinary popup may activate and take the keyboard; menu popups use native menu behaviour.
		bool can_focus = true;
		// A popup drawn with per-pixel alpha that the pointer passes through: a bubble.
		bool layered = false;
		bool accepts_drops = false;
		// The application's window draws its own caption; hit_test says where it is.
		bool drawn_caption = false;
		bool resizable = true;
		// Draws nothing itself: the platform fills it with background where its children leave it
		// uncovered, and it is never sent paint.
		bool container = false;
		core::color32 background = 0;
		// Minimum client size in physical client pixels, matching client_extent().
		core::sizei minimum_client;
		std::string title;
	};

	class window;

	// What a native window reports, on the UI thread, in client pixels unless named otherwise.
	class window_events
	{
	public:
		virtual ~window_events() = default;

		virtual void created(window& /*w*/) {}
		virtual void destroyed() {}

		virtual void size_changed(core::sizei /*client*/, bool /*minimized*/) {}
		// Empty damage is the whole client area.
		virtual void paint(core::recti /*damage*/) {}
		virtual void scale_changed(double /*scale*/) {}

		virtual void pointer_move(core::pointi /*loc*/, key_state /*keys*/) {}
		virtual void pointer_leave() {}
		virtual void pointer_down(pointer_button /*button*/, core::pointi /*loc*/, key_state /*keys*/) {}
		virtual void pointer_up(pointer_button /*button*/, core::pointi /*loc*/, key_state /*keys*/) {}
		virtual void double_click(pointer_button /*button*/, core::pointi /*loc*/, key_state /*keys*/) {}
		// True when handled; delta is in the platform's wheel units, 120 to a detent.
		virtual bool wheel(core::pointi /*loc*/, int /*delta*/, wheel_axis /*axis*/, key_state /*keys*/)
		{
			return false;
		}
		virtual bool pinch(core::pointi /*loc*/, int /*delta*/, bool /*begins*/) { return false; }
		virtual void pan_start(core::pointi /*loc*/) {}
		virtual void pan(core::pointi /*start*/, core::pointi /*current*/) {}
		virtual void pan_end(core::pointi /*start*/, core::pointi /*end*/) {}
		virtual bool touch_double_tap(core::pointi /*loc*/) { return false; }

		// Keys carry the platform's key codes (keys:: values). System keys - Alt and F10 combinations -
		// get the platform's default handling only when this answers false.
		virtual bool key_down(char32_t /*key*/, key_state /*keys*/, bool /*system*/) { return false; }
		virtual bool key_up(char32_t /*key*/, key_state /*keys*/, bool /*system*/) { return false; }
		// Typed text, already assembled from surrogate pairs and the input method.
		virtual void text(std::string_view /*utf8*/) {}

		virtual void focus_changed(bool /*has_focus*/) {}
		virtual void activated(bool /*active*/) {}
		// Closing is the handler's decision: it calls window::destroy when it agrees.
		virtual void close_requested() {}
		virtual void context_menu(core::pointi /*screen*/, bool /*from_keyboard*/) {}
		// The pointer capture was taken away.
		virtual void cancel_mode() {}
		virtual void timer(uint32_t /*id*/) {}

		virtual hit_region hit_test(core::pointi /*loc*/) { return hit_region::client; }
		virtual void caption_button(caption_button_action /*action*/, core::pointi /*loc*/) {}

		// A drag over the window, as many times as it moves, and the drop of it; only a window made with accepts_drops
		// hears either. data lists what is dragged, and the keys decide whether the application copies or moves it. On
		// Linux SDL names the files only when they are dropped: drag_over is given data that offers none, and drag_drop
		// the files, once, where the drop was. SDL takes every drag as a copy and cannot be told what the window would
		// do, so on Linux the effect answered goes unreported.
		virtual drop_effect drag_over(const clipboard_data& /*data*/, key_state /*keys*/, core::pointi /*loc*/)
		{
			return drop_effect::none;
		}

		virtual drop_effect drag_drop(clipboard_data& /*data*/, key_state /*keys*/, core::pointi /*loc*/)
		{
			return drop_effect::none;
		}

		// A drag that leaves the window, or ends with nothing the window took.
		virtual void drag_leave() {}

		// The application's window only: power, session, theme, display and device changes.
		virtual void system_event(os_event_type /*e*/) {}
	};

	class window
	{
	public:
		virtual ~window() = default;

		// The native window - an HWND or an SDL_Window* - for an application's own backend.
		virtual std::any native_handle() const = 0;
		virtual window_kind kind() const = 0;
		virtual window* root() { return this; }
		virtual void destroy() = 0;

		// Screen coordinates, or the parent's client coordinates for a child.
		virtual core::recti bounds() const = 0;
		virtual void set_bounds(core::recti bounds, bool visible) = 0;
		virtual core::sizei client_extent() const = 0;
		virtual void show(bool show) = 0;
		virtual bool is_visible() const = 0;
		virtual void enable(bool enable) = 0;
		virtual bool is_enabled() const = 0;
		virtual void set_title(std::string_view text) = 0;
		virtual std::string title() const = 0;

		virtual void focus() = 0;
		virtual bool has_focus() const = 0;
		virtual void capture(bool capture) = 0;
		virtual void set_cursor(cursor c) = 0;
		virtual core::pointi cursor_location() const = 0;
		virtual core::pointi client_to_screen(core::pointi p) const = 0;
		virtual core::pointi screen_to_client(core::pointi p) const = 0;
		virtual double scale() const = 0;
		// The additional UI scale used by the top-level resize grab band.
		virtual void set_resize_scale(double scale) = 0;

		// Empty bounds is the whole client area.
		virtual void invalidate(core::recti bounds = {}) = 0;
		// Paints whatever is invalid now, rather than when the queue next gets to it.
		virtual void update_now() = 0;
		virtual void scroll(int dx, int dy, core::recti bounds) = 0;
		// Ticks the timer id every interval, replacing any timer of that id; a zero interval stops it.
		virtual void start_timer(uint32_t id, std::chrono::milliseconds interval) = 0;
		virtual void stop_timer(uint32_t id) = 0;

		virtual bool is_minimized() const = 0;
		virtual bool is_maximized() const = 0;
		// Nothing drawn now could reach the screen: minimized, cloaked, or behind a secure desktop.
		virtual bool is_occluded() const = 0;
		// Whether the system keeps the window from the desktop while it paints, as an offscreen window asks: shown to
		// the application - laid out, painted and hit - yet cloaked (Windows) or never mapped (Linux), and not the
		// window the keyboard's input goes to.
		virtual bool is_hidden_from_desktop() const = 0;
		// Where the window returns when it is restored, in screen coordinates, and whether it is maximized now: the
		// bounds it has when it is neither maximized nor minimized. SDL does not say, so Linux keeps the last such
		// bounds itself.
		virtual window_placement placement() const = 0;
		virtual void sys_command(sys_command_type command) = 0;
		virtual void full_screen(bool full) = 0;
		// Whether this window's toolbar maximize command may be reported as its native caption button.
		virtual bool presents_caption_button() const { return false; }
		virtual bool is_full_screen() const = 0;

		// Where the input method places its window, while a control takes typing.
		virtual void set_text_input(bool active, core::recti caret) = 0;
		// Draws the system's title bar for a dark window or a light one, to match what the window shows. A window that
		// draws its own caption, and a system that cannot be asked - Linux - keep theirs.
		virtual void set_dark_caption(bool dark) = 0;

		// Input queued on the window as the system queues a person's, for a test or a capture working a window that
		// nobody is using: it arrives through the event loop, between whatever the loop runs, and takes the path real
		// input takes from there. A key posted carries the modifiers posted before it, and types nothing of itself -
		// only Windows makes text from a posted key, as it does from a real one the application declines. loc is in
		// client pixels, and focus is the keyboard arriving or leaving, which activates nothing. False where the
		// system will not queue it.
		virtual bool post_key(char32_t key, bool down, bool repeat) = 0;
		virtual bool post_pointer(pointer_action action, pointer_button button, core::pointi loc) = 0;
		virtual bool post_focus(bool focused) = 0;
		// The application's window and dialogs remember where they were: read_placement gives the saved
		// placement back for the bounds a window is made at.
		virtual void save_placement(const setting_file_ptr& store, std::string_view name) = 0;
	};

	using window_ptr = std::shared_ptr<window>;

	struct window_move
	{
		window* target = nullptr;
		core::recti bounds;
		bool visible = false;
	};

	// Places a host's native children as one operation, deferring redraw until the batch is complete.
	void defer_window_moves(std::span<const window_move> moves);

	// Null when the system refuses one - desktop heap exhaustion, or a session that is ending.
	window_ptr create_window(const window_options& options, std::weak_ptr<window_events> events);

	// The work area of the monitor that bounds, in screen coordinates, falls on most.
	core::recti monitor_work_area(core::recti bounds);

	// One of the screens the desktop spans, in screen coordinates.
	struct monitor
	{
		core::recti bounds;
		// What windows may cover: the bounds less the taskbar and the docks.
		core::recti work_area;
		bool primary = false;
		// What names the screen from one run to the next, for an application to remember one by: on Windows the
		// path of the display plugged in, on Linux what SDL calls it and where it comes among screens of that name.
		std::string id;
		// What the system calls the screen, for a person choosing one: the model the screen reports, where it does,
		// and otherwise empty.
		std::string name;
	};

	// The monitors the desktop spans, the primary first; empty where the system cannot say.
	std::vector<monitor> monitors();
	// The first monitor of all but the one bounds falls on most - where the application can show what it shows on
	// another screen - or none with a single screen. Given a preferred monitor's id, that one wherever it is another;
	// the first other where it is gone or holds the window.
	std::optional<monitor> other_monitor(core::recti bounds, std::span<const monitor> all,
	                                     std::string_view preferred = {});
	// The same, of the monitors the desktop spans now.
	std::optional<monitor> other_monitor(core::recti bounds);
}

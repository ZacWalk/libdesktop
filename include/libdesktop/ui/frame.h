// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI frame hosts, windows, modal bubbles, and focus snapshots.

#pragma once

#include "libdesktop/render.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/fwd.h"
#include "libdesktop/ui/style.h"

namespace ui
{
	enum class close_result
	{
		ok,
		cancel
	};

	class frame_host
	{
	public:
		virtual ~frame_host() = default;

		virtual void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) = 0;
		virtual void on_window_paint(render::draw_context& dc) = 0;

		virtual void on_window_destroy() {}

		// The pointer over the frame, in its client pixels: moving - captured while a press the frame took holds it - a
		// button pressed, let go or pressed twice, and leaving. Every button reaches each, so a host that answers one
		// checks which; its context menu comes from menu(), which the platform raises apart from the right button.
		virtual void on_pointer_move(const platform::pointer_event& /*e*/) {}
		virtual void on_pointer_down(const platform::pointer_event& /*e*/) {}
		virtual void on_pointer_up(const platform::pointer_event& /*e*/) {}
		virtual void on_double_click(const platform::pointer_event& /*e*/) {}
		virtual void on_pointer_leave(const platform::pointer_event& /*e*/) {}
		// True where the host took the turn; otherwise it goes on to the frame holding this one.
		virtual bool on_wheel(const platform::wheel_event& /*e*/) { return false; }

		// A pinch is unambiguous, so it arrives as itself rather than as a wheel wearing a modifier:
		// the modifier then had to be disambiguated by what the pointer was over, and over a grid it
		// meant something else entirely. `begins` opens a gesture, so the accumulator carrying its
		// sub-detent remainder belongs to that gesture rather than to the window. True where the host took it.
		virtual bool on_pinch(const core::pointi /*loc*/, const int /*delta*/, const bool /*begins*/) { return false; }

		virtual void pan_start(const core::pointi /*start_loc*/) {}

		virtual void pan(const core::pointi /*start_loc*/, const core::pointi /*current_loc*/) {}

		virtual void pan_end(const core::pointi /*start_loc*/, const core::pointi /*final_loc*/) {}

		// Returns false when the tap has no touch-specific meaning, so the caller runs the normal double-click.
		virtual bool touch_double_tap(const core::pointi /*location*/) { return false; }

		// Told of the keyboard coming to or leaving one of its controls.
		virtual void focus_changed(const bool /*has_focus*/, const control_ptr& /*child*/) {}

		// Told of the keyboard coming to or leaving a pane, a frame of its own; as any other change of
		// focus unless the host needs to know which.
		virtual void pane_focus_changed(const bool has_focus, const frame_ptr& /*pane*/)
		{
			focus_changed(has_focus, nullptr);
		}

		virtual void tick() {}

		virtual void activate(bool /*is_active*/) {}

		virtual bool key_down(const char32_t /*c*/, const platform::key_state /*keys*/) { return false; }

		virtual void command_hover(const command_ptr& /*c*/, const core::recti /*window_bounds*/) {}

		virtual std::vector<command_ptr> menu(const core::pointi /*loc*/) { return {}; }

		virtual platform::drop_effect drag_over(const platform::clipboard_data& /*data*/,
		                                        const platform::key_state /*keys*/, const core::pointi /*loc*/)
		{
			return platform::drop_effect::none;
		}

		virtual platform::drop_effect drag_drop(platform::clipboard_data& /*data*/, const platform::key_state /*keys*/,
		                                        const core::pointi /*loc*/)
		{
			return platform::drop_effect::none;
		}

		virtual void drag_leave() {}

		virtual bool is_control_area(const core::pointi /*loc*/) { return true; }

		virtual bool is_caption_area(const core::pointi /*loc*/) const { return false; }

		// Whether a press at loc on the frame's own ground - not on a control - gives the frame itself the
		// keyboard, where its style says a press does: a region of controls drawn beside the frame's content
		// answers false, so a press between its controls leaves the keyboard with them.
		virtual bool takes_keyboard_at(const core::pointi /*loc*/) const { return true; }

		virtual void dpi_changed() {}

		// The elements this host draws, each with where its content coordinates sit in the frame - a
		// scrolled region's offset included. The frame finds what it serves among them, and their
		// descendants: the drawn controls, which take the pointer under them, the keyboard when focused
		// and Tab in this order, and the frame elements, whose frames it places after each layout.
		virtual void visit_elements(const std::function<void(const element_ptr&, core::pointi offset)>& /*visit*/) {}
	};

	struct frame_style
	{
		bool hardware_accelerated = false;
		bool child = true;
		bool no_focus = false;
		// Takes the keyboard with a press on its own ground, as a view does; otherwise only its controls do.
		bool can_focus = false;
		bool can_drop = false;
		// A popup drawn with per-pixel alpha that the pointer passes through, faded in and out where
		// animations run: a bubble.
		bool layered = false;
		// A window of its own, owned by the application's window, at the bounds it is placed at - a monitor's - drawn
		// in that monitor's scale, that never takes the keyboard: what the application shows on another screen.
		bool presentation = false;
		// Holds frames and draws nothing of its own, so no surface is made for it: where its frames leave
		// it uncovered it shows its background colour, as a window's border.
		bool container = false;
		// The application draws its caption; false leaves the platform title bar and system menu.
		bool drawn_caption = true;
		// Initial client size in physical client pixels when the placement is empty.
		core::sizei client_size;
		// Minimum client size in physical client pixels, matching platform::window_options.
		core::sizei minimum_client;
		// A real application window that paints without appearing or taking focus.
		bool offscreen = false;
		bool resizable = true;

		// How often a pane ticks; zero never. A window or a dialog ticks default_ticks_per_second times a
		// second whatever this says: an application that wants faster frames sets platform::set_frame_delay
		// and does its work in frame_tick, or asks for each with platform::request_frame.
		std::chrono::milliseconds timer{};

		render::color_style colors = {style::colors.dialog_background, style::colors.dialog_text,
		                              style::colors.dialog_selected_background};

		// A child pane composed into its parent's surface, without a native window or device.
		bool embedded = false;
	};

	// The radio buttons a frame shows check one per group. An application with more than one set in a
	// frame gives each its own id.
	constexpr int radio_group_default = 0;

	// A window a frame shows beside its own: a popup - a menu's level, a list a box drops - a bubble, or what the
	// application shows on another screen.
	struct shown_window
	{
		enum class kind
		{
			popup,
			bubble,
			presentation
		};

		frame_ptr frame;
		kind type = kind::popup;
	};

	// A window, or a region of one, that draws what its host draws: the host's elements, the drawn controls
	// among them, and the frames the frame elements among them place. The application's window, a dialog,
	// a view's pane, a menu's popup and a bubble are all frames, the same on every platform, and any of them
	// can make frames of its own.
	class frame
	{
	public:
		virtual ~frame() = default;

		// The platform's window, where there is one.
		virtual std::any handle() const = 0;
		virtual void destroy() = 0;
		virtual void enable(bool enable) = 0;
		virtual void focus() = 0;
		virtual bool is_visible() const = 0;
		virtual bool has_focus() const = 0;
		virtual core::recti window_bounds() const = 0;
		virtual void window_bounds(core::recti bounds, bool visible) = 0;
		// Native child-window bounds are parent-relative; client points need the full desktop transform.
		virtual core::pointi client_to_screen(core::pointi loc) const = 0;
		// A point on the screen in the frame's own client pixels: client_to_screen's inverse.
		virtual core::pointi screen_to_client(core::pointi loc) const = 0;
		// The frame's client area in its own pixels: its window's, or a pane's region of its parent.
		virtual core::sizei client_extent() const = 0;
		// Pointer input comes to this frame wherever the pointer goes, until it lets go: a drag's, as a press gives it.
		virtual void capture_pointer(bool capture) = 0;
		virtual void show(bool show) = 0;
		virtual void options_changed() = 0;

		virtual void invalidate(core::recti bounds = {}, bool erase = false) = 0;
		virtual void layout() = 0;
		// Presents what the frame last painted again, without painting it: a texture or vertices it draws changed
		// in place - a video frame, a visualisation. Only bounds, in the frame's client pixels, is repainted,
		// where the renderer can limit it; empty is the whole frame.
		virtual void redraw(core::recti bounds = {}) = 0;
		virtual void redraw_now() = 0;
		virtual void scroll(int dx, int dy, core::recti bounds) = 0;
		virtual void track_menu(core::recti button_bounds, const std::vector<command_ptr>& buttons) = 0;

		virtual bool is_enabled() const = 0;
		virtual bool is_occluded() const = 0;
		virtual void set_cursor(platform::cursor cursor) = 0;
		virtual void reset_graphics() = 0;
		virtual core::pointi cursor_location() = 0;
		virtual double scale_factor() const = 0;

		// Gives the keyboard to the first edit or button among the host's controls.
		virtual void focus_first() = 0;
		// The drawn control that holds this frame's keyboard focus, or null.
		virtual control_ptr focused_control() const = 0;

		// Frames of its own: a dialog, a window of its own over this one; a frame of any style; and a bubble.
		virtual dialog_frame_ptr create_dlg(frame_host_weak_ptr host) = 0;
		virtual frame_ptr create_frame(frame_host_weak_ptr host, const frame_style& ft) = 0;
		virtual bubble_window_ptr create_bubble() = 0;

		// The windows of its own it shows now - and those they show, a submenu after the menu it opens from - but not
		// a dialog's, which are the dialog's to show.
		virtual std::vector<shown_window> shown_windows() const { return {}; }
		// Its client area as it shows now, a bubble with the alpha of its shadow and corners; null where it has no
		// window of its own, or the window cannot be captured.
		virtual core::surface_ptr capture() const { return {}; }
	};

	// A frame with a window of its own on the desktop - the application's, or a dialog's: its title, its place, its
	// caption, the system's commands and closing it.
	class window_frame : public frame
	{
	public:
		virtual std::string title() const = 0;
		virtual void title(std::string_view text) = 0;
		// Where the window returns when it is restored, and whether it is maximized; none where the window is not there.
		virtual std::optional<platform::window_placement> placement() const = 0;
		// Writes the placement for the next run to open the window there.
		virtual void save_placement(platform::setting_file_ptr& store) = 0;
		// Draws the platform's title bar dark or light, to match what the window shows. A window that draws its own
		// caption, and a system that cannot be asked, keep theirs.
		virtual void dark_caption(bool dark) = 0;
		virtual bool is_maximized() const = 0;
		virtual bool is_minimized() const = 0;
		virtual void sys_command(platform::sys_command_type command) = 0;
		virtual void full_screen(bool full) = 0;
		// A dialog closes with its answer, cancelled or not.
		virtual void close(bool is_cancel = false) = 0;
	};

	// A dialog's window: its modal wait, its answer and its place over its owner.
	class dialog_frame : public window_frame
	{
	public:
		// Runs the dialog's modal loop until it closes, or the timeout passes, which answers cancel.
		virtual close_result wait_for_close(std::chrono::milliseconds timeout = std::chrono::milliseconds::max()) = 0;
		virtual bool is_canceled() const = 0;
		virtual void position(core::recti bounds) = 0;
	};

	window_frame_ptr create_app_frame(const std::shared_ptr<app>& app, const platform::setting_file_ptr& store,
	                                  const frame_host_weak_ptr& host, const frame_style& style);

	class bubble_frame
	{
	public:
		virtual ~bubble_frame() = default;
		// Shows content, an element of the tree in ui_elements.h, beside bounds.
		virtual void show(const element_ptr& content, core::recti bounds, int x_center, int preferred_size,
		                  bool horizontal) = 0;
		virtual void hide() = 0;
		virtual bool is_visible() const = 0;
	};

	// A frame that does not exist: a host's before it is attached or after it is destroyed, or one whose
	// creation failed - desktop heap exhaustion, or a request made while the session is ending. Its host
	// is still populated, laid out, counted and invalidated, and the dozens of call sites that open a dialog
	// cannot each be asked to test for that, so this stands in for the absent window in one place. The
	// controls its host lays out belong to no window, so they hold what they are given and show nothing,
	// and a dialog on it reports itself cancelled, which is what a dialog that never appeared means. A test
	// overrides what it records.
	class null_frame : public dialog_frame
	{
		class null_bubble final : public bubble_frame
		{
		public:
			void show(const element_ptr&, core::recti, int, int, bool) override {}
			void hide() override {}
			bool is_visible() const override { return false; }
		};

	public:
		std::any handle() const override { return {}; }
		void destroy() override {}
		void enable(bool) override {}
		std::string title() const override { return {}; }
		void title(std::string_view) override {}
		void focus() override {}
		bool is_visible() const override { return false; }
		bool has_focus() const override { return false; }
		core::recti window_bounds() const override { return {}; }
		void window_bounds(core::recti, bool) override {}
		core::pointi client_to_screen(const core::pointi loc) const override { return loc; }
		core::pointi screen_to_client(const core::pointi loc) const override { return loc; }
		core::sizei client_extent() const override { return {}; }
		std::optional<platform::window_placement> placement() const override { return std::nullopt; }
		void save_placement(platform::setting_file_ptr&) override {}
		void capture_pointer(bool) override {}
		void dark_caption(bool) override {}
		void show(bool) override {}
		void options_changed() override {}

		void invalidate(core::recti = {}, bool = false) override {}
		void layout() override {}
		void redraw(core::recti = {}) override {}
		void redraw_now() override {}
		void scroll(int, int, core::recti) override {}
		void track_menu(core::recti, const std::vector<command_ptr>&) override {}
		void close(bool = false) override {}

		bool is_enabled() const override { return false; }
		bool is_maximized() const override { return false; }
		bool is_minimized() const override { return false; }
		// Callers use this to skip drawing, and nothing drawn into an absent window can be seen.
		bool is_occluded() const override { return true; }
		void set_cursor(platform::cursor) override {}
		void reset_graphics() override {}
		void sys_command(platform::sys_command_type) override {}
		void full_screen(bool) override {}
		// Outside every client rect, so hit testing against it resolves to no controller.
		core::pointi cursor_location() override { return {-1, -1}; }
		double scale_factor() const override { return 1.0; }

		void focus_first() override {}
		control_ptr focused_control() const override { return nullptr; }

		dialog_frame_ptr create_dlg(frame_host_weak_ptr) override;
		frame_ptr create_frame(frame_host_weak_ptr, const frame_style&) override;
		bubble_window_ptr create_bubble() override { return std::make_shared<null_bubble>(); }

		// A dialog that could not be shown is one the user did not agree to.
		close_result wait_for_close(std::chrono::milliseconds) override { return close_result::cancel; }
		bool is_canceled() const override { return true; }
		void position(core::recti) override {}
	};

	// Stateless, so one instance serves every host that has no window.
	inline const dialog_frame_ptr& no_frame()
	{
		static const dialog_frame_ptr instance = std::make_shared<null_frame>();
		return instance;
	}

	inline dialog_frame_ptr null_frame::create_dlg(frame_host_weak_ptr)
	{
		return no_frame();
	}

	inline frame_ptr null_frame::create_frame(frame_host_weak_ptr, const frame_style&)
	{
		return no_frame();
	}

	// Where the keyboard is, kept to give it back once a dialog closes: the drawn control that holds it,
	// or the frame that does when no control does.
	struct focus_snapshot
	{
		std::weak_ptr<control> focused;
		frame_weak_ptr window;
	};

	focus_snapshot save_focus();
	void restore_focus(const focus_snapshot& snapshot);

	// Input given to a frame as its window's own events would give it, for an agent or a test working the window from
	// outside: it takes real input's path - hit testing, the drawn controls' focus, pointer capture and keys, then the
	// frame's host - and a modal loop it opens, a dialog's or a menu's, runs inside the call. A press gives its window
	// the keyboard as activating it would, an offscreen one included. While a menu is open its loop has the input
	// first, as it has the platform's: a press outside the menu closes it, keys go to it, and typed text goes nowhere.
	// It is the user's activity as real input is, holding off what waits for the user to go idle
	// (platform::seconds_since_user_action). loc is in the frame's own client pixels. Each answers false where the
	// frame has no window to take it, or its window takes no input while a dialog holds it.
	bool send_pointer(const frame_ptr& frame, platform::pointer_action action, platform::pointer_button button,
	                  core::pointi loc, platform::key_state keys = {});
	// delta is in the platform's wheel units, 120 to a detent; a positive one turns the wheel away from the user.
	bool send_wheel(const frame_ptr& frame, core::pointi loc, int delta, platform::key_state keys = {});
	// The context menu the platform raises at loc once the right button is let go there.
	bool send_context_menu(const frame_ptr& frame, core::pointi loc);
	// A key pressed and let go, and typed text, given to whichever of the application's frames holds the keyboard -
	// or, where none does, to frame. send_text answers false while a menu is open.
	bool send_key(const frame_ptr& frame, char32_t key, platform::key_state keys = {});
	bool send_text(const frame_ptr& frame, std::string_view utf8);
	// A key pressed and held until send_key_up lets it go - a game's held key - without repeating. The press takes
	// send_key's path; the release reaches the window holding the keyboard, or an open menu's loop, which passes it on,
	// even while a dialog holds the window, so no key is left held.
	bool send_key_down(const frame_ptr& frame, char32_t key, platform::key_state keys = {});
	bool send_key_up(const frame_ptr& frame, char32_t key, platform::key_state keys = {});

	// Input queued on the frame's window as the system queues a person's (platform::window::post_key), for a test or
	// a capture that must take the native path: it arrives through the event loop, between steps, as real input does.
	// loc is in the frame's own client pixels. Each answers false where the frame has no window to queue it on.
	bool post_key(const frame_ptr& frame, char32_t key, bool down, bool repeat = false);
	bool post_pointer(const frame_ptr& frame, platform::pointer_action action, platform::pointer_button button,
	                  core::pointi loc);
	bool post_focus(const frame_ptr& frame, bool focused);
	// Whether the system keeps the frame's window from the desktop while it paints, as an offscreen window asks.
	bool is_hidden_from_desktop(const frame_ptr& frame);
	// The platform window the frame draws in - its own, or a pane's parent's - for what a platform call shows over it:
	// platform::show_choice's owner, say, which it is modal to and placed over. Null where the frame has none.
	platform::window* native_window(const frame_ptr& frame);
}

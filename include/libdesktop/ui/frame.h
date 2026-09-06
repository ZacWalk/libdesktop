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
#include "libdesktop/ui/events.h"
#include "libdesktop/ui/fwd.h"
#include "libdesktop/ui/style.h"

namespace ui
{
	enum class close_result
	{
		ok,
		cancel
	};

	// What draws in a frame and hears its input. A host deleted in the middle of an event stays until the event has
	// returned (platform::deferred_deletion), so a host may let go of itself - a popup closing - from its own handler.
	class frame_host : public platform::deferred_deletion<frame_host>
	{
	public:
		~frame_host() override = default;

		virtual void on_window_layout(render::measure_context& mc, core::sizei extent, bool is_minimized) = 0;
		virtual void on_window_paint(render::draw_context& dc) = 0;

		// All input, gesture, focus, timer and lifecycle notifications arrive through one typed variant event.
		// Returns true when handled.
		virtual bool on_event(const frame_event& /*e*/) { return false; }

		// Delivers an event to this host, falling back from pane_focus_changed_event to focus_changed_event when
		// unhandled.
		bool send_event(const frame_event& e)
		{
			if (on_event(e)) return true;
			if (const auto* pf = std::get_if<pane_focus_changed_event>(&e))
				return on_event(focus_changed_event{pf->has_focus, nullptr});
			return false;
		}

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

		virtual bool is_control_area(const core::pointi /*loc*/) { return true; }

		virtual bool is_caption_area(const core::pointi /*loc*/) const { return false; }

		// Whether a press at loc on the frame's own ground - not on a control - gives the frame itself the
		// keyboard, where its style says a press does: a region of controls drawn beside the frame's content
		// answers false, so a press between its controls leaves the keyboard with them.
		virtual bool takes_keyboard_at(const core::pointi /*loc*/) const { return true; }

		// The elements this host draws, each with where its content coordinates sit in the frame - a
		// scrolled region's offset included. The frame finds what it serves among them, and their
		// descendants: the drawn controls, which take the pointer under them, the keyboard when focused
		// and Tab in this order, and the frame elements, whose frames it places after each layout.
		virtual void visit_elements(core::function_ref<void(element&, core::pointi offset)> /*visit*/) {}

		// Non-RTTI downcast for hosts that inherit ui::element_host.
		virtual element_host* as_element_host() noexcept { return nullptr; }
	};

	struct frame_style
	{
		bool hardware_accelerated = false;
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
		// Holds panes and draws nothing of its own: where its panes leave it uncovered it shows its background
		// colour, as a window's border.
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
	};

	// The radio buttons a frame shows check one per group. An application with more than one set in a
	// frame gives each its own id.
	constexpr int radio_group_default = 0;

	// A window a frame shows beside its own: a popup - a menu's level, a list a box drops - a bubble, or what the
	// application shows on another screen. Reported as it shows now; whoever owns the window keeps it.
	struct shown_window
	{
		enum class kind
		{
			popup,
			bubble,
			presentation
		};

		std::reference_wrapper<ui::frame> frame;
		kind type = kind::popup;
	};

	namespace detail
	{
		bubble_window_ptr make_null_bubble();
	}

	// A window, or a region of one, that draws what its host draws: the host's elements, the drawn controls
	// among them, and the panes among them. The application's window, a dialog, a view's pane, a menu's popup and a
	// bubble are all frames, the same on every platform. A frame belongs to whoever made it - the host it draws, or
	// for a pane the element it is - and refers to its host, which outlives it; what else keeps a frame to reach it
	// again keeps its id (find_frame).
	//
	// Safe no-op defaults represent an absent frame (ui::null_frame / ui::no_frame()); the single production
	// implementation overrides every method, and tests inherit ui::null_frame and override only what they record.
	class frame : public platform::deferred_deletion<frame>
	{
	public:
		frame() noexcept;
		~frame() override;
		frame(const frame&) = delete;
		frame& operator=(const frame&) = delete;

		[[nodiscard]] frame_id id() const noexcept { return _id; }
		// The host it draws, while it draws one: null for a frame with none, or one going.
		virtual frame_host* listener() const { return nullptr; }

		// The platform's window, where there is one.
		virtual platform::native_window_handle handle() const { return {}; }
		virtual void destroy() {}
		virtual void enable(bool /*enable*/) {}
		virtual void focus() {}
		virtual bool is_visible() const { return false; }
		virtual bool has_focus() const { return false; }
		virtual core::recti window_bounds() const { return {}; }
		virtual void window_bounds(core::recti /*bounds*/, bool /*visible*/) {}
		// Native child-window bounds are parent-relative; client points need the full desktop transform.
		virtual core::pointi client_to_screen(const core::pointi loc) const { return loc; }
		// A point on the screen in the frame's own client pixels: client_to_screen's inverse.
		virtual core::pointi screen_to_client(const core::pointi loc) const { return loc; }
		// The frame's client area in its own pixels: its window's, or a pane's region of its parent.
		virtual core::sizei client_extent() const { return {}; }
		// Pointer input comes to this frame wherever the pointer goes, until it lets go: a drag's, as a press gives it.
		virtual void capture_pointer(bool /*capture*/) {}
		virtual void show(bool /*show*/) {}
		virtual void options_changed() {}

		virtual void invalidate(core::recti /*bounds*/ = {}, bool /*erase*/ = false) {}
		virtual void layout() {}
		// Presents what the frame last painted again, without painting it: a texture or vertices it draws changed
		// in place - a video frame, a visualisation. Only bounds, in the frame's client pixels, is repainted,
		// where the renderer can limit it; empty is the whole frame.
		virtual void redraw(core::recti /*bounds*/ = {}) {}
		virtual void redraw_now() {}
		virtual void scroll(int /*dx*/, int /*dy*/, core::recti /*bounds*/) {}
		virtual void track_menu(core::recti /*button_bounds*/, const std::vector<command_ptr>& /*buttons*/) {}

		virtual bool is_enabled() const { return false; }
		// Callers use this to skip drawing, and nothing drawn into an absent window can be seen.
		virtual bool is_occluded() const { return true; }
		virtual void set_cursor(platform::cursor /*cursor*/) {}
		virtual void reset_graphics() {}
		// Outside every client rect, so hit testing against it resolves to no controller.
		virtual core::pointi cursor_location() { return {-1, -1}; }
		virtual double scale_factor() const { return 1.0; }

		// Gives the keyboard to the first edit or button among the host's controls.
		virtual void focus_first() {}
		// The drawn control that holds this frame's keyboard focus, or null.
		virtual control* focused_control() const { return nullptr; }

		// Frames of its own, each drawing host, which outlives it, and each the caller's to keep: a dialog, a window of
		// its own over this one; a popup, a bubble or a presentation window of the style asked for; and a bubble.
		virtual dialog_frame_ptr create_dlg(frame_host& host);
		virtual frame_ptr create_frame(frame_host& host, const frame_style& ft);
		virtual bubble_window_ptr create_bubble();

		// The windows of its own it shows now - and those they show, a submenu after the menu it opens from - but not
		// a dialog's, which are the dialog's to show.
		virtual std::vector<shown_window> shown_windows() const { return {}; }
		// Its client area as it shows now, a bubble with the alpha of its shadow and corners; null where it has no
		// window of its own, or the window cannot be captured.
		virtual core::surface_ptr capture() const { return {}; }

		// Non-RTTI downcast for frames that implement window_frame.
		virtual window_frame* as_window_frame() noexcept { return nullptr; }

	protected:
		// Deleted during an event, it is no longer found by id, though it is destroyed once the event returns.
		void released() noexcept override;

	private:
		const frame_id _id;
	};

	// The frame with this id while it lives; null once it has gone, or for an id no frame had.
	[[nodiscard]] frame* find_frame(frame_id id) noexcept;
	[[nodiscard]] inline window_frame* find_window_frame(const frame_id id) noexcept
	{
		auto* const f = find_frame(id);
		return f ? f->as_window_frame() : nullptr;
	}

	// A frame with a window of its own on the desktop - the application's, or a dialog's: its title, its place, its
	// caption, the system's commands and closing it.
	class window_frame : public frame
	{
	public:
		window_frame* as_window_frame() noexcept override { return this; }
		virtual std::string title() const { return {}; }
		virtual void title(std::string_view /*text*/) {}
		// Where the window returns when it is restored, and whether it is maximized; none where the window is not there.
		virtual std::optional<platform::window_placement> placement() const { return std::nullopt; }
		// Writes the placement for the next run to open the window there.
		virtual void save_placement(platform::setting_file_ptr& /*store*/) {}
		// Draws the platform's title bar dark or light, to match what the window shows. A window that draws its own
		// caption, and a system that cannot be asked, keep theirs.
		virtual void dark_caption(bool /*dark*/) {}
		virtual bool is_maximized() const { return false; }
		virtual bool is_minimized() const { return false; }
		virtual void sys_command(platform::sys_command_type /*command*/) {}
		virtual void full_screen(bool /*full*/) {}
		// Safe insets reserved for native OS window caption buttons (macOS traffic lights inside full-size content).
		virtual platform::titlebar_insets native_titlebar_insets() const { return {}; }
		// A dialog closes with its answer, cancelled or not.
		virtual void close(bool /*is_cancel*/ = false) {}
	};

	// A dialog's window: its modal wait, its answer and its place over its owner.
	class dialog_frame : public window_frame
	{
	public:
		// Runs the dialog's modal loop until it closes, or the timeout passes, which answers cancel.
		virtual close_result wait_for_close(std::chrono::milliseconds /*timeout*/ = std::chrono::milliseconds::max())
		{
			return close_result::cancel;
		}
		virtual bool is_canceled() const { return true; }
		virtual void position(core::recti /*bounds*/) {}
	};

	// The application's window, drawing host and belonging to it: app and host outlive it.
	window_frame_ptr create_app_frame(app& app, const platform::setting_file_ptr& store, frame_host& host,
	                                  const frame_style& style);

	class bubble_frame
	{
	public:
		virtual ~bubble_frame() = default;
		// Shows content, an element of the tree in ui/elements.h, beside bounds.
		virtual void show(element_ptr content, core::recti bounds, int x_center, int preferred_size,
		                  bool horizontal) = 0;
		virtual void hide() = 0;
		virtual bool is_visible() const = 0;
	};

	// A frame that does not exist: a host's before it is attached or after it is destroyed, or one whose
	// creation failed - desktop heap exhaustion, or a request made while the session is ending. Its host
	// is still populated, laid out, counted and invalidated, and a dialog on it reports itself cancelled.
	// A test inherits this and overrides only what it records.
	class null_frame : public dialog_frame
	{
	};

	inline dialog_frame_ptr frame::create_dlg(frame_host&)
	{
		return std::make_unique<null_frame>();
	}

	inline frame_ptr frame::create_frame(frame_host&, const frame_style&)
	{
		return std::make_unique<null_frame>();
	}

	inline bubble_window_ptr frame::create_bubble()
	{
		return detail::make_null_bubble();
	}

	// Stateless, so one instance serves every host that has no window.
	inline dialog_frame& no_frame()
	{
		static null_frame instance;
		return instance;
	}

	// Where the keyboard is, kept to give it back once a dialog closes: the drawn control that holds it, or the
	// frame that does when no control does - each by id, so one that has gone since is passed over.
	struct focus_snapshot
	{
		element_id focused = 0;
		frame_id window = 0;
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
	bool send_pointer(frame& frame, platform::pointer_action action, platform::pointer_button button, core::pointi loc,
	                  platform::key_state keys = {});
	// delta is in the platform's wheel units, 120 to a detent; a positive one turns the wheel away from the user.
	bool send_wheel(frame& frame, core::pointi loc, int delta, platform::key_state keys = {});
	// The context menu the platform raises at loc once the right button is let go there.
	bool send_context_menu(frame& frame, core::pointi loc);
	// A key pressed and let go, and typed text, given to whichever of the application's frames holds the keyboard -
	// or, where none does, to frame. send_text answers false while a menu is open.
	bool send_key(frame& frame, platform::key key, platform::key_state keys = {});
	bool send_text(frame& frame, std::string_view utf8);
	// Uncommitted IME or dead-key composition text sent to the focused typing control; empty text clears preedit.
	bool send_text_editing(frame& frame, std::string_view utf8, int start = 0, int length = 0);
	// A key pressed and held until send_key_up lets it go - a game's held key - without repeating. The press takes
	// send_key's path; the release reaches the window holding the keyboard, or an open menu's loop, which passes it on,
	// even while a dialog holds the window, so no key is left held.
	bool send_key_down(frame& frame, platform::key key, platform::key_state keys = {});
	bool send_key_up(frame& frame, platform::key key, platform::key_state keys = {});

	// Input queued on the frame's window as the system queues a person's (platform::window::post_key), for a test or
	// a capture that must take the native path: it arrives through the event loop, between steps, as real input does.
	// loc is in the frame's own client pixels. Each answers false where the frame has no window to queue it on.
	bool post_key(frame& frame, platform::key key, bool down, bool repeat = false);
	bool post_pointer(frame& frame, platform::pointer_action action, platform::pointer_button button, core::pointi loc);
	bool post_focus(frame& frame, bool focused);
	// Whether the system keeps the frame's window from the desktop while it paints, as an offscreen window asks.
	bool is_hidden_from_desktop(frame& frame);
	// The platform window the frame draws in - its own, or a pane's parent's - for what a platform call shows over it:
	// platform::show_choice's owner, say, which it is modal to and placed over. Null where the frame has none.
	platform::window* native_window(frame& frame);
}

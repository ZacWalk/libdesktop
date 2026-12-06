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
#include "libdesktop/platform/accessibility.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/platform/settings.h"
#include "libdesktop/platform/threads.h"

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

	// Insets reserved for OS-drawn native caption controls inside a window with drawn_caption enabled (e.g., macOS
	// full-size content view traffic lights). When native_buttons is true, custom title bars reserve these insets
	// instead of drawing duplicate caption buttons.
	struct titlebar_insets
	{
		int left = 0;
		int right = 0;
		int height = 0;
		bool native_buttons = false;
	};

	struct window_placement
	{
		core::recti bounds;
		bool maximized = false;
	};

	// The native placement setting name is platform-specific while the UI remains portable.
	std::string_view placement_setting_name();
	std::optional<window_placement> read_placement(const setting_file_ptr& store, std::string_view name);

	struct app_window_spec
	{
		bool maximized = false;
		// The application's window draws its own caption; hit_test says where it is.
		bool drawn_caption = false;
		bool resizable = true;
		bool can_focus = true;
		bool accepts_drops = false;
		// Additional UI scale (for example the large-text preference) used by the resize grab band.
		double resize_scale = 1.0;
		// Minimum client size in physical client pixels, matching client_extent().
		core::sizei minimum_client{};
	};

	struct dialog_window_spec
	{
		bool resizable = false;
		bool can_focus = true;
		bool layered = false;
		bool drawn_caption = false;
		double resize_scale = 1.0;
		core::sizei minimum_client{};
	};

	struct popup_window_spec
	{
		// An owned popup menu; each platform preserves its native menu focus behaviour.
		bool menu = false;
		// Whether an ordinary popup may activate and take the keyboard; menu popups use native menu behaviour.
		bool can_focus = true;
		// A popup drawn with per-pixel alpha that the pointer passes through: a bubble.
		bool layered = false;
		bool accepts_drops = false;
	};

	struct child_window_spec
	{
		bool can_focus = true;
		bool layered = false;
		// Draws nothing itself: the platform fills it with background where its children leave it
		// uncovered, and it is never sent paint.
		bool container = false;
		bool accepts_drops = false;
	};

	struct presentation_window_spec
	{
		bool accepts_drops = false;
	};

	using window_spec = std::variant<app_window_spec, dialog_window_spec, popup_window_spec, child_window_spec,
	                                 presentation_window_spec>;

	struct window_options
	{
		window_spec spec{popup_window_spec{}};
		// The owner of a dialog or popup, or the parent of a child; null for the application's window.
		class window* parent = nullptr;
		// Screen coordinates, or the parent's client coordinates for a child.
		core::recti bounds{};
		// Initial client size in physical client pixels when bounds is empty.
		core::sizei client_size{};
		bool visible = false;
		// A real window that paints without appearing or taking focus.
		bool offscreen = false;
		core::color32 background = 0;
		std::string title{};

		[[nodiscard]] constexpr window_kind kind() const noexcept
		{
			return std::visit(core::overloaded{
								  [](const app_window_spec&) { return window_kind::app; },
								  [](const dialog_window_spec&) { return window_kind::dialog; },
								  [](const popup_window_spec&) { return window_kind::popup; },
								  [](const child_window_spec&) { return window_kind::child; },
								  [](const presentation_window_spec&) { return window_kind::presentation; },
							  },
			                  spec);
		}
		[[nodiscard]] constexpr bool drawn_caption() const noexcept
		{
			return std::visit(core::overloaded{
								  [](const app_window_spec& s) { return s.drawn_caption; },
								  [](const dialog_window_spec& s) { return s.drawn_caption; },
								  [](const auto&) { return false; },
							  },
			                  spec);
		}
		[[nodiscard]] constexpr bool resizable() const noexcept
		{
			return std::visit(core::overloaded{
								  [](const app_window_spec& s) { return s.resizable; },
								  [](const dialog_window_spec& s) { return s.resizable; },
								  [](const auto&) { return false; },
							  },
			                  spec);
		}
		[[nodiscard]] constexpr bool maximized() const noexcept
		{
			const auto* s = std::get_if<app_window_spec>(&spec);
			return s && s->maximized;
		}
		[[nodiscard]] constexpr bool menu() const noexcept
		{
			const auto* s = std::get_if<popup_window_spec>(&spec);
			return s && s->menu;
		}
		[[nodiscard]] constexpr bool can_focus() const noexcept
		{
			return std::visit(core::overloaded{
								  [](const presentation_window_spec&) { return false; },
								  [](const auto& s) { return s.can_focus; },
							  },
			                  spec);
		}
		[[nodiscard]] constexpr bool layered() const noexcept
		{
			return std::visit(core::overloaded{
								  [](const dialog_window_spec& s) { return s.layered; },
								  [](const popup_window_spec& s) { return s.layered; },
								  [](const child_window_spec& s) { return s.layered; },
								  [](const auto&) { return false; },
							  },
			                  spec);
		}
		[[nodiscard]] constexpr bool accepts_drops() const noexcept
		{
			return std::visit(core::overloaded{
								  [](const dialog_window_spec&) { return false; },
								  [](const auto& s) { return s.accepts_drops; },
							  },
			                  spec);
		}
		[[nodiscard]] constexpr bool container() const noexcept
		{
			const auto* s = std::get_if<child_window_spec>(&spec);
			return s && s->container;
		}
		[[nodiscard]] constexpr double resize_scale() const noexcept
		{
			return std::visit(core::overloaded{
								  [](const app_window_spec& s) { return s.resize_scale; },
								  [](const dialog_window_spec& s) { return s.resize_scale; },
								  [](const auto&) { return 1.0; },
							  },
			                  spec);
		}
		[[nodiscard]] constexpr core::sizei minimum_client() const noexcept
		{
			return std::visit(core::overloaded{
								  [](const app_window_spec& s) { return s.minimum_client; },
								  [](const dialog_window_spec& s) { return s.minimum_client; },
								  [](const auto&) { return core::sizei{}; },
							  },
			                  spec);
		}
	};

	class window;

	// Typed window events delivered on the UI thread, in client pixels unless named otherwise.
	struct window_created_event
	{
		window* target = nullptr;
		window& win() const noexcept { return *target; }
	};
	struct window_destroyed_event
	{
	};
	struct window_size_event
	{
		core::sizei client{};
		bool minimized = false;
	};
	struct window_paint_event
	{
		// Empty damage is the whole client area.
		core::recti damage{};
	};
	struct window_scale_event
	{
		double scale = 1.0;
	};
	struct window_pointer_event
	{
		pointer_action action = pointer_action::move;
		pointer_button button = pointer_button::left;
		core::pointi loc{};
		key_state keys{};
	};
	struct window_wheel_event
	{
		core::pointi loc{};
		int delta = 0;
		wheel_axis axis = wheel_axis::vertical;
		key_state keys{};
	};
	enum class gesture_phase : uint8_t
	{
		begin,
		update,
		end,
	};
	struct pinch_gesture
	{
		core::pointi loc{};
		int delta = 0;
		bool begins = false;
	};
	struct pan_gesture
	{
		gesture_phase phase = gesture_phase::update;
		core::pointi start{};
		core::pointi current{};
	};
	struct double_tap_gesture
	{
		core::pointi loc{};
	};
	struct gesture_event
	{
		std::variant<pinch_gesture, pan_gesture, double_tap_gesture> detail{};
	};
	struct window_key_down_event
	{
		platform::key key = platform::key::none;
		key_state keys{};
		bool system = false;
	};
	struct window_key_up_event
	{
		platform::key key = platform::key::none;
		key_state keys{};
		bool system = false;
	};
	struct window_text_event
	{
		std::string_view utf8{};
	};
	struct window_text_editing_event
	{
		std::string_view utf8{};
		int start = 0;
		int length = 0;
	};
	struct window_focus_event
	{
		bool has_focus = false;
	};
	struct window_activated_event
	{
		bool active = false;
	};
	struct window_close_event
	{
	};
	struct window_context_menu_event
	{
		core::pointi screen{};
		bool from_keyboard = false;
	};
	struct window_cancel_mode_event
	{
	};
	struct window_timer_event
	{
		uint32_t id = 0;
	};
	struct window_caption_button_event
	{
		caption_button_action action = caption_button_action::leave;
		core::pointi loc{};
	};
	struct window_drag_leave_event
	{
	};
	struct window_system_event
	{
		os_event_type event = os_event_type::options_changed;
	};

	using window_event = std::variant<
		window_created_event, window_destroyed_event, window_size_event, window_paint_event, window_scale_event,
		window_pointer_event, window_wheel_event, gesture_event, window_key_down_event, window_key_up_event,
		window_text_event, window_text_editing_event, window_focus_event, window_activated_event, window_close_event,
		window_context_menu_event, window_cancel_mode_event, window_timer_event, window_caption_button_event,
		window_drag_leave_event, window_system_event>;

	static_assert(std::is_nothrow_move_constructible_v<window_event>);

	namespace detail
	{
		template <class Handler, class Variant> struct window_handler_matches : std::false_type
		{
		};
		template <class Handler, class... Events>
		struct window_handler_matches<Handler, std::variant<Events...>> :
			std::bool_constant<(std::invocable<Handler&, const Events&> || ...)>
		{
		};
	}

	// Dispatches a window_event to typed handlers. Void handlers count as handled; unmatched alternatives return false.
	template <class... Handlers> bool dispatch_window_event(const window_event& event, Handlers&&... handlers)
	{
		static_assert((detail::window_handler_matches<std::decay_t<Handlers>, window_event>::value && ...),
		              "Every handler in platform::dispatch_window_event must match a window_event alternative");

		auto visitor = core::overloaded{std::forward<Handlers>(handlers)...,
		                                [](const auto&) noexcept -> bool { return false; }};
		return std::visit([&visitor](const auto& ev) -> bool
		{
			if constexpr (std::is_void_v<decltype(visitor(ev))>)
			{
				visitor(ev);
				return true;
			}
			else
			{
				return visitor(ev);
			}
		}, event);
	}

	// What a native window reports, on the UI thread, in client pixels unless named otherwise.
	class window_events
	{
	public:
		virtual ~window_events() = default;

		// All window notifications arrive through one typed variant event. Returns true when handled (meaningful for
		// wheel, pinch, touch_double_tap, key_down and key_up).
		virtual bool on_event(const window_event& /*e*/) { return false; }

		virtual hit_region hit_test(core::pointi /*loc*/) { return hit_region::client; }

		// A drag over the window, as many times as it moves, and the drop of it; only a window made with accepts_drops
		// hears either.
		virtual drop_effect drag_over(const clipboard_data& /*data*/, key_state /*keys*/, core::pointi /*loc*/)
		{
			return drop_effect::none;
		}

		virtual drop_effect drag_drop(clipboard_data& /*data*/, key_state /*keys*/, core::pointi /*loc*/)
		{
			return drop_effect::none;
		}
	};

	// Identifies the concrete window backend so backend helpers downcast via a 1-byte tag instead of RTTI.
	enum class window_backend : uint8_t
	{
		custom,
		win32,
		sdl,
		headless,
	};

	// A native window, belonging to what reports its events, which outlives it. Destroyed in the middle of one of its
	// own events, it stays until the event has returned (deferred_deletion).
	class window : public deferred_deletion<window>
	{
	protected:
		window_backend _backend = window_backend::custom;

		explicit window(const window_backend backend = window_backend::custom) noexcept : _backend(backend) {}

	public:
		~window() override = default;

		[[nodiscard]] window_backend backend() const noexcept { return _backend; }

		// The native window - an HWND, an SDL_Window*, or an NSWindow* - carried without std::any or RTTI.
		virtual native_window_handle native_handle() const = 0;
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
		// Safe area insets occupied by native OS window caption buttons inside a drawn_caption window (macOS traffic
		// lights when using full-size content view).
		virtual titlebar_insets native_titlebar_insets() const { return {}; }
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
		virtual bool post_key(key k, bool down, bool repeat) = 0;
		virtual bool post_pointer(pointer_action action, pointer_button button, core::pointi loc) = 0;
		virtual bool post_focus(bool focused) = 0;

		// Attaches or detaches the semantic accessibility provider that native assistive technologies query.
		virtual void set_accessibility_provider(accessibility_provider* /*provider*/) {}
		// The application's window and dialogs remember where they were: read_placement gives the saved
		// placement back for the bounds a window is made at.
		virtual void save_placement(const setting_file_ptr& store, std::string_view name) = 0;
	};

	using window_ptr = std::unique_ptr<window>;

	struct window_move
	{
		window* target = nullptr;
		core::recti bounds;
		bool visible = false;
	};

	// Places a host's native children as one operation, deferring redraw until the batch is complete.
	void defer_window_moves(std::span<const window_move> moves);

	// Null when the system refuses one - desktop heap exhaustion, or a session that is ending.
	// events hears the window's events and outlives it: the window is its to keep.
	window_ptr create_window(const window_options& options, window_events& events);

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

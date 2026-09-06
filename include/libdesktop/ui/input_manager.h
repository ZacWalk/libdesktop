// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Per-frame control input and focus management: control_host, caption_button_tracker,
// Tab-stop filtering, and input_manager.

#pragma once

#include "libdesktop/ui/controls.h"

#include <chrono>
#include <optional>
#include <span>
#include <vector>

namespace ui
{
	// The hover and press of the toolbar button a frame reports as its maximize caption button.
	// Windows sends that button non-client mouse messages, so it is tracked apart from the pointer.
	// Ids are the toolbar's; zero is none.
	struct caption_button_tracker
	{
		int hover_id = 0;
		int pressed_id = 0;

		// Each answers whether what the toolbar draws changed.
		bool hover(int id);
		bool press(int id);
		bool leave();

		// The id to invoke: a release over the button its press began on, otherwise zero.
		int release(int id);
	};

	namespace detail
	{
		struct control_host_ops
		{
			render::measure_context* (*measure)(void*) = nullptr;
			void (*invalidate)(void*, core::recti) = nullptr;
			bool (*has_keyboard_focus)(const void*) = nullptr;
			void (*take_keyboard_focus)(void*) = nullptr;
			void (*capture_pointer)(void*, bool) = nullptr;
			void (*set_cursor)(void*, platform::cursor) = nullptr;
			core::pointi (*client_to_screen)(const void*, core::pointi) = nullptr;
			void (*track_menu)(void*, core::recti, const std::vector<command_ptr>&) = nullptr;
			void (*menu_title_hovered)(void*) = nullptr;
			frame_ptr (*create_popup)(void*, frame_host&, const render::color_style&) = nullptr;
			frame_host* (*listener)(const void*) = nullptr;
			void (*keyboard_to_frame)(void*) = nullptr;
			void (*text_input)(void*, bool, core::recti) = nullptr;
			void (*caret_timer)(void*, bool, std::chrono::milliseconds) = nullptr;
			bool (*is_dialog)(const void*) = nullptr;
			void (*close)(void*, bool) = nullptr;
			bool (*presents_caption_button)(const void*) = nullptr;
			void (*invalidate_layout)(void*) = nullptr;
		};

		template <class Host> consteval control_host_ops make_control_host_ops()
		{
			control_host_ops ops{};
			ops.measure = [](void* p)
			{
				return static_cast<Host*>(p)->measure();
			};
			ops.invalidate = [](void* p, const core::recti bounds)
			{
				static_cast<Host*>(p)->invalidate(bounds);
			};
			ops.has_keyboard_focus = [](const void* p)
			{
				return static_cast<const Host*>(p)->has_keyboard_focus();
			};
			ops.take_keyboard_focus = [](void* p)
			{
				static_cast<Host*>(p)->take_keyboard_focus();
			};
			ops.capture_pointer = [](void* p, const bool capture)
			{
				static_cast<Host*>(p)->capture_pointer(capture);
			};
			ops.set_cursor = [](void* p, const platform::cursor cursor)
			{
				static_cast<Host*>(p)->set_cursor(cursor);
			};
			ops.client_to_screen = [](const void* p, const core::pointi loc)
			{
				return static_cast<const Host*>(p)->client_to_screen(loc);
			};
			ops.track_menu = [](void* p, const core::recti screen_bounds, const std::vector<command_ptr>& commands)
			{
				static_cast<Host*>(p)->track_menu(screen_bounds, commands);
			};
			if constexpr (requires(Host& h) { h.menu_title_hovered(); })
			{
				ops.menu_title_hovered = [](void* p)
				{
					static_cast<Host*>(p)->menu_title_hovered();
				};
			}
			ops.create_popup = [](void* p, frame_host& content, const render::color_style& colors)
			{
				return static_cast<Host*>(p)->create_popup(content, colors);
			};
			ops.listener = [](const void* p)
			{
				return static_cast<const Host*>(p)->listener();
			};
			if constexpr (requires(Host& h) { h.keyboard_to_frame(); })
			{
				ops.keyboard_to_frame = [](void* p)
				{
					static_cast<Host*>(p)->keyboard_to_frame();
				};
			}
			ops.text_input = [](void* p, const bool active, const core::recti caret)
			{
				static_cast<Host*>(p)->text_input(active, caret);
			};
			ops.caret_timer = [](void* p, const bool on, const std::chrono::milliseconds interval)
			{
				static_cast<Host*>(p)->caret_timer(on, interval);
			};
			ops.is_dialog = [](const void* p)
			{
				return static_cast<const Host*>(p)->is_dialog();
			};
			ops.close = [](void* p, const bool cancel)
			{
				static_cast<Host*>(p)->close(cancel);
			};
			if constexpr (requires(const Host& h) { h.presents_caption_button(); })
			{
				ops.presents_caption_button = [](const void* p)
				{
					return static_cast<const Host*>(p)->presents_caption_button();
				};
			}
			if constexpr (requires(Host& h) { h.invalidate_layout(); })
			{
				ops.invalidate_layout = [](void* p)
				{
					static_cast<Host*>(p)->invalidate_layout();
				};
			}
			return ops;
		}
	}

	// Non-virtual handle to what a window gives the drawn controls drawn in it, bound at compile time via
	// control_host::bind(host). Coordinates are the window's client pixels.
	class control_host final
	{
	public:
		constexpr control_host() noexcept = default;
		constexpr control_host(void* const state, const detail::control_host_ops* const ops) noexcept :
			_state(state), _ops(ops)
		{
		}

		template <class Host>
			requires(!std::same_as<std::remove_cvref_t<Host>, control_host>)
		static control_host bind(Host& host) noexcept
		{
			static constexpr auto ops = detail::make_control_host_ops<Host>();
			return {&host, &ops};
		}

		// Fonts and metrics at the window's scale; null before the window can draw.
		render::measure_context* measure() { return _ops ? _ops->measure(_state) : nullptr; }
		void invalidate(const core::recti bounds)
		{
			if (_ops) _ops->invalidate(_state, bounds);
		}
		bool has_keyboard_focus() const { return _ops && _ops->has_keyboard_focus(_state); }
		void take_keyboard_focus()
		{
			if (_ops) _ops->take_keyboard_focus(_state);
		}
		void capture_pointer(const bool capture)
		{
			if (_ops) _ops->capture_pointer(_state, capture);
		}
		void set_cursor(const platform::cursor cursor)
		{
			if (_ops) _ops->set_cursor(_state, cursor);
		}
		core::pointi client_to_screen(const core::pointi loc) const
		{
			return _ops ? _ops->client_to_screen(_state, loc) : loc;
		}
		// Shows commands as a menu beside bounds, in screen pixels; returns once it has closed.
		void track_menu(const core::recti screen_bounds, const std::vector<command_ptr>& commands)
		{
			if (_ops) _ops->track_menu(_state, screen_bounds, commands);
		}
		// Cancels the active drawn menu so a menu-bar title hovered during its modal loop can replace it.
		void menu_title_hovered()
		{
			if (_ops && _ops->menu_title_hovered) _ops->menu_title_hovered(_state);
		}
		// A popup that takes no focus, drawn by content: the suggestions an edit drops down.
		frame_ptr create_popup(frame_host& content, const render::color_style& colors)
		{
			return _ops ? _ops->create_popup(_state, content, colors) : nullptr;
		}
		// The window's host: the tree its controls are found in, told of focus moving between them and of
		// the command under the pointer.
		ui::frame_host* listener() const { return _ops ? _ops->listener(_state) : nullptr; }
		// The keyboard came back to the window itself from the control that held it - put down, disabled or
		// gone - while the window kept it. The window tells its frame host as it does when it gains the
		// keyboard with no control holding it.
		void keyboard_to_frame()
		{
			if (_ops && _ops->keyboard_to_frame) _ops->keyboard_to_frame(_state);
		}
		// Whether typing is expected, and where the caret is for an input method's candidates.
		void text_input(const bool active, const core::recti caret)
		{
			if (_ops) _ops->text_input(_state, active, caret);
		}
		// Starts or stops the timer that calls input_manager::blink every interval.
		void caret_timer(const bool on, const std::chrono::milliseconds interval)
		{
			if (_ops) _ops->caret_timer(_state, on, interval);
		}
		// Only a dialog closes on Escape and presses its default button on Return.
		bool is_dialog() const { return _ops && _ops->is_dialog(_state); }
		void close(const bool cancel)
		{
			if (_ops) _ops->close(_state, cancel);
		}
		// Whether the toolbar button for a maximize command may answer as the window's caption button.
		bool presents_caption_button() const
		{
			return _ops && _ops->presents_caption_button && _ops->presents_caption_button(_state);
		}
		// What the tree shows changed - a tab view showed another page - so the window lays it out again.
		void invalidate_layout()
		{
			if (_ops && _ops->invalidate_layout) _ops->invalidate_layout(_state);
		}

	private:
		void* _state = nullptr;
		const detail::control_host_ops* _ops = nullptr;
	};

	// A radio group is one Tab stop, entered at its checked button.
	bool is_tab_stop(const control& c, std::span<control* const> controls);

	// One frame's keyboard and pointer, for the drawn controls in its host's tree: which has the focus,
	// which the pointer is over and which holds it, each kept as the control's id. It owns no controls and keeps no
	// pointer to one. It finds them by walking the elements the host offers (frame_host::visit_elements) as it needs
	// them, so Tab follows the tree, a control under a hidden element is passed over and one taken out of the tree -
	// or destroyed - is no longer reached. The window forwards its input here before its frame host sees it.
	class input_manager final
	{
	public:
		explicit input_manager(control_host host);
		template <class Host>
			requires(!std::same_as<std::remove_cvref_t<Host>, control_host>)
		explicit input_manager(Host& host) : input_manager(control_host::bind(host))
		{
		}
		~input_manager();
		input_manager(const input_manager&) = delete;
		input_manager& operator=(const input_manager&) = delete;

		// The input manager with this id, while it lives; null once it has gone.
		[[nodiscard]] static input_manager* find(uint32_t id) noexcept;
		[[nodiscard]] uint32_t id() const noexcept { return _id; }

		// The window is going; its controls are inert from here, though their owners may still hold them.
		void detach();
		control_host* host() const { return _detached ? nullptr : &_host; }

		// Where a pane's frame goes, in the client pixels of the frame that found it, and whether its element and what
		// holds it are shown and enabled.
		struct frame_placement
		{
			std::reference_wrapper<ui::frame> frame;
			core::recti bounds;
			bool visible = false;
			bool enabled = true;
		};

		// After the host's layout: finds the controls and panes in the tree, tells each control
		// where it is and whether what is above it is enabled, lets go of a focus, hover or capture whose
		// control is no longer shown or has gone, and answers where each pane's frame goes, for the
		// window to place them together.
		std::vector<frame_placement> layout();
		// Before each paint: finds the controls again, as layout does, so each is drawn as enabled as
		// what is above it in the tree is now, and lets go of a focused control that has gone.
		void refresh();

		// Whether a shown control is at loc.
		bool hit(core::pointi loc) const;
		// The pointer, in the frame's client pixels; each answers whether a control took it, which its frame's host
		// then never hears. Each event below is one of its own where nothing opened one - a test driving the controls -
		// so what a control deletes, itself included, goes once it has returned (platform::dispatch_scope).
		bool pointer_move(const platform::pointer_event& e);
		bool pointer_down(const platform::pointer_event& e);
		bool pointer_up(const platform::pointer_event& e);
		bool double_click(const platform::pointer_event& e);
		void pointer_leave();
		// The window lost the pointer while a control held it since a press: the control lets go of it, and of
		// whatever the press began, without a release.
		void cancel_capture();
		// The vertical wheel, to the control under the pointer.
		bool wheel(const platform::wheel_event& e);
		bool context_menu(core::pointi loc);
		bool key_down(platform::key key, platform::key_state keys);
		// Whether the focused control takes key before the window offers it to its application.
		bool claims_key(platform::key key, platform::key_state keys) const;
		bool system_key(platform::key key, platform::key_state keys, bool down);
		bool in_system_mode() const;
		void cancel_system_mode();
		bool text_input(std::string_view text);
		bool text_editing(std::string_view text, int start = 0, int length = 0);
		std::optional<platform::cursor> cursor(core::pointi loc) const;

		// The window gained or lost the keyboard. True when a control holds the focus and has told the
		// window's frame host so, which then needs no word of its own. A window that loses the keyboard
		// keeps its control, which has it back when the window does, as a dialog box's does.
		bool keyboard_focus(bool has_focus);
		// No control holds the focus. For a window whose keyboard went to another of the application's
		// windows: the control lost it then, as a native control did, and is not given it back. A window that
		// keeps the keyboard has it itself.
		void clear_focus();
		void blink();
		void tick();
		void scale_changed();

		bool focus_first();
		bool focus(control* c);
		// The control with the focus, found in the tree by its id; null where none has it or it has gone.
		control* focused() const;
		// The control with this id among those in the tree, shown or hidden; null where none is.
		control* find_control(element_id id) const;
		// A control that takes typing has the focus, so the keys it edits with are its own.
		bool is_typing() const;
		bool wants_return() const;
		bool is_tracking() const;
		bool has_keyboard_focus() const { return _keyboard_focus; }

		// The toolbar button a frame reports as its maximize caption button, by id, or zero.
		int caption_button_at(core::pointi loc) const;
		void caption_hover(int id);
		void caption_press(int id);
		void caption_release(int id);
		void caption_leave();
		const caption_button_tracker& caption() const { return _caption; }

		// The controls' plumbing; not for an application.
		void invalidate(core::recti bounds) const;
		void focus(control* c, bool select_all);
		bool has_focus(const control& c) const;
		void pressed_radio(const button& pressed);
		void track_menu(core::recti screen_bounds, const std::vector<command_ptr>& commands);
		void caret_moved(const control& c);
		// A control this manager found is being destroyed, or has moved to another frame's tree: the focus, the pointer
		// and the press it held go with it at once, and the frame hears it has the keyboard back once the event loop
		// next runs.
		void control_gone(element_id control);

	private:
		mutable control_host _host;
		const uint32_t _id;
		bool _detached = false;
		element_id _focused = 0;
		element_id _hover = 0;
		element_id _captured = 0;
		// The window's pointer is held for a press on a control - one its owner may have let go of since.
		bool _capturing = false;
		// A control that entered a system-key mode keeps first refusal of its navigation keys.
		element_id _system_control = 0;
		bool _keyboard_focus = false;
		bool _caret_timer = false;
		caption_button_tracker _caption;

		// The controls in the tree, in its order, each found and told where it is: those shown, or every one.
		std::vector<control*> find_controls(bool with_hidden) const;
		control* control_at(core::pointi loc) const;
		void set_hover(control* c);
		void release_capture();
		bool move_focus(bool forward);
		// A key the focused control did not take, offered to the elements holding it, innermost first.
		bool offer_to_holders(const control& focused, platform::key key, platform::key_state keys) const;
		// Scrolls any enclosing scroll container so the focused control is visible.
		void reveal_control(const control& target);
		void update_text_input();
	};

	using input_manager_ptr = std::unique_ptr<input_manager>;
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Frame popups, drawn menus and modal menu loops, hover bubbles, presentation/shown-window discovery,
// offscreen capture, and synthetic input delivery.

#include "frame_internal.h"

namespace ui::frame_detail
{
	ui::frame_ptr frame_impl::create_popup(ui::frame_host& content, const render::color_style& colors)
	{
		ui::frame_style style;
		style.no_focus = true;
		style.colors = colors;
		return create_frame(content, style);
	}

	ui::frame_host* frame_impl::listener() const
	{
		return live_host();
	}

	void frame_impl::keyboard_to_frame()
	{
		if (owns_focus()) report_focus(true);
		update_text_input();
	}

	void frame_impl::text_input(const bool active, const core::recti caret)
	{
		_control_text_input = active;
		_control_caret = caret;
		update_text_input();
	}

	void frame_impl::caret_timer(const bool on, const std::chrono::milliseconds interval)
	{
		auto* const owner = native_owner();
		if (!owner || !owner->_window) return;
		if (owner->_caret_owner == id())
		{
			owner->_window->stop_timer(caret_timer_id);
			owner->_timers.erase(caret_timer_id);
		}
		owner->_caret_owner = 0;
		if (!on) return;
		owner->_caret_owner = id();
		owner->_timers[caret_timer_id] = id();
		owner->_window->start_timer(caret_timer_id, std::max(interval, std::chrono::milliseconds{1}));
	}

	bool frame_impl::is_dialog() const
	{
		return _kind == kind::dialog;
	}

	bool frame_impl::presents_caption_button() const
	{
		// A pane's toolbar belongs to the application's top-level caption: walk out of the panes before asking the
		// platform.
		const frame_impl* owner = this;
		while (owner && owner->is_pane_kind())
		{
			const auto* const holder = owner->parent();
			if (!holder) break;
			owner = holder;
		}
		return owner && owner->_kind == kind::app && owner->_style.drawn_caption && owner->_window &&
		       owner->_window->presents_caption_button();
	}

	void frame_impl::invalidate_layout()
	{
		layout();
		invalidate();
	}

	render::measure_context* frame_impl::menu_measure()
	{
		return measure_context();
	}

	core::recti frame_impl::menu_work_area(const core::recti bounds)
	{
		return platform::monitor_work_area(bounds);
	}

	core::recti frame_impl::bubble_work_area(const core::recti anchor)
	{
		return platform::monitor_work_area(anchor);
	}

	namespace
	{
		bool is_menu_popup(ui::menu_session& session, const platform::window& target)
		{
			for (const auto popup : session.popups())
			{
				if (const auto* const frame = find(popup); frame && frame->native_window() == &target) return true;
			}
			return false;
		}
	}

	void frame_impl::run_menu_loop(ui::menu_session& session)
	{
		const auto previous = open_menu;
		const auto previous_filter = open_menu_filter;
		open_menu = &session;
		auto on_key_down = [this, &session](const platform::key key, const platform::key_state keys)
		{
			const auto horizontal = key == platform::key::left || key == platform::key::right;
			if (horizontal)
			{
				if (session.takes_horizontal_key(key)) return session.key_down(key, keys);
				if (auto* const controls = keyboard_controls(); controls && controls->system_key(key, keys, true))
				{
					session.cancel();
					return true;
				}
			}
			return session.key_down(key, keys);
		};
		auto on_key_up = [this](const platform::key key, const platform::key_state keys)
		{
			offer_key_up(key, keys);
		};
		auto on_pointer_down = [&session](platform::window& target, core::pointi)
		{
			if (is_menu_popup(session, target)) return false;
			session.cancel();
			return true;
		};
		auto on_activation_lost = [&session]
		{
			session.cancel();
		};
		platform::modal_filter filter{
			.key_down = on_key_down,
			.key_up = on_key_up,
			.pointer_down = on_pointer_down,
			.activation_lost = on_activation_lost,
		};
		open_menu_filter = &filter;
		platform::run_modal_loop([&session] { return session.done(); }, &filter);
		open_menu = previous;
		open_menu_filter = previous_filter;
	}

	// The filter of a menu whose loop is still taking input: once the menu is done, input goes where it would without
	// it, though its loop has yet to return.
	platform::modal_filter* live_menu_filter()
	{
		return open_menu && !open_menu->done() ? open_menu_filter : nullptr;
	}

	void count_user_action(const platform::key /*key*/ = platform::key::none)
	{
		platform::note_user_action();
	}

	bool frame_impl::takes_input() const
	{
		for (auto* current = this; current; current = current->parent())
		{
			if (current->_destroyed) return false;
			if (current->_window) return current->_window->is_enabled();
		}

		return false;
	}

	bool frame_impl::deliver_pointer(const platform::pointer_action action, const platform::pointer_button button,
	                                 const core::pointi loc, const platform::key_state keys)
	{
		if (!takes_input()) return false;
		auto [window, native] = native_window_at(loc);
		if (!window) return false;
		if (action != platform::pointer_action::leave) count_user_action();

		if (action == platform::pointer_action::move || action == platform::pointer_action::up)
		{
			// The window a press went to has the moves and the release after it, wherever they are.
			if (auto* const pressed = find(sent_press_window);
			    pressed && pressed != window && pressed->_window && !pressed->_destroyed)
			{
				native = pressed->_window->screen_to_client(window->_window->client_to_screen(native));
				window = pressed;
			}
		}

		if (action == platform::pointer_action::down || action == platform::pointer_action::double_click)
		{
			// An open menu's loop has each press first, and takes one outside the menu to close it.
			if (auto* const filter = live_menu_filter();
			    filter && filter->pointer_down(*window->_window, window->_window->client_to_screen(native)))
				return true;
			window->activate_as_if_pressed();
			sent_press_window = window->id();
		}

		if (action == platform::pointer_action::move)
		{
			if (auto* const previous = find(sent_hover_window);
			    previous && previous != window && previous->_window && !previous->_destroyed)
				previous->pointer_leave();
			sent_hover_window = window->id();
		}
		else if (action == platform::pointer_action::leave)
		{
			sent_hover_window = 0;
		}

		switch (action)
		{
		case platform::pointer_action::move: window->pointer_move(native, keys); break;
		case platform::pointer_action::down: window->pointer_down(button, native, keys); break;
		case platform::pointer_action::up: window->pointer_up(button, native, keys); break;
		case platform::pointer_action::double_click: window->double_click(button, native, keys); break;
		case platform::pointer_action::leave: window->pointer_leave(); break;
		}

		if (action == platform::pointer_action::up) sent_press_window = 0;
		return true;
	}

	bool frame_impl::deliver_wheel(const core::pointi loc, const int delta, const platform::key_state keys)
	{
		if (!takes_input()) return false;
		const auto [window, native] = native_window_at(loc);
		if (!window) return false;
		count_user_action();
		window->wheel(native, delta, platform::wheel_axis::vertical, keys);
		return true;
	}

	bool frame_impl::deliver_context_menu(const core::pointi loc)
	{
		if (!takes_input()) return false;
		const auto [window, native] = native_window_at(loc);
		if (!window) return false;
		count_user_action();
		const auto screen = window->_window->client_to_screen(native);
		if (auto* const filter = live_menu_filter(); filter && filter->pointer_down(*window->_window, screen))
			return true;
		window->activate_as_if_pressed();
		window->context_menu(screen, false);
		return true;
	}

	std::pair<frame_impl*, core::pointi> frame_impl::native_window_at(const core::pointi loc)
	{
		auto* const window = native_owner();
		if (!window || !window->_window) return {};
		return {window, loc + origin_in_native()};
	}

	// The native window that is not a child: the application's, a dialog's or a popup's.
	frame_impl* frame_impl::top_level_window()
	{
		return native_owner();
	}

	// A press activates its top-level window. Where nothing in it holds the keyboard, activating it gives the keyboard
	// to it; within a window that holds the keyboard, it moves only as the press itself moves it, and a popup takes
	// none.
	void frame_impl::activate_as_if_pressed()
	{
		auto* const top = top_level_window();
		if (!top || !top->_window || top->_native_focus || !takes_keyboard(top->_window->kind())) return;

		if (auto* const holder = find(keyboard_frame); holder && !holder->_destroyed)
		{
			auto* const holder_window = holder->native_owner();
			if (holder_window && holder_window->_native_focus && holder->top_level_window() == top) return;
		}

		top->take_keyboard_as_if_pressed();
	}

	// The keyboard's input goes where the platform sends it: to the window holding the keyboard - this one's, given it
	// first as a user's press would where nothing of the application's holds it - or to an open menu's loop, which
	// passes on only the keys it does not take.
	bool frame_impl::deliver_key(const platform::key key, const platform::key_state keys)
	{
		auto* const target = keyboard_target();
		auto* const owner = target->native_owner();
		if (!owner || !owner->_window || !target->takes_input()) return false;
		count_user_action(key);
		const auto system = platform::alt_activates_menu_bar && (keys.alt || key == platform::key::f10);

		if (auto* const filter = live_menu_filter())
		{
			if (!filter->key_down(key, keys)) owner->key_down(key, keys, system);
			filter->key_up(key, keys);
			return true;
		}

		owner->take_keyboard_as_if_pressed();
		owner->key_down(key, keys, system);
		owner->key_up(key, keys, system);
		return true;
	}

	// A key held: deliver_key's press alone.
	bool frame_impl::deliver_key_down(const platform::key key, const platform::key_state keys)
	{
		auto* const target = keyboard_target();
		auto* const owner = target->native_owner();
		if (!owner || !owner->_window || !target->takes_input()) return false;
		count_user_action(key);
		const auto system = platform::alt_activates_menu_bar && (keys.alt || key == platform::key::f10);

		if (auto* const filter = live_menu_filter())
		{
			if (!filter->key_down(key, keys)) owner->key_down(key, keys, system);
			return true;
		}

		owner->take_keyboard_as_if_pressed();
		owner->key_down(key, keys, system);
		return true;
	}

	// A held key let go, which reaches the window holding the keyboard though a dialog holds it now, or an open menu's
	// loop, which offers it to the application: what the press began always ends.
	bool frame_impl::deliver_key_up(const platform::key key, const platform::key_state keys)
	{
		auto* const owner = keyboard_target()->native_owner();
		if (!owner || !owner->_window) return false;

		if (auto* const filter = live_menu_filter()) filter->key_up(key, keys);
		else owner->key_up(key, keys, platform::alt_activates_menu_bar && (keys.alt || key == platform::key::f10));
		return true;
	}

	// An open menu's loop lets no typed text through.
	bool frame_impl::deliver_text(const std::string_view utf8)
	{
		auto* const target = keyboard_target();
		auto* const owner = target->native_owner();
		if (!owner || !owner->_window || !target->takes_input() || live_menu_filter()) return false;
		count_user_action();
		owner->take_keyboard_as_if_pressed();
		owner->text(utf8);
		return true;
	}

	bool frame_impl::deliver_text_editing(const std::string_view utf8, const int start, const int length)
	{
		auto* const target = keyboard_target();
		auto* const owner = target->native_owner();
		if (!owner || !owner->_window || !target->takes_input() || live_menu_filter()) return false;
		owner->take_keyboard_as_if_pressed();
		owner->text_editing(utf8, start, length);
		return true;
	}

	// The frame holding the keyboard, unless a dialog now holds its window: the platform gives an opening dialog the
	// keyboard, though not one nobody sees, so the frame named has it then.
	frame_impl* frame_impl::keyboard_target()
	{
		auto* const holder = find(keyboard_frame);
		return holder && holder->takes_input() ? holder : this;
	}

	// The window takes the keyboard as a press activating it gives it. The platform gives an offscreen window none -
	// nobody sees it, and it must not take the keyboard from the window the user types in - so the frame takes it as
	// its own then. A popup or a presentation never takes the keyboard.
	void frame_impl::take_keyboard_as_if_pressed()
	{
		if (!_window || _native_focus || !takes_keyboard(_window->kind())) return;
		_window->focus();
		if (!_native_focus) focus_changed(true);
	}

	ui::dialog_frame_ptr frame_impl::create_dlg(ui::frame_host& host)
	{
		auto* const owner = native_owner();
		auto* const application = app();
		if (!owner || !owner->_window || !application) return nullptr;
		ui::frame_style style;
		// A dialog of a window nobody sees is drawn where nobody sees it either, rather than on the desktop.
		style.offscreen = owner->_style.offscreen;
		style.colors = {ui::style::colors.dialog_background, ui::style::colors.dialog_text,
		                ui::style::colors.dialog_selected_background};
		auto result = std::make_unique<frame_impl>(host, *application, kind::dialog, style, id());
		platform::window_options options;
		options.spec = platform::dialog_window_spec{.resizable = false, .can_focus = true};
		options.parent = owner->_window.get();
		options.offscreen = style.offscreen;
		options.background = style.colors.background;
		if (!result->initialise_native(options)) return nullptr;
		return result;
	}

	ui::frame_ptr frame_impl::create_frame(ui::frame_host& host, const ui::frame_style& style)
	{
		return create_frame(host, style, false);
	}

	ui::frame_ptr frame_impl::create_frame(ui::frame_host& host, const ui::frame_style& style, const bool menu)
	{
		auto* const owner = native_owner();
		auto* const application = app();
		if (!owner || !owner->_window || !application) return nullptr;

		// A popup - a menu, a bubble - of a window nobody sees is drawn where nobody sees it either, and so is a
		// presentation.
		auto native_style = style;
		native_style.offscreen = style.offscreen || owner->_style.offscreen;

		auto result = std::make_unique<frame_impl>(host, *application, kind::popup, native_style, id());
		platform::window_options options;
		if (style.presentation)
		{
			options.spec = platform::presentation_window_spec{.accepts_drops = style.can_drop};
		}
		else
		{
			options.spec = platform::popup_window_spec{.menu = menu,
			                                           .can_focus = !style.no_focus,
			                                           .layered = style.layered,
			                                           .accepts_drops = style.can_drop};
		}
		options.parent = owner->_window.get();
		options.offscreen = native_style.offscreen;
		options.background = style.colors.background;
		if (!result->initialise_native(options)) return nullptr;
		if (result->_device && result->_window->kind() != platform::window_kind::app &&
		    result->_window->kind() != platform::window_kind::dialog)
			result->_device->scale_changed(result->scale_factor());
		result->sync_popup_scale();
		return result;
	}

	ui::bubble_window_ptr frame_impl::create_bubble()
	{
		return ui::create_drawn_bubble(id());
	}

	ui::frame_ptr frame_impl::create_menu_popup(ui::frame_host& content, ui::frame* parent)
	{
		ui::frame_style style;
		// The platform chooses the native menu focus behaviour; the menu flag is portable.
		style.timer = std::chrono::milliseconds(50);
		style.colors = {ui::style::colors.menu_background, ui::style::colors.menu_text,
		                ui::style::colors.dialog_selected_background};
		if (auto* const popup = parent ? find(parent->id()) : nullptr) return popup->create_frame(content, style, true);
		return create_frame(content, style, true);
	}

	ui::frame_ptr frame_impl::create_bubble_popup(ui::frame_host& content)
	{
		ui::frame_style style;
		style.no_focus = true;
		style.layered = true;
		style.colors = {ui::style::colors.bubble_background, ui::style::colors.view_text,
		                ui::style::colors.view_selected_background};
		return create_frame(content, style);
	}

	render::measure_context* frame_impl::bubble_measure(ui::frame& popup)
	{
		if (auto* const frame = find(popup.id())) return frame->measure_context();
		return nullptr;
	}

	std::vector<ui::shown_window> frame_impl::shown_windows() const
	{
		std::vector<ui::shown_window> result;
		collect_shown_windows(result);
		return result;
	}

	void frame_impl::collect_shown_windows(std::vector<ui::shown_window>& result) const
	{
		for (auto* const child : owned_windows())
		{
			if (child->_destroyed || child->_kind == kind::dialog) continue;

			if (child->_window && child->is_shown())
			{
				const auto type = child->_window->kind() == platform::window_kind::presentation
				                      ? ui::shown_window::kind::presentation
				                  : child->_style.layered ? ui::shown_window::kind::bubble
				                                          : ui::shown_window::kind::popup;
				result.push_back({*child, type});
			}

			child->collect_shown_windows(result);
		}
	}

	core::surface_ptr frame_impl::capture() const
	{
		if (!_window || _destroyed || _extent.cx < 1 || _extent.cy < 1) return {};

		if (_style.layered)
		{
			// The platform's capture makes every pixel opaque, which turns a bubble's shadow and corners into a
			// rectangle, so it is drawn again as the software renderer that presents it draws it, alpha and all.
			auto* const h = live_host();
			if (!h) return {};
			auto surface = std::make_shared<core::surface>();
			const auto context = render::create_surface_context(surface);
			if (!context) return {};
			const auto scale = scale_factor();
			context->begin_draw(_extent, core::round(scale * static_cast<double>(render::base_font_size())), {});
			context->scale_metrics(scale * render::base_font_size() / static_cast<double>(render::default_font_size));
			context->time_now = core::now();
			context->colors = _style.colors;
			context->clear(core::color(0.0f, 0.0f, 0.0f, 0.0f));
			h->on_window_paint(*context);
			if (context->render().failed) return {};
			return surface;
		}

		auto captured = _device ? _device->capture() : platform::capture_window_surface(_window->native_handle());
		if (!captured) return {};

		// Where the platform frames the window, its capture holds the frame as well: the client area is cut from it.
		const auto size = captured->dimensions();
		const auto bounds = window_bounds();
		if (size == _extent || size != bounds.extent()) return captured;
		const auto origin = client_to_screen({});
		const core::recti client(core::pointi{origin.x - bounds.left, origin.y - bounds.top}, _extent);
		if (client.left < 0 || client.top < 0 || client.right > size.cx || client.bottom > size.cy) return captured;
		auto result = std::make_shared<core::surface>();
		result->copy(*captured, client);
		return result;
	}

}

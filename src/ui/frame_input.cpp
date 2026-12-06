// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Frame input routing: pointer, wheel, pinch, pan, drag-and-drop, keyboard routing, focus management,
// pointer capture, caption hit-testing, and window-level posted input.

#include "frame_internal.h"

namespace ui::frame_detail
{
	void frame_impl::pointer_move(const core::pointi loc, const platform::key_state keys)
	{
		auto* const owner = native_owner();
		auto* const target = event_target(loc);
		if (!owner || !target) return;
		if (auto* const previous = find(owner->_hover_frame); previous && previous != target)
			previous->leave_frame(loc);
		owner->_hover_frame = target->id();
		const auto local = target_loc(target, loc);

		// A host drag owns the pointer until release. Native Windows withheld control moves while
		// dragging; doing the same here prevents a control crossed by the drag from taking hover.
		bool over_control = false;
		if (!owner->_tracking)
		{
			target->_updating_control_cursor = true;
			over_control = target->_controls->pointer_move({.loc = local, .keys = keys});
			target->_updating_control_cursor = false;
		}

		if (over_control)
		{
			if (!target->_over_controls)
			{
				target->_over_controls = true;
				if (auto* const h = target->live_host())
					h->send_event(pointer_leave_event{{.loc = local, .keys = keys}});
			}
		}
		else
		{
			if (target->_over_controls)
			{
				target->_over_controls = false;
			}
			target->set_cursor_direct(target->_cursor);
			if (auto* const h = target->live_host())
				h->send_event(pointer_move_event{
					{.loc = local, .keys = keys, .captured = owner->_tracking_frame == target->id()}});
		}
	}

	void frame_impl::pointer_leave()
	{
		auto* const owner = native_owner();
		if (!owner || find(owner->_capture_frame) || find(owner->_tracking_frame)) return;
		if (auto* const target = find(owner->_hover_frame))
			target->leave_frame(target->local_from_native(owner->_window->cursor_location()));
		owner->_hover_frame = 0;
	}

	void frame_impl::pointer_down(const platform::pointer_button button, const core::pointi loc,
	                              const platform::key_state keys)
	{
		auto* const owner = native_owner();
		auto* const target = event_target(loc);
		if (!owner || !target) return;
		const auto local = target_loc(target, loc);
		for (auto* current = target; current; current = current->parent())
			if (current->_controls) current->_controls->cancel_system_mode();
		const platform::pointer_event e{.loc = local, .button = button, .keys = keys};
		if (target->_controls->pointer_down(e)) return;
		auto* const h = target->live_host();
		if (button == platform::pointer_button::left)
		{
			target->_tracking = true;
			owner->_tracking = true;
			owner->_tracking_frame = target->id();
			if (owner->_window) owner->_window->capture(true);
			if (target->is_pane_kind() && target->_style.can_focus && !target->_style.no_focus &&
			    (!h || h->takes_keyboard_at(local)))
				target->focus();
		}
		if (h) h->send_event(pointer_down_event{e});
	}

	void frame_impl::pointer_up(const platform::pointer_button button, const core::pointi loc,
	                            const platform::key_state keys)
	{
		auto* const owner = native_owner();
		auto* const target = event_target(loc);
		if (!owner || !target) return;
		const auto local = target_loc(target, loc);
		const platform::pointer_event e{.loc = local, .button = button, .keys = keys};
		if (button == platform::pointer_button::left)
		{
			if (!owner->_tracking && target->_controls->pointer_up(e)) return;
			if (owner->_tracking)
			{
				owner->_tracking = false;
				owner->_tracking_frame = 0;
				target->_tracking = false;
				if (owner->_window) owner->_window->capture(false);
			}
		}
		else if (target->_controls->pointer_up(e))
		{
			return;
		}
		// A frame receives the release even when no drag was started; this is the release paired with a
		// double-click press on platforms that report it separately.
		if (auto* const h = target->live_host()) h->send_event(pointer_up_event{e});
	}

	void frame_impl::double_click(const platform::pointer_button button, const core::pointi loc,
	                              const platform::key_state keys)
	{
		auto* const target = event_target(loc);
		if (!target) return;
		const platform::pointer_event e{.loc = target_loc(target, loc), .button = button, .keys = keys};
		if (target->_controls->double_click(e)) return;
		if (auto* const h = target->live_host()) h->send_event(double_click_event{e});
	}

	bool frame_impl::wheel(const core::pointi loc, const int delta, const platform::wheel_axis axis,
	                       const platform::key_state keys)
	{
		auto* const target = event_target(loc);
		if (!target) return false;
		if (target->wheel_frame(target_loc(target, loc), delta, axis, keys)) return true;

		// Panes bubble the wheel through those holding them to their native owner.
		for (auto* current = target; current && !current->_window;)
		{
			auto* const holder = current->parent();
			if (!holder) break;
			if (holder->wheel_frame(holder->local_from_native(loc), delta, axis, keys)) return true;
			current = holder;
		}
		return false;
	}

	bool frame_impl::pinch(const core::pointi loc, const int delta, const bool begins)
	{
		auto* const target = event_target(loc);
		if (!target) return false;
		auto* const h = target->live_host();
		return h && h->send_event(gesture_event{pinch_gesture{target_loc(target, loc), delta, begins}});
	}

	void frame_impl::pan_start(const core::pointi loc)
	{
		auto* const owner = native_owner();
		auto* const target = event_target(loc);
		if (!owner || !target) return;
		owner->_pan_frame = target->id();
		const auto p = target_loc(target, loc);
		if (auto* const h = target->live_host())
			h->send_event(gesture_event{pan_gesture{gesture_phase::begin, p, p}});
	}

	void frame_impl::pan(const core::pointi start, const core::pointi current)
	{
		auto* const owner = native_owner();
		if (auto* const target = owner ? find(owner->_pan_frame) : nullptr)
			if (auto* const h = target->live_host())
				h->send_event(gesture_event{
					pan_gesture{gesture_phase::update, target_loc(target, start), target_loc(target, current)}});
	}

	void frame_impl::pan_end(const core::pointi start, const core::pointi end)
	{
		auto* const owner = native_owner();
		if (auto* const target = owner ? find(owner->_pan_frame) : nullptr)
			if (auto* const h = target->live_host())
				h->send_event(gesture_event{
					pan_gesture{gesture_phase::end, target_loc(target, start), target_loc(target, end)}});
		if (owner) owner->_pan_frame = 0;
	}

	bool frame_impl::touch_double_tap(const core::pointi loc)
	{
		auto* const target = event_target(loc);
		if (!target) return false;
		if (auto* const h = target->live_host())
			return h->send_event(gesture_event{double_tap_gesture{target_loc(target, loc)}});
		return false;
	}

	bool frame_impl::key_down(const platform::key key, const platform::key_state keys, const bool system)
	{
		auto* const target = focus_target();
		if (!target) return false;
		auto* const application = app();
		auto* const controls = target->_controls.get();
		const auto in_dialog = target->is_in_dialog();
		const auto typist = controls && controls->is_typing();
		// AltGr is Ctrl+Alt to Windows. A key it types a character with is text to a typing control: not a menu's
		// marked letter, nor an application's shortcut before the control has it.
		const auto alt_graph_text = typist && keys.alt_graph;
		const auto system_input = !alt_graph_text &&
		                          (system || key == platform::key::f10 || key == platform::key::alt || keys.alt);
		const auto typing = typist && (!keys.alt || alt_graph_text);

		// A menu bar in its menu mode takes every key first. It may live in the application frame
		// while focus belongs to a pane, so the focused frame and then each of its parents is asked.
		for (auto* current = target; current; current = current->parent())
		{
			auto* const manager = current->_controls.get();
			if (manager && manager->in_system_mode() && manager->system_key(key, keys, true)) return true;
		}

		// Otherwise an application's accelerators come before a menu bar's own use of F10 and Alt, as a
		// native accelerator table is translated before the menu activates. A typing control keeps the
		// keys it had, so only a frame whose keyboard is not in a text field asks the application here.
		auto app_offered = false;
		if (system_input && !typing && !in_dialog && application)
		{
			app_offered = true;
			if (application->key_down(key, keys)) return true;
		}
		if (system_input)
			for (auto* current = target; current; current = current->parent())
			{
				auto* const manager = current->_controls.get();
				if (manager && manager->system_key(key, keys, true)) return true;
			}

		if (typing)
		{
			const auto leaves = key == platform::key::escape || key == platform::key::up ||
			                    key == platform::key::down || key == platform::key::tab ||
			                    (key == platform::key::enter && !(controls->wants_return() && !keys.control));
			// A key the control works something open with - an edit's list of suggestions - is its own first.
			const auto offered_to_app = !in_dialog && leaves && application && !controls->claims_key(key, keys);
			if (offered_to_app && application->key_down(key, keys)) return true;
			if (controls->key_down(key, keys)) return true;

			if (!in_dialog && !offered_to_app && !alt_graph_text)
				if (const auto* const focused = controls->focused(); focused &&
				                                                     focused->traits.forwards_unhandled_keys &&
				                                                     application && application->key_down(key, keys))
					return true;
			return false;
		}
		// A modal dialog owns its keys. In particular, do not let an application shortcut consume
		// Escape, Return or navigation before the dialog's input manager sees them.
		if (!app_offered && !in_dialog && application && application->key_down(key, keys)) return true;
		if (controls && controls->key_down(key, keys)) return true;
		// An application that hosts its window itself - a shell - has been offered the key as the application.
		if (auto* const h = target->live_host(); h &&
		                                         (in_dialog || !application || h != application->as_frame_host()) &&
		                                         h->send_event(key_event{key, keys}))
			return true;
		if (in_dialog && key == platform::key::escape && !keys.alt)
		{
			for (auto* current = target; current; current = current->parent())
			{
				if (current->_kind == kind::dialog)
				{
					current->close(true);
					return true;
				}
			}
		}
		return false;
	}

	bool frame_impl::key_up(const platform::key key, const platform::key_state keys, const bool system)
	{
		auto* const target = focus_target();
		if (!target) return false;
		const auto system_input = system || key == platform::key::f10 || key == platform::key::alt || keys.alt;
		auto taken = false;
		for (auto* current = target; current && !taken; current = current->parent())
		{
			auto* const manager = current->_controls.get();
			taken = manager && (system_input || manager->in_system_mode()) && manager->system_key(key, keys, false);
		}

		// The release of whatever the application holds, as its press was offered to it - even one the menu bar takes:
		// a key held as a menu opened is let go of while the menu is open.
		auto* const application = app();
		const auto released = application && !target->is_in_dialog() && application->key_up(key, keys);
		return taken || released;
	}

	void frame_impl::offer_key_up(const platform::key key, const platform::key_state keys)
	{
		auto* const target = focus_target();
		auto* const application = app();
		if (target && application && !target->is_in_dialog()) application->key_up(key, keys);
	}

	void frame_impl::text(const std::string_view utf8)
	{
		auto* const target = focus_target();
		if (!target) return;
		if (target->_controls->is_typing())
		{
			target->_controls->text_input(utf8);
			return;
		}
		if (!target->is_in_dialog())
			if (auto* const application = app(); application && application->focus_mode() == ui::focus_mode::text_edit)
				application->text_input(utf8);
	}

	void frame_impl::text_editing(const std::string_view utf8, const int start, const int length)
	{
		auto* const target = focus_target();
		if (!target) return;
		if (target->_controls->is_typing()) target->_controls->text_editing(utf8, start, length);
	}

	void frame_impl::focus_changed(const bool has_focus_value)
	{
		auto* const owner = native_owner();
		if (!owner) return;

		// One window holds the keyboard. The platform takes it from one window before giving it to another, but not
		// from one the frame gave it to itself - an offscreen window, which the platform gives none - so that one
		// gives it up here.
		if (has_focus_value)
		{
			if (auto* const previous = find(keyboard_window);
			    previous && previous != owner && previous->_native_focus && !previous->_destroyed)
				previous->focus_changed(false);
			keyboard_window = owner->id();
		}

		owner->_native_focus = has_focus_value;
		auto* const target = owner->focus_target();
		if (!has_focus_value)
		{
			for (auto* current = target ? target : owner; current; current = current->parent())
				if (current->_controls) current->_controls->cancel_system_mode();
		}
		if (!target) return;
		if (has_focus_value) target->focus_gained();
		else target->focus_lost();
		owner->update_text_input();
	}

	void frame_impl::activated(const bool active)
	{
		if (auto* const h = live_host()) h->send_event(activate_event{active});
		if (!active)
		{
			for (auto* current = this; current; current = current->parent())
				if (current->_controls) current->_controls->cancel_system_mode();
			if (open_menu) open_menu->cancel();
		}
	}

	void frame_impl::close_requested()
	{
		close(true);
	}

	void frame_impl::context_menu(const core::pointi screen, const bool from_keyboard)
	{
		auto* const owner = native_owner();
		if (!owner || !owner->_window) return;
		frame_impl* target = nullptr;
		if (from_keyboard)
		{
			target = owner->focus_target();
			if (target && target->_controls->focused()) return;
		}
		else
		{
			const auto client = owner->_window->screen_to_client(screen);
			const auto hit = owner->hit_target(client);
			target = hit.first;
			if (target->_controls->context_menu(hit.second)) return;
		}

		// A pane has no menu of its own: as with the old child-window message chain, ask the root host and pass its
		// original screen coordinates through.
		if (auto* const menu = owner->menu_owner())
			if (auto* const h = menu->live_host())
			{
				const auto commands = h->menu(screen);
				if (!commands.empty()) menu->show_app_menu(core::recti(screen, core::sizei{}), commands);
			}
	}

	void frame_impl::cancel_mode()
	{
		cancel_pointer_capture();
		if (open_menu) open_menu->cancel();
	}

	void frame_impl::timer(const uint32_t id)
	{
		if (_device && _device->timer(id)) return;
		auto* const owner = native_owner();
		if (!owner) return;
		if (id == caret_timer_id)
		{
			if (auto* const target = find(owner->_caret_owner)) target->_controls->blink();
			return;
		}
		const auto found = owner->_timers.find(id);
		if (found == owner->_timers.end()) return;
		if (auto* const target = find(found->second))
		{
			if (target->_fade_timer_id == id) target->step_fade();
			else target->fire_timer();
		}
	}

	platform::hit_region frame_impl::hit_test(const core::pointi loc)
	{
		// This is always asked on the top-level window, for the pane under the point.
		const auto hit = hit_target(loc);
		auto* const target = hit.first;
		if (!target) return platform::hit_region::client;
		const auto local = hit.second;

		const frame_impl* caption_owner = target;
		while (caption_owner && caption_owner->is_pane_kind())
		{
			const auto* const holder = caption_owner->parent();
			if (!holder) break;
			caption_owner = holder;
		}
		const auto draws_caption = !caption_owner || caption_owner->_kind != kind::app ||
		                           caption_owner->_style.drawn_caption;

		// A toolbar maximize button is the one drawn control that is deliberately reported as a
		// native caption button. It may live in any frame, a pane included.
		if (draws_caption && target->_controls->caption_button_at(local) != 0)
			return platform::hit_region::maximize_button;
		if (target->_controls->hit(local)) return platform::hit_region::control;
		if (!draws_caption) return platform::hit_region::client;
		if (auto* const h = target->live_host(); h && h->is_caption_area(local)) return platform::hit_region::caption;

		// Only the dialog window's own ground moves the dialog. Panes and popups have their own pointer surfaces and
		// must never test their points against the dialog host.
		if (target->_kind == kind::dialog)
			if (auto* const h = target->live_host(); h && !h->is_control_area(local))
				return platform::hit_region::caption;
		return platform::hit_region::client;
	}

	void frame_impl::caption_button(const platform::caption_button_action action, const core::pointi loc)
	{
		auto* const owner = native_owner();
		if (!owner) return;
		if (action == platform::caption_button_action::leave)
		{
			if (auto* const tracked = find(owner->_caption_input)) tracked->_controls->caption_leave();
			owner->_caption_input = 0;
			return;
		}
		const auto hit = owner->hit_target(loc);
		auto* const target = hit.first;
		if (!target) return;
		const auto button = target->_controls->caption_button_at(hit.second);
		if (action == platform::caption_button_action::hover)
		{
			if (auto* const tracked = find(owner->_caption_input); tracked && tracked != target)
				tracked->_controls->caption_leave();
			if (button) target->_controls->caption_hover(button);
			owner->_caption_input = button ? target->id() : 0;
		}
		else if (action == platform::caption_button_action::press)
		{
			if (button) target->_controls->caption_press(button);
			owner->_caption_input = target->id();
		}
		else if (action == platform::caption_button_action::release)
		{
			if (auto* const tracked = find(owner->_caption_input))
				tracked->_controls->caption_release(tracked == target ? button : 0);
			owner->_caption_input = 0;
		}
	}

	platform::drop_effect frame_impl::drag_over(const platform::clipboard_data& data, const platform::key_state keys,
	                                            const core::pointi loc)
	{
		if (auto* const target = event_target(loc))
			if (auto* const h = target->live_host()) return h->drag_over(data, keys, target_loc(target, loc));
		return platform::drop_effect::none;
	}

	platform::drop_effect frame_impl::drag_drop(platform::clipboard_data& data, const platform::key_state keys,
	                                            const core::pointi loc)
	{
		if (auto* const target = event_target(loc))
			if (auto* const h = target->live_host()) return h->drag_drop(data, keys, target_loc(target, loc));
		return platform::drop_effect::none;
	}

	void frame_impl::drag_leave()
	{
		if (auto* const target = find(_hover_frame))
		{
			if (auto* const h = target->live_host()) h->send_event(drag_leave_event{});
		}
		else if (auto* const h = live_host()) h->send_event(drag_leave_event{});
	}

	void frame_impl::system_event(const platform::os_event_type event)
	{
		if (_kind == kind::app)
			if (auto* const application = app()) application->system_event(event);
	}

	render::measure_context* frame_impl::measure()
	{
		return measure_context();
	}

	bool frame_impl::has_keyboard_focus() const
	{
		return owns_focus();
	}

	// For a control that took the focus while its window did not have the keyboard: the control keeps it.
	void frame_impl::take_keyboard_focus()
	{
		auto* const owner = native_owner();
		if (!owner || !owner->_window || refuses_keyboard()) return;
		owner->change_focus(this);
		owner->_window->focus();
		// The platform tells a window it has given the keyboard nothing when asked again, though the frame took the
		// keyboard from it for an offscreen window it gave the keyboard itself (take_keyboard_as_if_pressed).
		if (!owner->_native_focus && owner->_window->has_focus()) owner->focus_changed(true);
		if (owner->_native_focus) focus_gained();
	}

	void frame_impl::capture_pointer(const bool capture)
	{
		auto* const owner = native_owner();
		if (!owner) return;
		if (capture)
		{
			owner->_capture_frame = id();
			if (owner->_window) owner->_window->capture(true);
		}
		else if (owner->_capture_frame == id())
		{
			owner->_capture_frame = 0;
			if (!owner->_tracking && owner->_window) owner->_window->capture(false);
		}
	}

	core::pointi frame_impl::client_to_screen(const core::pointi loc) const
	{
		const auto* const owner = native_owner();
		return owner && owner->_window ? owner->_window->client_to_screen(loc + origin_in_native()) : loc;
	}

	core::pointi frame_impl::screen_to_client(const core::pointi loc) const
	{
		const auto* const owner = native_owner();
		return owner && owner->_window ? owner->_window->screen_to_client(loc) - origin_in_native() : loc;
	}

	core::sizei frame_impl::client_extent() const
	{
		return extent();
	}

	std::optional<platform::window_placement> frame_impl::placement() const
	{
		if (!_window || _destroyed) return std::nullopt;
		return _window->placement();
	}

	void frame_impl::dark_caption(const bool dark)
	{
		if (_window && !_destroyed) _window->set_dark_caption(dark);
	}

	bool frame_impl::post_key(const platform::key key, const bool down, const bool repeat) const
	{
		const auto* const owner = native_owner();
		return owner && owner->_window && !owner->_destroyed && owner->_window->post_key(key, down, repeat);
	}

	bool frame_impl::post_pointer(const platform::pointer_action action, const platform::pointer_button button,
	                              const core::pointi loc) const
	{
		const auto* const owner = native_owner();
		return owner && owner->_window && !owner->_destroyed &&
		       owner->_window->post_pointer(action, button, loc + origin_in_native());
	}

	bool frame_impl::post_focus(const bool focused) const
	{
		const auto* const owner = native_owner();
		return owner && owner->_window && !owner->_destroyed && owner->_window->post_focus(focused);
	}

	bool frame_impl::hidden_from_desktop() const
	{
		const auto* const owner = native_owner();
		return owner && owner->_window && !owner->_destroyed && owner->_window->is_hidden_from_desktop();
	}

	// The window the frame draws in: its own, or for a pane its native owner's.
	platform::window* frame_impl::owner_window() const
	{
		const auto* const owner = native_owner();
		return owner && !owner->_destroyed ? owner->_window.get() : nullptr;
	}

}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Element-tree walking (walk_tree) and ui::input_manager (focus, Tab traversal, pointer/key/caption routing
// for retained ui::control widgets).

#include "libdesktop/ui.h"
#include "libdesktop/ui/input_manager.h"
#include "libdesktop/ui/pane.h"
#include "controls_internal.h"

#include <algorithm>

///////////////////////////////////////////////////////////////////////////////////////////////////
// Walking the tree
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	void walk_element(
		ui::element& e, const core::pointi offset, const bool visible, const bool enabled, const bool with_hidden,
		const std::optional<core::recti> clip,
		const core::function_ref<void(ui::element&, core::pointi, bool, bool, std::optional<core::recti>)> f)
	{
		const auto shown = visible && e.is_visible();
		if (!shown && !with_hidden) return;

		f(e, offset, shown, enabled, clip);

		auto below_clip = clip;
		if (e.clips_children())
		{
			const auto own = e.bounds.offset(offset);
			below_clip = below_clip ? below_clip->intersection(own) : own;
		}

		const auto below_offset = offset + e.children_offset();
		const auto below_enabled = enabled && e.is_enabled();
		e.visit_children([&](ui::element& c)
		{ walk_element(c, below_offset, shown, below_enabled, with_hidden, below_clip, f); });
	}

	// Walks from e to target; on unwind, asks each ancestor to reveal target's rect in that ancestor's content space.
	std::optional<core::recti> reveal_in_subtree(ui::element& e, const ui::control& target, bool& scrolled)
	{
		if (!e.is_visible()) return std::nullopt;
		if (e.kind == ui::element_kind::control && &e == &target) return e.bounds;

		std::optional<core::recti> found;
		e.visit_children([&](ui::element& c)
		{
			if (!found) found = reveal_in_subtree(c, target, scrolled);
		});

		if (!found) return std::nullopt;

		if (e.reveal_rect(*found)) scrolled = true;
		return found->offset(e.children_offset());
	}

	// The input managers alive, by id: a control keeps the id of the one that found it, and reaches it here.
	struct manager_registry
	{
		std::mutex mutex;
		std::unordered_map<uint32_t, ui::input_manager*> managers;
		uint32_t next_id = 1;
	};

	manager_registry& managers()
	{
		static manager_registry registry;
		return registry;
	}

	uint32_t register_manager(ui::input_manager* const manager)
	{
		auto& r = managers();
		const std::lock_guard lock(r.mutex);
		const auto id = r.next_id++;
		r.managers.emplace(id, manager);
		return id;
	}
}

void ui::walk_tree(element& root, const core::pointi offset, const bool with_hidden,
                   const core::function_ref<void(element&, core::pointi, bool, bool)> f)
{
	walk_element(root, offset, true, true, with_hidden, std::nullopt,
	             [&](element& e, const core::pointi origin, const bool shown, const bool enabled,
	                 const std::optional<core::recti>&) { f(e, origin, shown, enabled); });
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// The input manager
///////////////////////////////////////////////////////////////////////////////////////////////////

ui::input_manager::input_manager(const control_host host) : _host(host), _id(register_manager(this))
{
}

ui::input_manager::~input_manager()
{
	detach();
	auto& r = managers();
	const std::lock_guard lock(r.mutex);
	r.managers.erase(_id);
}

ui::input_manager* ui::input_manager::find(const uint32_t id) noexcept
{
	if (id == 0) return nullptr;
	auto& r = managers();
	const std::lock_guard lock(r.mutex);
	const auto found = r.managers.find(id);
	return found == r.managers.end() ? nullptr : found->second;
}

void ui::input_manager::detach()
{
	if (_caret_timer && !_detached) _host.caret_timer(false, {});
	_caret_timer = false;
	_detached = true;
	_focused = 0;
	_hover = 0;
	_captured = 0;
	_capturing = false;
	_system_control = 0;
	_keyboard_focus = false;
}

void ui::input_manager::control_gone(const element_id control)
{
	if (control == 0) return;
	if (_hover == control) _hover = 0;
	if (_captured == control) _captured = 0;
	if (_system_control == control) _system_control = 0;
	if (_focused != control) return;
	_focused = 0;
	// The control may be going with what holds it, the application's own objects among them, so the frame hears that
	// the keyboard is its own again once the event loop next runs, finding this manager again by id: nothing of the
	// application's is called while it is being destroyed.
	if (_detached) return;
	platform::run_ui([manager = _id]
	{
		auto* const m = find(manager);
		if (!m || m->_detached || m->_focused != 0) return;
		if (m->_keyboard_focus) m->_host.keyboard_to_frame();
		m->update_text_input();
	});
}

std::vector<ui::control*> ui::input_manager::find_controls(const bool with_hidden) const
{
	std::vector<control*> result;
	if (_detached) return result;

	auto* const h = _host.listener();
	if (!h) return result;

	auto& self = const_cast<input_manager&>(*this);

	h->visit_elements([&](element& root, const core::pointi offset)
	{
		walk_element(root, offset, true, true, with_hidden, std::nullopt,
		             [&](element& e, const core::pointi origin, bool, const bool ancestors_enabled,
		                 const std::optional<core::recti> clip)
		{
			if (e.kind != element_kind::control) return;
			auto& c = static_cast<control&>(e);
			c.found(self, origin, ancestors_enabled, clip);
			result.push_back(&c);
		});
	});

	return result;
}

ui::control* ui::input_manager::find_control(const element_id id) const
{
	if (id == 0) return nullptr;
	for (auto* const c : find_controls(true))
		if (c->id() == id) return c;
	return nullptr;
}

std::vector<ui::input_manager::frame_placement> ui::input_manager::layout()
{
	std::vector<frame_placement> frames;
	if (_detached) return frames;

	auto* const h = _host.listener();
	if (!h) return frames;

	std::vector<control*> requested;
	auto focused_shown = false;
	auto hover_shown = false;
	auto captured_shown = false;

	h->visit_elements([&](element& root, const core::pointi offset)
	{
		walk_element(root, offset, true, true, true, std::nullopt,
		             [&](element& e, const core::pointi origin, const bool visible, const bool ancestors_enabled,
		                 const std::optional<core::recti> clip)
		{
			if (e.kind == element_kind::pane)
			{
				frames.push_back({static_cast<pane&>(e).frame(), e.bounds.offset(origin),
				                  visible && !e.bounds.is_empty(), ancestors_enabled && e.is_enabled()});
			}
			else if (e.kind == element_kind::control)
			{
				auto& c = static_cast<control&>(e);
				c.found(*this, origin, ancestors_enabled, clip);

				if (visible)
				{
					if (c.id() == _focused) focused_shown = true;
					if (c.id() == _hover) hover_shown = true;
					if (c.id() == _captured) captured_shown = true;
					if (c.take_focus_request()) requested.push_back(&c);
				}
			}
		});
	});

	// What is no longer shown lets go of what it held, and a press held for a control its owner let go of ends.
	if (_capturing && !captured_shown) cancel_capture();
	if (_hover && !hover_shown) set_hover(nullptr);
	if (_focused && !focused_shown) focus(nullptr, false);

	for (auto* const c : requested)
	{
		if (c->can_focus())
		{
			focus(c, false);
			break;
		}
	}

	// A caret that moved takes an input method's window with it.
	update_text_input();
	return frames;
}

void ui::input_manager::invalidate(const core::recti bounds) const
{
	if (!_detached && !bounds.is_empty()) _host.invalidate(bounds);
}

void ui::input_manager::refresh()
{
	(void)find_controls(true);
}

ui::control* ui::input_manager::control_at(const core::pointi loc) const
{
	control* result = nullptr;

	// The last one drawn there is the one on top; controls clipped outside a scrolled viewport are not hit.
	for (auto* const c : find_controls(false))
	{
		if (c->hit_bounds().contains(loc)) result = c;
	}

	return result;
}

bool ui::input_manager::hit(const core::pointi loc) const
{
	return control_at(loc) != nullptr;
}

void ui::input_manager::set_hover(control* const c)
{
	const auto next = c ? c->id() : 0;
	if (_hover == next) return;

	if (auto* const previous = find_control(_hover))
	{
		previous->hovered = false;
		previous->send_event(pointer_leave_event{});
		previous->invalidate();
	}

	_hover = next;

	if (c)
	{
		c->hovered = true;
		c->invalidate();
	}
}

void ui::input_manager::release_capture()
{
	// Asked of the flag rather than the control, which its owner may have let go of while it held the press.
	if (!_capturing) return;
	_capturing = false;
	_captured = 0;
	if (!_detached) _host.capture_pointer(false);
}

void ui::input_manager::cancel_capture()
{
	const platform::dispatch_scope dispatching;
	if (!_capturing) return;
	auto* const captured = find_control(_captured);
	release_capture();
	if (captured) captured->send_event(capture_lost_event{});
}

namespace
{
	platform::pointer_event local_to(const ui::control& c, platform::pointer_event e)
	{
		e.loc = e.loc - c.origin();
		return e;
	}
}

bool ui::input_manager::pointer_move(const platform::pointer_event& e)
{
	const platform::dispatch_scope dispatching;
	if (_capturing)
	{
		if (auto* const captured = find_control(_captured))
		{
			auto local = local_to(*captured, e);
			local.captured = true;
			captured->send_event(pointer_move_event{local});
			if (!_detached) _host.set_cursor(captured->cursor_at(local.loc));
			return true;
		}
	}

	auto* const c = control_at(e.loc);
	set_hover(c);
	if (!c) return false;

	auto local = local_to(*c, e);
	local.captured = false;
	if (!_detached) _host.set_cursor(c->cursor_at(local.loc));
	c->send_event(pointer_move_event{local});
	return true;
}

// A left press focuses and captures, as a person's does; another button the control takes reaches it alone.
bool ui::input_manager::pointer_down(const platform::pointer_event& e)
{
	const platform::dispatch_scope dispatching;
	cancel_system_mode();
	auto* const c = control_at(e.loc);
	if (!c || !c->takes(local_to(*c, e))) return false;
	if (!c->enabled) return true;
	if (e.button != platform::pointer_button::left)
	{
		c->send_event(pointer_down_event{local_to(*c, e)});
		return true;
	}

	const auto had_focus = has_focus(*c);
	c->click_took_focus = !had_focus;
	if (c->traits.focus_on_click && c->can_focus()) focus(c, false);
	if (_detached)
	{
		c->click_took_focus = false;
		return true;
	}

	_captured = c->id();
	_capturing = true;
	_host.capture_pointer(true);
	c->click_took_focus = !had_focus && has_focus(*c);
	c->send_event(pointer_down_event{local_to(*c, e)});
	c->click_took_focus = false;
	return true;
}

bool ui::input_manager::pointer_up(const platform::pointer_event& e)
{
	const platform::dispatch_scope dispatching;
	if (e.button != platform::pointer_button::left)
	{
		auto* const c = control_at(e.loc);
		if (!c || !c->enabled || !c->takes(local_to(*c, e))) return false;
		c->send_event(pointer_up_event{local_to(*c, e)});
		return true;
	}

	// A press a control took ends here even when its owner has let go of the control since: the window's
	// pointer is let go of, and the release is not the frame's either.
	if (_capturing)
	{
		auto* const captured = find_control(_captured);
		release_capture();
		if (captured) captured->send_event(pointer_up_event{local_to(*captured, e)});
		return true;
	}

	return control_at(e.loc) != nullptr;
}

bool ui::input_manager::double_click(const platform::pointer_event& e)
{
	const platform::dispatch_scope dispatching;
	cancel_system_mode();
	auto* const c = control_at(e.loc);
	if (!c || !c->takes(local_to(*c, e))) return false;
	if (!c->enabled) return true;
	if (e.button != platform::pointer_button::left)
	{
		c->send_event(double_click_event{local_to(*c, e)});
		return true;
	}

	const auto had_focus = has_focus(*c);
	c->click_took_focus = !had_focus;
	if (c->traits.focus_on_click && c->can_focus()) focus(c, false);
	if (_detached)
	{
		c->click_took_focus = false;
		return true;
	}

	_captured = c->id();
	_capturing = true;
	_host.capture_pointer(true);
	c->click_took_focus = !had_focus && has_focus(*c);
	c->send_event(double_click_event{local_to(*c, e)});
	c->click_took_focus = false;
	return true;
}

void ui::input_manager::pointer_leave()
{
	const platform::dispatch_scope dispatching;
	if (!_capturing) set_hover(nullptr);
}

bool ui::input_manager::wheel(const platform::wheel_event& e)
{
	const platform::dispatch_scope dispatching;
	auto* const c = control_at(e.loc);
	if (!c || !c->enabled) return false;
	auto local = e;
	local.loc = e.loc - c->origin();
	return c->send_event(wheel_event{local});
}

bool ui::input_manager::context_menu(const core::pointi loc)
{
	const platform::dispatch_scope dispatching;
	cancel_system_mode();
	auto* const c = control_at(loc);
	if (!c || !c->enabled) return false;

	if (c->traits.focus_on_click && c->can_focus() && _focused != c->id()) focus(c, false);

	const auto commands = c->context_commands(loc - c->origin());
	if (commands.empty()) return false;

	if (!_detached) track_menu(core::recti(_host.client_to_screen(loc), core::sizei{}), commands);
	return true;
}

std::optional<platform::cursor> ui::input_manager::cursor(const core::pointi loc) const
{
	if (_capturing)
		if (const auto* const captured = find_control(_captured)) return captured->cursor_at(loc - captured->origin());
	if (const auto* const c = control_at(loc)) return c->cursor_at(loc - c->origin());
	return std::nullopt;
}

bool ui::is_tab_stop(const control& c, const std::span<control* const> controls)
{
	if (!c.is_visible() || !c.can_focus()) return false;
	const auto group = c.traits.radio_group;
	if (group < 0) return true;
	const auto* const radio = c.traits.kind == control_kind::button ? static_cast<const button*>(&c) : nullptr;
	if (!radio || radio->checked()) return true;

	return std::ranges::none_of(controls, [&c, group](control* const other)
	{
		if (other == &c || other->traits.radio_group != group) return false;
		const auto* const member = other->traits.kind == control_kind::button ? static_cast<const button*>(other)
		                                                                      : nullptr;
		return member && member->checked() && member->can_focus();
	});
}

bool ui::input_manager::move_focus(const bool forward)
{
	const auto controls = find_controls(false);

	std::vector<control*> stops;
	for (auto* const c : controls)
		if (is_tab_stop(*c, controls) || c->id() == _focused) stops.push_back(c);
	if (stops.empty()) return false;

	const auto current = std::ranges::find_if(stops, [this](const control* c) { return c->id() == _focused; });
	size_t next = 0;

	if (current == stops.end())
	{
		next = forward ? 0 : stops.size() - 1;
	}
	else
	{
		const auto index = static_cast<size_t>(current - stops.begin());
		next = forward ? (index + 1) % stops.size() : (index + stops.size() - 1) % stops.size();
	}

	if (stops[next]->id() == _focused && !is_tab_stop(*stops[next], controls)) return false;
	focus(stops[next], stops[next]->traits.typing);
	return true;
}

namespace
{
	// The shown elements holding target under e, outermost first; false, with nothing added, where e holds none.
	bool find_holders(ui::element& e, const ui::element* const target, std::vector<ui::element*>& holders)
	{
		if (!e.is_visible()) return false;
		if (&e == target) return true;
		holders.push_back(&e);
		auto found = false;
		e.visit_children([&](ui::element& child)
		{
			if (!found) found = find_holders(child, target, holders);
		});
		if (!found) holders.pop_back();
		return found;
	}
}

bool ui::input_manager::offer_to_holders(const control& focused, const platform::key key,
                                         const platform::key_state keys) const
{
	auto* const h = _detached ? nullptr : _host.listener();
	if (!h) return false;

	std::vector<element*> holders;
	auto found = false;
	h->visit_elements([&](element& root, core::pointi)
	{
		if (!found) found = find_holders(root, &focused, holders);
	});

	for (auto i = holders.rbegin(); found && i != holders.rend(); ++i)
		if ((*i)->key_from_within(key, keys)) return true;
	return false;
}

bool ui::input_manager::key_down(const platform::key key, const platform::key_state keys)
{
	const platform::dispatch_scope dispatching;
	if (_detached) return false;

	auto* const focused = find_control(_focused);

	// A pending Alt tap has no focus of its own; notify the control so any other key cancels the tap.
	if (auto* const pending = find_control(_system_control); pending && !in_system_mode() && key != platform::key::alt)
		(void)pending->_features->system_keys.key(*pending, key, keys, true);

	if (focused && focused->can_focus())
	{
		if (focused->send_event(key_event{key, keys})) return true;

		// The arrows walk a radio group, checking each button they land on.
		const auto group = focused->traits.radio_group;

		if (group >= 0 && !keys.has_command_modifier() &&
		    (key == platform::key::up || key == platform::key::down || key == platform::key::left ||
		     key == platform::key::right))
		{
			const auto forward = key == platform::key::down || key == platform::key::right;
			std::vector<button*> members;
			for (auto* const c : find_controls(false))
			{
				if (c->traits.radio_group != group || !c->can_focus()) continue;
				if (c->traits.kind == control_kind::button) members.push_back(static_cast<button*>(c));
			}

			const auto current = std::ranges::find(members, focused);

			if (current != members.end() && members.size() > 1)
			{
				const auto index = static_cast<size_t>(current - members.begin());
				auto* const next =
					members[forward ? (index + 1) % members.size() : (index + members.size() - 1) % members.size()];
				focus(next, false);
				next->click();
			}

			return true;
		}

		if (offer_to_holders(*focused, key, keys)) return true;
	}

	if (key == platform::key::tab && !keys.has_command_modifier())
	{
		return move_focus(!keys.shift);
	}

	if (!_host.is_dialog()) return false;

	// A dialog's buttons answer to the key their label marks: with Alt, or alone while the focused
	// control takes no typing, as the dialog manager pressed native buttons. A check box or radio
	// button takes the focus as it changes.
	if (!keys.control && !keys.meta && (keys.alt || !is_typing()) && key != platform::key::none)
	{
		for (auto* const c : find_controls(false))
		{
			if (c->mnemonic != key || !c->can_focus()) continue;
			if (c->traits.kind == control_kind::button)
			{
				auto* const b = static_cast<button*>(c);
				if (!b->traits.push_button) focus(b, false);
				b->click();
				return true;
			}
		}
	}

	if (!keys.alt && !keys.meta)
	{
		if (key == platform::key::enter && !keys.control)
		{
			for (auto* const c : find_controls(false))
			{
				if (!c->traits.default_button || !c->enabled) continue;
				if (c->traits.kind == control_kind::button)
				{
					static_cast<button*>(c)->click();
					return true;
				}
			}
		}
		else if (key == platform::key::escape)
		{
			_host.close(true);
			return true;
		}
	}

	return false;
}

bool ui::input_manager::system_key(const platform::key key, const platform::key_state keys, const bool down)
{
	if (_detached) return false;

	for (auto* const c : find_controls(false))
	{
		if (!c->enabled || !c->ancestors_enabled) continue;
		if (const auto& system = c->_features->system_keys; system && system.key(*c, key, keys, down))
		{
			_system_control = c->id();
			return true;
		}
	}

	return false;
}

bool ui::input_manager::in_system_mode() const
{
	const auto* const active = find_control(_system_control);
	return active && active->is_visible() && active->_features->system_keys.active(*active);
}

void ui::input_manager::cancel_system_mode()
{
	auto* const active = find_control(_system_control);
	if (active && active->is_visible()) active->_features->system_keys.cancel(*active);

	// A mouse-opened bar has not necessarily handled a system key yet, so it has no remembered owner.
	for (auto* const c : find_controls(false))
	{
		const auto& system = c->_features->system_keys;
		if (system && c != active && c->is_visible() && system.active(*c)) system.cancel(*c);
	}

	_system_control = 0;
}

bool ui::input_manager::text_input(const std::string_view text)
{
	const platform::dispatch_scope dispatching;
	auto* const focused = find_control(_focused);
	if (!focused || !focused->can_focus() || !focused->traits.typing) return false;
	return focused->send_event(text_event{text});
}

bool ui::input_manager::text_editing(const std::string_view text, const int start, const int length)
{
	const platform::dispatch_scope dispatching;
	auto* const focused = find_control(_focused);
	if (!focused || !focused->can_focus() || !focused->traits.typing) return false;
	return focused->send_event(text_editing_event{text, start, length});
}

bool ui::input_manager::claims_key(const platform::key key, const platform::key_state keys) const
{
	if (!_keyboard_focus) return false;
	const auto* const focused = find_control(_focused);
	return focused && focused->can_focus() && focused->claims_key(key, keys);
}

bool ui::input_manager::keyboard_focus(const bool has_focus)
{
	if (!has_focus) cancel_system_mode();
	auto* const focused = find_control(_focused);
	if (_keyboard_focus == has_focus) return focused != nullptr;
	_keyboard_focus = has_focus;

	if (focused)
	{
		focused->send_event(keyboard_event{has_focus});
		focused->invalidate();

		if (auto* const h = _detached ? nullptr : _host.listener())
			h->send_event(focus_changed_event{has_focus, focused});
	}

	update_text_input();
	return focused != nullptr;
}

void ui::input_manager::clear_focus()
{
	focus(nullptr, false);
}

void ui::input_manager::blink()
{
	if (!_keyboard_focus) return;
	if (auto* const focused = find_control(_focused)) focused->send_event(blink_event{});
}

void ui::input_manager::tick()
{
	for (auto* const c : find_controls(false))
		if (const auto update = c->_features->tick) update(*c);
}

void ui::input_manager::scale_changed()
{
	// Hidden ones too, so one shown later is measured at the new scale.
	for (auto* const c : find_controls(true))
	{
		c->send_event(scale_changed_event{});
		c->invalidate();
	}
}

bool ui::input_manager::focus_first()
{
	for (auto* const c : find_controls(false))
	{
		if (c->traits.first_focus_candidate && c->enabled)
		{
			focus(c, c->traits.typing);
			return true;
		}
	}

	return false;
}

bool ui::input_manager::focus(control* const c)
{
	if (!c) return false;
	const auto controls = find_controls(false);
	if (std::ranges::find(controls, c) == controls.end()) return false;
	focus(c, false);
	return true;
}

void ui::input_manager::reveal_control(const control& target)
{
	auto* const h = _detached ? nullptr : _host.listener();
	if (!h) return;

	auto scrolled = false;
	h->visit_elements([&](element& root, const core::pointi) { reveal_in_subtree(root, target, scrolled); });

	if (scrolled)
	{
		(void)find_controls(false);
		_host.invalidate({});
	}
}

void ui::input_manager::focus(control* const c, const bool select_all)
{
	if (_detached) return;

	const auto previous_id = _focused;
	const auto next_id = c ? c->id() : 0;

	if (_focused != next_id)
	{
		_focused = next_id;

		if (auto* const previous = find_control(previous_id))
		{
			previous->send_event(focus_event{false, false});

			if (auto* const still_prev = find_control(previous_id))
			{
				still_prev->invalidate();

				if (_keyboard_focus)
					if (auto* const h = _host.listener()) h->send_event(focus_changed_event{false, still_prev});
			}
		}

		if (_detached || _focused != next_id)
		{
			update_text_input();
			return;
		}

		if (next_id != 0)
		{
			if (auto* const target = find_control(next_id))
			{
				reveal_control(*target);

				if (_detached || _focused != next_id)
				{
					update_text_input();
					return;
				}

				if (auto* const after_reveal = find_control(next_id))
					after_reveal->send_event(focus_event{true, select_all});

				if (_detached || _focused != next_id)
				{
					update_text_input();
					return;
				}

				if (auto* const after_focus = find_control(next_id))
				{
					after_focus->invalidate();

					if (_keyboard_focus)
						if (auto* const h = _host.listener()) h->send_event(focus_changed_event{true, after_focus});
				}
			}
		}
		else if (previous_id != 0 && _keyboard_focus)
		{
			_host.keyboard_to_frame();
		}
	}
	else if (next_id != 0 && select_all)
	{
		if (auto* const target = find_control(next_id))
		{
			target->send_event(focus_event{true, true});
			if (_detached || _focused != next_id)
			{
				update_text_input();
				return;
			}
			if (auto* const after_focus = find_control(next_id)) after_focus->invalidate();
		}
	}

	// Taking the window's keyboard focus reports the control's focus through keyboard_focus.
	if (_focused != 0 && !_keyboard_focus && !_detached && find_control(_focused)) _host.take_keyboard_focus();
	update_text_input();
}

ui::control* ui::input_manager::focused() const
{
	return find_control(_focused);
}

bool ui::input_manager::has_focus(const control& c) const
{
	return _keyboard_focus && _focused != 0 && _focused == c.id();
}

bool ui::input_manager::is_typing() const
{
	if (!_keyboard_focus) return false;
	const auto* const focused = find_control(_focused);
	return focused && focused->can_focus() && focused->traits.typing;
}

bool ui::input_manager::wants_return() const
{
	if (!_keyboard_focus) return false;
	const auto* const focused = find_control(_focused);
	return focused && focused->traits.wants_return;
}

bool ui::input_manager::is_tracking() const
{
	return _capturing;
}

void ui::input_manager::update_text_input()
{
	if (_detached) return;
	const auto* const focused = _keyboard_focus ? find_control(_focused) : nullptr;
	const auto typing = focused && focused->can_focus() && focused->traits.typing;
	const auto caret = typing ? focused->caret_bounds().offset(focused->origin()) : core::recti{};
	const auto blinks = typing && platform::caret_blink_time() > std::chrono::milliseconds::zero();

	_host.text_input(typing, caret);

	if (blinks != _caret_timer)
	{
		_caret_timer = blinks;
		_host.caret_timer(blinks, platform::caret_blink_time());
	}
}

void ui::input_manager::caret_moved(const control& c)
{
	if (_focused != c.id() || !_keyboard_focus || _detached) return;

	_host.text_input(true, c.caret_bounds().offset(c.origin()));

	// Restarting the timer restarts the blink, so a caret that just moved shows straight away.
	if (_caret_timer) _host.caret_timer(true, platform::caret_blink_time());
}

void ui::input_manager::pressed_radio(const button& pressed)
{
	const auto group = pressed.traits.radio_group;
	if (group < 0) return;

	// Every member hears its new state, as each auto-radio button in a native group did.
	std::vector<button*> members;
	for (auto* const c : find_controls(false))
	{
		if (c->traits.radio_group != group) continue;
		if (c->traits.kind == control_kind::button) members.push_back(static_cast<button*>(c));
	}

	for (auto* const c : members) c->checked(c == &pressed);
	for (auto* const c : members) c->notify_changed();
}

void ui::input_manager::track_menu(const core::recti screen_bounds, const std::vector<command_ptr>& commands)
{
	if (_detached || commands.empty()) return;

	// The menu takes the pointer, so a press that opened it must let go first.
	release_capture();
	_host.track_menu(screen_bounds, commands);
}

int ui::input_manager::caption_button_at(const core::pointi loc) const
{
	if (_detached || !_host.presents_caption_button()) return 0;

	for (auto* const c : find_controls(false))
	{
		if (const auto& caption = c->_features->caption)
			if (const auto id = caption.at(*c, loc - c->origin())) return id;
	}

	return 0;
}

void ui::input_manager::caption_hover(const int id)
{
	const auto previous = _caption.hover_id;
	if (!_caption.hover(id)) return;

	for (auto* const c : find_controls(false))
	{
		if (const auto& caption = c->_features->caption;
		    caption && (caption.contains(*c, previous) || caption.contains(*c, id)))
			c->invalidate();
	}
}

void ui::input_manager::caption_press(const int id)
{
	if (_caption.press(id))
	{
		for (auto* const c : find_controls(false))
		{
			if (const auto& caption = c->_features->caption; caption && caption.contains(*c, id)) c->invalidate();
		}
	}
}

void ui::input_manager::caption_release(const int id)
{
	const auto invoke_id = _caption.release(id);
	const auto controls = find_controls(false);

	for (auto* const c : controls)
	{
		if (const auto& caption = c->_features->caption; caption && caption.contains(*c, id)) c->invalidate();
	}

	if (invoke_id == 0) return;

	for (auto* const c : controls)
	{
		if (const auto& caption = c->_features->caption; caption && caption.contains(*c, invoke_id))
		{
			caption.invoke(*c, invoke_id);
			return;
		}
	}
}

void ui::input_manager::caption_leave()
{
	const auto hovered = _caption.hover_id;
	const auto pressed = _caption.pressed_id;

	if (_caption.leave())
	{
		for (auto* const c : find_controls(false))
		{
			if (const auto& caption = c->_features->caption;
			    caption && (caption.contains(*c, hovered) || caption.contains(*c, pressed)))
				c->invalidate();
		}
	}
}

core::recti ui::probe_edit_range_bounds(const edit* const edit, const size_t start, const size_t end)
{
	return edit ? drawn_edit_range_bounds(*edit, start, end) : core::recti{};
}

std::vector<ui::command_ptr> ui::probe_edit_context_commands(edit* const edit, const core::pointi loc)
{
	return edit ? drawn_edit_context_commands(*edit, loc) : std::vector<command_ptr>{};
}

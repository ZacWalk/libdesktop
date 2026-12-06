// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The portable frame layer (lifecycle, layout, painting, panes, timers, and public frame entry points).
// Input routing lives in frame_input.cpp; popups, menus, bubbles, capture, and synthetic input live in
// frame_popups.cpp.

#include "frame_internal.h"
#include "file_picker.h"
#include "modal_dialog.h"
#include "question.h"

namespace
{
	std::atomic_uint32_t next_frame_id = 1;

	// Every frame alive, by id: what keeps a frame to reach it again keeps its id, and finds it here.
	struct frame_registry
	{
		std::mutex mutex;
		std::map<ui::frame_id, ui::frame*> frames;
	};

	frame_registry& registry()
	{
		static frame_registry instance;
		return instance;
	}
}

ui::frame::frame() noexcept : _id(next_frame_id.fetch_add(1, std::memory_order_relaxed))
{
	auto& r = registry();
	const std::lock_guard lock(r.mutex);
	r.frames.emplace(_id, this);
}

ui::frame::~frame()
{
	frame::released();
}

void ui::frame::released() noexcept
{
	auto& r = registry();
	const std::lock_guard lock(r.mutex);
	r.frames.erase(_id);
}

ui::frame* ui::find_frame(const frame_id id) noexcept
{
	if (id == 0) return nullptr;
	auto& r = registry();
	const std::lock_guard lock(r.mutex);
	const auto found = r.frames.find(id);
	return found == r.frames.end() ? nullptr : found->second;
}

namespace ui::frame_detail
{
	frame_id keyboard_frame = 0;
	frame_id keyboard_window = 0;
	ui::menu_session* open_menu = nullptr;
	platform::modal_filter* open_menu_filter = nullptr;
	frame_id sent_press_window = 0;
	frame_id sent_hover_window = 0;

	namespace
	{
		std::atomic_uint32_t next_pane_timer_id = 0x1000u;

		// The frame layer's own frames, which it scans for the windows one made, by id in the order they were made.
		std::map<frame_id, frame_impl*>& impl_registry()
		{
			static std::map<frame_id, frame_impl*> frames;
			return frames;
		}

		void collect_panes(ui::element& e, std::vector<frame_impl*>& result)
		{
			if (e.kind == ui::element_kind::pane)
			{
				if (auto* const frame = find(static_cast<ui::pane&>(e).frame().id())) result.push_back(frame);
				return;
			}
			e.visit_children([&result](ui::element& child) { collect_panes(child, result); });
		}
	}

	uint32_t allocate_pane_timer_id()
	{
		for (;;)
		{
			const auto result = next_pane_timer_id.fetch_add(1, std::memory_order_relaxed);
			if (result != 0 && result != frame_timer_id && result != fade_timer_id && result != caret_timer_id &&
			    result != hidden_standby_timer_id)
				return result;
		}
	}

	bool takes_keyboard(const platform::window_kind kind)
	{
		return kind != platform::window_kind::popup && kind != platform::window_kind::presentation;
	}

	frame_impl* find(const frame_id id)
	{
		if (id == 0) return nullptr;
		const auto& frames = impl_registry();
		const auto found = frames.find(id);
		return found == frames.end() ? nullptr : found->second;
	}

	std::vector<frame_impl*> all_frames()
	{
		std::vector<frame_impl*> result;
		for (const auto& [id, frame] : impl_registry()) result.push_back(frame);
		return result;
	}

	ui::frame_host& frame_impl::host() const
	{
		if (const auto* const own = std::get_if<std::reference_wrapper<ui::frame_host>>(&_host)) return own->get();
		return std::get<std::reference_wrapper<ui::pane>>(_host).get().host();
	}

	ui::frame_host* frame_impl::live_host() const
	{
		return _destroying ? nullptr : &host();
	}

	ui::app* frame_impl::app() const
	{
		if (_app) return &_app->get();
		const auto* const owner = native_owner();
		return owner && owner != this && owner->_app ? &owner->_app->get() : nullptr;
	}

	frame_impl* frame_impl::parent() const
	{
		return find(_parent);
	}

	std::vector<frame_impl*> frame_impl::panes() const
	{
		std::vector<frame_impl*> result;
		if (_destroying) return result;
		host().visit_elements([&result](ui::element& root, core::pointi) { collect_panes(root, result); });
		return result;
	}

	std::vector<frame_impl*> frame_impl::owned_windows() const
	{
		std::vector<frame_impl*> result;
		for (auto* const frame : all_frames())
			if (frame != this && frame->_kind != kind::pane && frame->_parent == id()) result.push_back(frame);
		return result;
	}

	frame_impl* frame_impl::native_owner()
	{
		if (_window) return this;
		auto* const p = parent();
		return p ? p->native_owner() : nullptr;
	}

	const frame_impl* frame_impl::native_owner() const
	{
		if (_window) return this;
		const auto* const p = parent();
		return p ? p->native_owner() : nullptr;
	}

	core::pointi frame_impl::origin_in_native() const
	{
		core::pointi result;
		for (auto* current = this; current && !current->_window; current = current->parent())
			result = result + current->_bounds.top_left();
		return result;
	}

	core::pointi frame_impl::local_from_native(const core::pointi loc) const
	{
		return loc - origin_in_native();
	}

	core::sizei frame_impl::extent() const
	{
		return _window ? _extent : _bounds.extent();
	}

	bool frame_impl::is_shown() const
	{
		if (_window)
		{
			if (!_window->is_visible()) return false;
		}
		else if (!_visible || _parent == 0)
		{
			return false;
		}
		const auto* const p = parent();
		return !p || p->is_shown();
	}

	bool frame_impl::is_enabled_here() const
	{
		if (_disable_count != 0 || _tree_disabled) return false;
		const auto* const p = parent();
		return !p || p->is_enabled_here();
	}

	bool frame_impl::holds(const frame_impl* frame) const
	{
		for (auto* current = frame; current; current = current->parent())
			if (current == this) return true;
		return false;
	}

	// SetFocus refuses a destroyed window, or one in a disabled window. Only regions are walked: a native
	// window's own state is the platform's to enforce, and a dialog's parent is disabled while it is open.
	bool frame_impl::refuses_keyboard() const
	{
		if (_destroyed || _destroying) return true;
		for (auto* current = this; current && !current->_window; current = current->parent())
			if (current->_disable_count != 0 || current->_tree_disabled) return true;
		return false;
	}

	// Windows gives the keyboard to the parent of a child window it hides, disables or destroys, and takes
	// the pointer from one it disables or destroys. A pane has no native window to lose them, so the frame
	// does the same: the keyboard goes to the nearest frame above that is live, shown and enabled, or else
	// to the native window drawing it. A pane being destroyed lets go quietly: what it holds is going with it and
	// is not told, and the frame taking the keyboard hears of it once the event loop next runs (refocus_later), so
	// nothing of the application's, which may be destroying what the pane shows, is called meanwhile.
	void frame_impl::release_input(const bool pointer, const bool destroying)
	{
		if (_window) return;
		auto* const owner = native_owner();
		if (!owner || owner->_destroyed) return;
		const auto inside = [this](const frame_id holder)
		{
			const auto* const frame = find(holder);
			return frame && holds(frame);
		};
		if (pointer)
		{
			if (inside(owner->_capture_frame) || inside(owner->_tracking_frame)) cancel_pointer_capture(destroying);
			if (inside(owner->_pan_frame)) owner->_pan_frame = 0;
		}
		if (!inside(owner->_focus_frame)) return;

		// A pane hidden, disabled or destroyed takes all it draws with it, so the keyboard goes to the
		// lowest frame above every one that cannot take it.
		frame_impl* next = nullptr;
		for (auto* current = parent(); current && current != owner; current = current->parent())
		{
			if (current->_destroyed || !current->_visible || current->_disable_count != 0 || current->_tree_disabled)
				next = nullptr;
			else if (!next) next = current;
		}
		if (destroying) owner->refocus_later(next ? next : owner);
		else owner->change_focus(next ? next : owner);
	}

	// The keyboard is next's at once as the frames see it, and next - its controls, then its host - hears so once the
	// event loop next runs, if it has the keyboard still. The frame that had it is going, and is not told.
	void frame_impl::refocus_later(frame_impl* const next)
	{
		const auto target = next ? next->id() : 0;
		_focus_frame = target;
		if (!_native_focus || target == 0) return;
		platform::run_ui([owner = id(), target]
		{
			const auto* const o = find(owner);
			if (!o || o->_destroyed || o->_destroying || !o->_native_focus || o->_focus_frame != target) return;
			if (auto* const t = find(target)) t->focus_gained();
		});
	}

	render::measure_context* frame_impl::own_measure() const
	{
		if (_device) return &_device->context();
		return _headless_measure.get();
	}

	render::measure_context* frame_impl::measure_context()
	{
		if (auto* const mc = own_measure()) return mc;
		if (auto* const owner = native_owner(); owner && owner != this)
			if (auto* const mc = owner->own_measure()) return mc;
		for (auto* const child : panes())
			if (auto* const mc = child->measure_context()) return mc;
		return nullptr;
	}

	frame_impl* frame_impl::focus_target()
	{
		auto* const owner = native_owner();
		if (!owner) return nullptr;
		auto* const target = find(owner->_focus_frame);
		return target ? target : owner;
	}

	const frame_impl* frame_impl::focus_target() const
	{
		const auto* const owner = native_owner();
		if (!owner) return nullptr;
		const auto* const target = find(owner->_focus_frame);
		return target ? target : owner;
	}

	bool frame_impl::owns_focus() const
	{
		const auto* const owner = native_owner();
		return owner && owner->_native_focus && owner->focus_target() == this;
	}

	void frame_impl::update_text_input()
	{
		auto* const owner = native_owner();
		if (!owner || !owner->_window) return;
		const auto* const target = owner->focus_target();
		const auto controls_typing = target && target->_controls->is_typing();
		const auto* const application = owner->app();
		const auto app_typing = owner->_native_focus && application &&
		                        application->focus_mode() == ui::focus_mode::text_edit;
		const auto caret = controls_typing ? target->_control_caret.offset(target->origin_in_native()) : core::recti{};
		owner->_window->set_text_input(controls_typing || app_typing, caret);
	}

	void frame_impl::sync_popup_scale()
	{
		if (!_device || !_window || _window->kind() != platform::window_kind::popup) return;
		auto* const p = parent();
		if (!p) return;
		auto* const source = p->measure_context();
		if (!source) return;

		// The native popup can receive a monitor-DPI value of its own. The old window layer
		// deliberately shared the owner's draw context, so copy the portable metrics after the
		// device has handled the notification.
		auto& target = _device->context();
		target.update_font_size(core::round(p->scale_factor() * render::base_font_size()));
		target.scale_factor = source->scale_factor;
		target.icon_cxy = source->icon_cxy;
		target.padding2 = source->padding2;
		target.padding1 = source->padding1;
		target.handle_cxy = source->handle_cxy;
		target.scroll_width = source->scroll_width;
	}

	void frame_impl::update_resize_scale()
	{
		auto* top = this;
		while (auto* const p = top->parent()) top = p;
		if (!top->_window || top->_window->kind() != platform::window_kind::app) return;
		top->_window->set_resize_scale(static_cast<double>(render::base_font_size()) /
		                               static_cast<double>(render::default_font_size));
	}

	void frame_impl::report_focus(const bool has_focus)
	{
		if (_destroying) return;
		const auto pane = is_pane_kind();
		auto& own = host();
		if (pane) own.send_event(pane_focus_changed_event{has_focus, this});
		else own.send_event(focus_changed_event{has_focus, nullptr});
		if (!pane) return;
		if (auto* const holder = parent())
			if (auto* const holder_host = holder->live_host())
				holder_host->send_event(pane_focus_changed_event{has_focus, this});
	}

	void frame_impl::focus_gained()
	{
		if (_has_focus) return;
		_has_focus = true;
		if (!_controls->keyboard_focus(true)) report_focus(true);
		keyboard_frame = id();
		update_text_input();
		invalidate();
	}

	void frame_impl::focus_lost()
	{
		if (!_has_focus) return;
		_has_focus = false;
		if (!_controls->keyboard_focus(false)) report_focus(false);
		if (keyboard_frame == id()) keyboard_frame = 0;
		update_text_input();
	}

	void frame_impl::change_focus(frame_impl* const next)
	{
		auto* const owner = native_owner();
		if (!owner) return;
		auto* const previous = find(owner->_focus_frame);
		if (previous == next) return;
		if (owner->_native_focus && previous) previous->focus_lost();
		owner->_focus_frame = next ? next->id() : 0;
		if (owner->_native_focus && next) next->focus_gained();
	}

	frame_impl* frame_impl::frame_at(const core::pointi loc)
	{
		const auto children = panes();
		for (auto i = children.rbegin(); i != children.rend(); ++i)
		{
			auto* const child = *i;
			if (child->_window || !child->is_shown() || !child->_bounds.contains(loc)) continue;
			// As Windows passes a disabled child window's pointer input to its parent.
			if (child->_disable_count != 0 || child->_tree_disabled) return this;
			if (auto* const deeper = child->frame_at(loc - child->_bounds.top_left())) return deeper;
			return child;
		}
		return this;
	}

	// Hit testing a top-level window: the pane under the point and the point in its client pixels.
	std::pair<frame_impl*, core::pointi> frame_impl::hit_target(const core::pointi loc)
	{
		const auto children = panes();
		for (auto i = children.rbegin(); i != children.rend(); ++i)
		{
			auto* const child = *i;
			if (!child->is_shown() || !child->_bounds.contains(loc)) continue;
			if (child->_disable_count != 0 || child->_tree_disabled) return {this, loc};
			return child->hit_target(loc - child->_bounds.top_left());
		}
		return {this, loc};
	}

	frame_impl* frame_impl::event_target(const core::pointi loc)
	{
		auto* const owner = native_owner();
		if (!owner) return nullptr;
		if (owner != this) return this;
		if (auto* const captured = find(owner->_capture_frame)) return captured;
		if (auto* const tracking = find(owner->_tracking_frame)) return tracking;
		return owner->frame_at(loc);
	}

	core::pointi frame_impl::target_loc(const frame_impl* const target, const core::pointi loc) const
	{
		return target ? target->local_from_native(loc) : loc;
	}

	frame_impl* frame_impl::menu_owner()
	{
		auto* result = native_owner();
		while (result && result->is_pane_kind())
		{
			auto* const p = result->parent();
			if (!p) break;
			result = p;
		}
		return result;
	}

	bool frame_impl::is_in_dialog() const
	{
		for (auto* current = this; current; current = current->parent())
			if (current->_kind == kind::dialog) return true;
		return false;
	}

	void frame_impl::set_cursor_direct(const platform::cursor cursor)
	{
		_cursor = cursor;
		if (auto* const owner = native_owner(); owner && owner->_window) owner->_window->set_cursor(cursor);
	}

	void frame_impl::apply_frame_placement(const ui::input_manager::frame_placement& placement)
	{
		auto* const child = find(placement.frame.get().id());
		if (!child || child == this) return;
		const auto moved = child->_parent != id();
		if (moved) child->place_pane(id());

		// A pane is enabled as its element is in the tree holding it, apart from what its host asks of its frame.
		const auto disabled = !placement.enabled;
		if (child->_tree_disabled != disabled)
		{
			child->_tree_disabled = disabled;
			if (disabled) child->release_input(true);
			invalidate(placement.bounds, false);
		}

		const auto old_bounds = child->_bounds;
		const auto old_visible = child->_visible;
		const auto old_extent = child->extent();
		const auto changed = moved || old_bounds != placement.bounds || old_visible != placement.visible;
		if (!changed) return;

		child->_bounds = placement.bounds;
		child->_visible = placement.visible;

		// A pane has no native expose event. Repaint both its old and new rectangle, so the pixels it vacated are
		// restored and a newly appearing pane is drawn once.
		if (old_visible || placement.visible) invalidate(old_bounds.make_union(placement.bounds), false);
		if (moved || old_extent != child->extent()) child->layout();
		if (old_visible && !placement.visible) child->release_input(false);
	}

	void frame_impl::place_pane(const frame_id holder)
	{
		if (_kind != kind::pane || _parent == holder) return;
		if (_timer_id)
		{
			stop_timer(_timer_id);
			_timer_id = 0;
		}
		_parent = holder;
		start_timer(_timer_id, frame_timer_id, _style.timer);
	}

	void frame_impl::detach_pane()
	{
		if (_destroying) return;
		release_input(true, true);
		_destroying = true;
		if (_timer_id)
		{
			stop_timer(_timer_id);
			_timer_id = 0;
		}
		if (auto* const owner = native_owner())
		{
			if (owner->_caret_owner == id()) owner->_caret_owner = 0;
			if (owner->_hover_frame == id()) owner->_hover_frame = 0;
		}
		_controls->detach();
		if (auto* const holder = parent(); holder && _visible) holder->invalidate(_bounds, false);
		_visible = false;
	}

	void frame_impl::layout_host(const bool minimized)
	{
		// A frame with a window of its own is laid out once the window is there - never in a message the window sends
		// while it is being made - so its host is not laid out before the call making the frame returns.
		if (_destroying || (_kind != kind::pane && !_window)) return;
		auto* const mc = measure_context();
		if (!mc) return;
		host().on_window_layout(*mc, extent(), minimized);
		if (minimized) return;

		std::vector<frame_id> placed;
		for (const auto& placement : _controls->layout())
		{
			apply_frame_placement(placement);
			placed.push_back(placement.frame.get().id());
		}

		// A pane taken out of the tree but kept - put away to be shown again - hides, and lets go of what it held,
		// until a layout finds it again.
		for (const auto pane_id : _placed_panes)
		{
			if (std::ranges::find(placed, pane_id) != placed.end()) continue;
			auto* const pane = find(pane_id);
			if (!pane || pane->_parent != id() || !pane->_visible) continue;
			pane->_visible = false;
			invalidate(pane->_bounds, false);
			pane->release_input(false);
		}
		_placed_panes = std::move(placed);
	}

	void frame_impl::paint_region(render::draw_context& dc, const core::pointi origin, const core::recti visible)
	{
		if (!_visible || _destroying) return;
		const auto area = core::recti(origin, _bounds.extent()).intersection(visible);
		if (area.is_empty()) return;
		_controls->refresh();
		render::scoped_clip clip(dc, area);
		if (!_style.container)
		{
			ui::offset_draw_context child_dc(dc, origin);
			child_dc.frame_has_focus = has_focus();
			child_dc.colors = _style.colors;
			child_dc.clear(core::color(_style.colors.background, 1.0f));
			host().on_window_paint(child_dc);
		}
		for (auto* const child : panes())
			if (!child->_window) child->paint_region(dc, origin + child->_bounds.top_left(), area);
	}

	void frame_impl::paint_native(render::draw_context_device& dc)
	{
		if (_destroying) return;
		_controls->refresh();
		dc.time_now = core::now();
		dc.frame_has_focus = has_focus();
		dc.colors = _style.colors;
		if (_style.layered)
		{
			// Layered surfaces retain transparent pixels around bubbles; clearing them to an opaque
			// background turns the shadow and rounded corners into a rectangle.
			if (_device) _device->set_layer_alpha(_alpha);
			dc.set_layer_alpha(_alpha);
		}
		else
		{
			dc.clear(core::color(_style.colors.background, 1.0f));
		}
		if (!_style.container) host().on_window_paint(dc);
		const auto area = core::recti(0, 0, _extent.cx, _extent.cy);
		for (auto* const child : panes())
			if (!child->_window) child->paint_region(dc, child->_bounds.top_left(), area);
	}

	void frame_impl::stop_timer(const uint32_t id)
	{
		auto* const owner = native_owner();
		if (!owner || !owner->_window || id == 0) return;
		owner->_window->stop_timer(id);
		owner->_timers.erase(id);
	}

	void frame_impl::start_timer(uint32_t& slot, const uint32_t id, const std::chrono::milliseconds interval)
	{
		if (slot) stop_timer(slot);
		slot = 0;
		if (interval <= std::chrono::milliseconds::zero() || id == 0) return;
		auto* const owner = native_owner();
		if (!owner || !owner->_window) return;
		// A pane's timer shares its native owner, so each needs its own id. The window's own frame tick and fade ids
		// stay fixed per native window.
		const auto timer_id = id == frame_timer_id && _kind == kind::pane ? allocate_pane_timer_id() : id;
		slot = timer_id;
		owner->_timers[slot] = this->id();
		owner->_window->start_timer(slot, interval);
	}

	void frame_impl::fire_timer()
	{
		if (_timer_id == 0 || _destroying) return;
		_controls->tick();
		if (_kind != kind::pane) tick_untimed_panes();
		host().send_event(tick_event{});
	}

	// A pane ticks only as often as its style asks, and one that asks for none still holds controls waiting on work
	// they poll for - a dictionary loading, a word added - so the window or dialog holding it ticks them, as it does a
	// popup's. A dialog it holds ticks its own.
	void frame_impl::tick_untimed_panes()
	{
		for (auto* const child : panes())
		{
			if (child->_destroyed || child->_destroying) continue;
			if (child->_timer_id == 0) child->_controls->tick();
			child->tick_untimed_panes();
		}
		for (auto* const popup : owned_windows())
		{
			if (popup->_kind != kind::popup || popup->_destroyed) continue;
			if (popup->_timer_id == 0) popup->_controls->tick();
			popup->tick_untimed_panes();
		}
	}

	void frame_impl::fade_to(const bool visible)
	{
		_alpha_target = visible ? 255 : 0;
		if (visible && _window && !_window->is_visible()) _window->show(true);
		if (!render::animations_enabled())
		{
			if (_fade_timer_id) stop_timer(_fade_timer_id);
			_fade_timer_id = 0;
			_alpha = _alpha_target;
			if (_device) _device->set_layer_alpha(_alpha);
			if (_alpha > 0) invalidate();
			if (_alpha == 0 && _window) _window->show(false);
		}
		else if (_alpha != _alpha_target && !_fade_timer_id)
		{
			start_timer(_fade_timer_id, fade_timer_id, std::chrono::milliseconds{1000 / 30});
		}
	}

	void frame_impl::step_fade()
	{
		if (_alpha != _alpha_target)
		{
			_alpha = ui::gated_fade_alpha_step(_alpha, _alpha_target);
			if (_device) _device->set_layer_alpha(_alpha);
			if (_alpha != 0) invalidate();
		}
		if (_alpha == _alpha_target)
		{
			if (_fade_timer_id) stop_timer(_fade_timer_id);
			_fade_timer_id = 0;
			if (_alpha == 0 && _window) _window->show(false);
		}
	}

	void frame_impl::show_app_menu(const core::recti bounds, const std::vector<ui::command_ptr>& commands)
	{
		if (auto* const application = app()) application->track_menu(*this, bounds, commands);
		else track_menu(bounds, commands);
	}

	void frame_impl::leave_frame(const core::pointi native_loc)
	{
		const auto local = local_from_native(native_loc);
		_controls->pointer_leave();
		const auto was_over = _over_controls;
		_over_controls = false;
		if (!was_over)
			if (auto* const h = live_host()) h->send_event(pointer_leave_event{{.loc = local}});
		set_cursor_direct(_cursor);
	}

	bool frame_impl::wheel_frame(const core::pointi local, const int delta, const platform::wheel_axis axis,
	                             const platform::key_state keys)
	{
		const platform::wheel_event e{.loc = local, .delta = delta, .axis = axis, .keys = keys};
		if (_controls->wheel(e)) return true;
		auto* const h = live_host();
		return h && h->send_event(wheel_event{e});
	}

	void frame_impl::cancel_pointer_capture(const bool destroying)
	{
		auto* const owner = native_owner();
		if (!owner) return;
		auto* const captured = find(owner->_capture_frame);
		auto* const tracked = find(owner->_tracking_frame);
		owner->_tracking_frame = 0;
		owner->_capture_frame = 0;
		owner->_tracking = false;
		if (tracked) tracked->_tracking = false;
		if (owner->_window) owner->_window->capture(false);
		// The control holding the pointer ends what its press began, rather than going on with no button held, unless
		// it is going with this frame.
		if (captured && !(destroying && holds(captured))) captured->_controls->cancel_capture();
		// A host tracking a pointer drag learns capture was lost so it never remains stuck in drag state.
		if (tracked && !(destroying && holds(tracked)))
			if (auto* const h = tracked->live_host()) h->send_event(capture_lost_event{});
		if (captured && captured != tracked && !(destroying && holds(captured)))
			if (auto* const h = captured->live_host()) h->send_event(capture_lost_event{});
	}

	bool frame_impl::initialise_native(const platform::window_options& options)
	{
		auto window = platform::create_window(options, *this);
		if (!window) return false;
		attach_window(std::move(window), options.parent);
		return true;
	}

	void frame_impl::initialise_headless(platform::window_ptr window, std::unique_ptr<render::measure_context> measure)
	{
		_headless_measure = std::move(measure);
		attach_window(std::move(window), nullptr);
	}

	void frame_impl::attach_window(platform::window_ptr window, platform::window* parent)
	{
		_window = std::move(window);
		_extent = _window->client_extent();
		_visible = _window->is_visible();
		_focus_frame = id();
		if (_window->kind() == platform::window_kind::app) update_resize_scale();
		if (!_headless_measure)
		{
			render::device_options device_options;
			device_options.gpu = _style.hardware_accelerated && render::gpu_active() && !_style.layered;
			device_options.layered = _style.layered;
			_device = render::create_window_device(*_window, device_options);
		}
		if (_device)
		{
			if (_window->kind() == platform::window_kind::popup && parent)
				_device->scale_changed(parent->root()->scale());
			if (_style.layered) _device->set_layer_alpha(_alpha);
			_device->resize(_extent, _window->is_minimized());
		}
		if (!_text.empty()) _window->set_title(_text);
		_a11y = {
			.nodes = [this] { return accessibility_nodes(); },
			.focused_id = [this] { return accessibility_focused_id(); },
			.hit_test = [this](const core::pointi p) { return accessibility_hit_test(p); },
			.invoke = [this](const int32_t node) { return accessibility_invoke(node); },
			.set_focus = [this](const int32_t node) { return accessibility_set_focus(node); },
			.set_value = [this](const int32_t node, const std::string_view v)
		{ return accessibility_set_value(node, v); },
			.set_range_value = [this](const int32_t node, const double v)
		{ return accessibility_set_range_value(node, v); },
		};
		_window->set_accessibility_provider(&_a11y);
		const auto interval = is_pane_kind() ? _style.timer
		                                     : std::chrono::milliseconds{1000 / render::default_ticks_per_second};
		start_timer(_timer_id, frame_timer_id, interval);
		// The application's window is laid out as it is made, so the first paint after run shows it is of a
		// laid out tree. A dialog or a popup is laid out once it is placed or asked to be: its host does not
		// hold it until the call making it returns.
		if (_kind == kind::app) layout_host(_window->is_minimized());
	}

	void frame_impl::destroy_owned_windows()
	{
		for (auto* const child : owned_windows()) child->destroy();
	}

	frame_impl::frame_impl(ui::frame_host& host, ui::app& app, const kind k, const ui::frame_style& style,
	                       const frame_id parent) :
		_kind(k), _style(style), _host(std::ref(host)), _app(std::ref(app)), _parent(parent),
		_controls(std::make_unique<ui::input_manager>(*this))
	{
		_alpha = style.layered ? 0 : 255;
		_alpha_target = _alpha;
		impl_registry().emplace(id(), this);
	}

	frame_impl::frame_impl(ui::pane& pane, const ui::frame_style& style) :
		_kind(kind::pane), _style(style), _host(std::ref(pane)), _controls(std::make_unique<ui::input_manager>(*this))
	{
		_focus_frame = id();
		impl_registry().emplace(id(), this);
	}

	void frame_impl::released() noexcept
	{
		if (_kind == kind::pane) detach_pane();
		_destroying = true;
		impl_registry().erase(id());
		frame::released();
	}

	frame_impl::~frame_impl()
	{
		if (_kind == kind::pane) detach_pane();
		_destroying = true;
		impl_registry().erase(id());
		destroy_owned_windows();
		_controls->detach();
		if (_window && !_destroyed)
		{
			_device.reset();
			_window->set_accessibility_provider(nullptr);
			_window->destroy();
		}
		else
		{
			_device.reset();
		}
	}

	platform::window* frame_impl::native_window() const
	{
		return _window.get();
	}

	ui::input_manager* frame_impl::keyboard_controls() const
	{
		return _controls.get();
	}

	frame_impl* frame_impl::find_window(const platform::window* window)
	{
		if (_window.get() == window) return this;
		for (auto* const child : owned_windows())
			if (auto* const found = child->find_window(window)) return found;
		return nullptr;
	}

	frame_impl* frame_impl::dialog_parent(platform::window* owner)
	{
		const auto frames = all_frames();

		if (owner)
		{
			for (auto* const frame : frames)
				if (frame->_kind == kind::app)
					if (auto* const found = frame->find_window(owner)) return found;
		}

		// A menu or a completion list holds the keyboard for a moment; the window it is over is what a dialog is over.
		auto* holder = find(keyboard_frame);
		while (holder && holder->_window && holder->_window->kind() == platform::window_kind::popup)
			holder = holder->parent();
		if (holder && !holder->_destroyed) return holder;

		for (auto i = frames.rbegin(); i != frames.rend(); ++i)
			if ((*i)->_kind == kind::app && !(*i)->_destroyed) return *i;
		return nullptr;
	}

	platform::native_window_handle frame_impl::handle() const
	{
		return _window ? _window->native_handle() : platform::native_window_handle{};
	}

	void frame_impl::destroy()
	{
		// Its host hears the window go and may let go of the frame there, which then lasts until this returns.
		const platform::dispatch_scope dispatching;
		if (_destroyed) return;
		_destroyed = true;
		release_input(true);
		destroy_owned_windows();
		if (_timer_id)
		{
			stop_timer(_timer_id);
			_timer_id = 0;
		}
		if (_fade_timer_id)
		{
			stop_timer(_fade_timer_id);
			_fade_timer_id = 0;
		}
		if (auto* const owner = native_owner())
		{
			if (owner->_caret_owner == id()) owner->_caret_owner = 0;
			if (owner->_hover_frame == id()) owner->_hover_frame = 0;
		}
		_controls->detach();
		if (!_window)
		{
			if (auto* const holder = parent(); holder && _visible) holder->invalidate(_bounds, false);
			_visible = false;
			return;
		}
		_device.reset();
		_window->set_accessibility_provider(nullptr);
		_window->destroy();
	}

	std::vector<platform::a11y_node> frame_impl::accessibility_nodes()
	{
		std::vector<platform::a11y_node> result;
		if (auto* const h = live_host())
		{
			auto own = ui::accessibility_tree::collect(*this, *h);
			result.insert(result.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
		}
		for (auto* const child : panes())
		{
			if (child->_window || !child->is_shown()) continue;
			auto sub = child->accessibility_nodes();
			result.insert(result.end(), std::make_move_iterator(sub.begin()), std::make_move_iterator(sub.end()));
		}
		return result;
	}

	int32_t frame_impl::accessibility_focused_id()
	{
		if (auto* const h = live_host())
			if (const auto found = ui::accessibility_tree::focused_id(*this, *h); found != 0) return found;
		for (auto* const child : panes())
		{
			if (child->_window || !child->is_shown()) continue;
			if (const auto found = child->accessibility_focused_id(); found != 0) return found;
		}
		return 0;
	}

	int32_t frame_impl::accessibility_hit_test(const core::pointi screen_point)
	{
		const auto children = panes();
		for (auto it = children.rbegin(); it != children.rend(); ++it)
		{
			if ((*it)->_window || !(*it)->is_shown()) continue;
			if (const auto found = (*it)->accessibility_hit_test(screen_point); found != 0) return found;
		}
		if (auto* const h = live_host()) return ui::accessibility_tree::hit_test(*this, *h, screen_point);
		return 0;
	}

	bool frame_impl::accessibility_invoke(const int32_t node)
	{
		if (auto* const h = live_host(); h && ui::accessibility_tree::invoke(*this, *h, node)) return true;
		for (auto* const child : panes())
			if (!child->_window && child->is_shown() && child->accessibility_invoke(node)) return true;
		return false;
	}

	bool frame_impl::accessibility_set_focus(const int32_t node)
	{
		if (auto* const h = live_host(); h && ui::accessibility_tree::set_focus(*this, *h, node)) return true;
		for (auto* const child : panes())
			if (!child->_window && child->is_shown() && child->accessibility_set_focus(node)) return true;
		return false;
	}

	bool frame_impl::accessibility_set_value(const int32_t node, const std::string_view value)
	{
		if (auto* const h = live_host(); h && ui::accessibility_tree::set_value(*this, *h, node, value)) return true;
		for (auto* const child : panes())
			if (!child->_window && child->is_shown() && child->accessibility_set_value(node, value)) return true;
		return false;
	}

	bool frame_impl::accessibility_set_range_value(const int32_t node, const double value)
	{
		if (auto* const h = live_host(); h && ui::accessibility_tree::set_range_value(*this, *h, node, value))
			return true;
		for (auto* const child : panes())
			if (!child->_window && child->is_shown() && child->accessibility_set_range_value(node, value)) return true;
		return false;
	}

	void frame_impl::enable(const bool enable_value)
	{
		if (enable_value)
		{
			if (_disable_count > 0) --_disable_count;
		}
		else ++_disable_count;
		if (_window) _window->enable(enable_value);
		else if (!enable_value) release_input(true);
	}

	std::string frame_impl::title() const
	{
		return _window ? _window->title() : _text;
	}

	void frame_impl::title(const std::string_view value)
	{
		_text = value;
		if (_window) _window->set_title(value);
	}

	// The frame itself takes the keyboard, from any of its controls that held it: a window that has it
	// already hears of no change from the platform, so the control lets it go here.
	void frame_impl::focus()
	{
		auto* const owner = native_owner();
		if (!owner || !owner->_window || refuses_keyboard()) return;
		_controls->clear_focus();
		take_keyboard_focus();
	}

	bool frame_impl::is_visible() const
	{
		return is_shown();
	}

	bool frame_impl::has_focus() const
	{
		return owns_focus();
	}

	core::recti frame_impl::window_bounds() const
	{
		if (_window) return _window->bounds();
		const auto* const owner = native_owner();
		if (!owner || !owner->_window) return {};
		const auto origin = owner->_window->client_to_screen(origin_in_native());
		return {origin, extent()};
	}

	void frame_impl::window_bounds(const core::recti bounds, const bool visible)
	{
		if (_window)
		{
			if (_style.layered)
			{
				const auto was_visible = _window->is_visible();
				// Keep a shown layered window shown while it moves. Fading is the only operation
				// that should hide or show it.
				_window->set_bounds(bounds, was_visible);
				_visible = visible;
				if (visible != was_visible || _alpha_target != (visible ? 255 : 0)) fade_to(visible);
			}
			else
			{
				_window->set_bounds(bounds, visible);
				_visible = visible;
			}
			return;
		}
		const auto old = _bounds;
		const auto old_visible = _visible;
		_bounds = bounds;
		_visible = visible;
		if (auto* const holder = parent())
			if (old != bounds || old_visible != visible) holder->invalidate(old.make_union(bounds), false);
		if (old.extent() != bounds.extent()) layout();
		if (old_visible && !visible) release_input(false);
	}

	void frame_impl::show(const bool show_value)
	{
		if (_window && _style.layered) fade_to(show_value);
		else if (_window) _window->show(show_value);
		else
		{
			const auto was_visible = _visible;
			_visible = show_value;
			if (show_value) invalidate();
			else if (was_visible) release_input(false);
		}
	}

	void frame_impl::options_changed()
	{
		update_resize_scale();
		_controls->scale_changed();
		layout();
		invalidate();
	}

	void frame_impl::invalidate(const core::recti bounds, const bool)
	{
		if (_window)
		{
			_window->invalidate(bounds);
			return;
		}
		auto* const owner = native_owner();
		if (!owner || !owner->_window) return;
		const auto area = bounds.is_empty() ? core::recti(origin_in_native(), extent())
		                                    : bounds.offset(origin_in_native());
		owner->_window->invalidate(area);
	}

	void frame_impl::layout()
	{
		layout_host(_minimized || (_window && _window->is_minimized()));
	}

	void frame_impl::redraw(const core::recti bounds)
	{
		auto* const owner = native_owner();
		if (!owner || !owner->_window) return;

		// A pane composed into its owner's surface redraws its own region of it, never the whole window.
		const auto origin = origin_in_native();
		const auto changed = bounds.is_empty() ? (owner == this ? core::recti{} : core::recti(origin, extent()))
		                                       : bounds.offset(origin);
		// With no device to present the scene again - a headless window's - the region is invalid instead.
		if (owner->_device) owner->_device->redraw(changed);
		else owner->_window->invalidate(changed);
	}

	void frame_impl::redraw_now()
	{
		invalidate();
		if (auto* const owner = native_owner(); owner && owner->_window) owner->_window->update_now();
	}

	void frame_impl::scroll(const int dx, const int dy, const core::recti bounds)
	{
		if (_window) _window->scroll(dx, dy, bounds);
		else if (auto* const owner = native_owner(); owner && owner->_window)
			owner->_window->scroll(dx, dy, bounds.offset(origin_in_native()));
	}

	void frame_impl::track_menu(const core::recti bounds, const std::vector<ui::command_ptr>& buttons)
	{
		if (is_pane_kind())
			if (auto* const holder = parent())
			{
				holder->track_menu(bounds, buttons);
				return;
			}
		ui::track_drawn_menu(*this, bounds, window_bounds(), buttons);
	}

	void frame_impl::menu_title_hovered()
	{
		if (open_menu) open_menu->cancel();
	}

	void frame_impl::close(const bool cancel)
	{
		const platform::dispatch_scope dispatching;
		if (_kind == kind::app)
		{
			if (auto* const application = app(); application && application->can_exit())
			{
				// Signal shutdown before destroying the native window, so its destruction callbacks
				// observe the same closing state as the old platform frame.
				platform::quit();
				if (_window) _window->destroy();
			}
		}
		else if (is_pane_kind()) destroy();
		else
		{
			_modal_result = cancel ? ui::close_result::cancel : ui::close_result::ok;
			_close_signalled = true;
		}
	}

	bool frame_impl::is_enabled() const
	{
		return is_enabled_here() && (!_window || _window->is_enabled());
	}

	bool frame_impl::is_maximized() const
	{
		return _window && _window->is_maximized();
	}

	bool frame_impl::is_minimized() const
	{
		return _window && _window->is_minimized();
	}

	bool frame_impl::is_occluded() const
	{
		const auto* const owner = native_owner();
		return !owner || !owner->_window || !is_shown() || owner->_window->is_occluded();
	}

	void frame_impl::set_cursor(const platform::cursor cursor)
	{
		if (_updating_control_cursor)
		{
			if (auto* const owner = native_owner(); owner && owner->_window) owner->_window->set_cursor(cursor);
			return;
		}
		set_cursor_direct(cursor);
	}

	void frame_impl::reset_graphics()
	{
		_controls->scale_changed();
		for (auto* const child : panes()) child->reset_graphics();
		for (auto* const child : owned_windows()) child->reset_graphics();
		layout();
		invalidate();
	}

	core::pointi frame_impl::cursor_location()
	{
		auto* const owner = native_owner();
		return owner && owner->_window ? local_from_native(owner->_window->cursor_location()) : core::pointi{-1, -1};
	}

	double frame_impl::scale_factor() const
	{
		if (_window && _window->kind() == platform::window_kind::popup)
			if (const auto* const holder = parent()) return holder->scale_factor();
		const auto* const owner = native_owner();
		if (!owner || !owner->_window) return 1.0;
		return owner->_window->scale();
	}

	void frame_impl::sys_command(const platform::sys_command_type command)
	{
		if (auto* const owner = native_owner(); owner && owner->_window) owner->_window->sys_command(command);
	}

	void frame_impl::full_screen(const bool full)
	{
		if (auto* const owner = native_owner(); owner && owner->_window) owner->_window->full_screen(full);
	}

	platform::titlebar_insets frame_impl::native_titlebar_insets() const
	{
		const auto* const owner = native_owner();
		return owner && owner->_window ? owner->_window->native_titlebar_insets() : platform::titlebar_insets{};
	}

	void frame_impl::focus_first()
	{
		_controls->focus_first();
	}

	ui::control* frame_impl::focused_control() const
	{
		return _controls->has_keyboard_focus() ? _controls->focused() : nullptr;
	}

	ui::close_result frame_impl::wait_for_close(const std::chrono::milliseconds timeout)
	{
		_close_signalled = false;
		const auto reached = platform::run_modal_loop([this] { return _close_signalled; }, nullptr, timeout);
		return reached ? _modal_result : ui::close_result::cancel;
	}

	bool frame_impl::is_canceled() const
	{
		return _modal_result == ui::close_result::cancel;
	}

	void frame_impl::position(const core::recti bounds)
	{
		window_bounds(bounds, true);
	}

	void frame_impl::save_placement(platform::setting_file_ptr& store)
	{
		if (_window && store) _window->save_placement(store, platform::placement_setting_name());
	}

	bool frame_impl::on_event(const platform::window_event& event)
	{
		return platform::dispatch_window_event(event, [this](const platform::window_created_event& e)
		{ created(e.win()); }, [this](const platform::window_destroyed_event&)
		{ destroyed(); }, [this](const platform::window_size_event& e) { size_changed(e.client, e.minimized); },
		                                       [this](const platform::window_paint_event& e)
		{ paint(e.damage); }, [this](const platform::window_scale_event& e) { scale_changed(e.scale); },
		                                       [this](const platform::window_pointer_event& e)
		{
			switch (e.action)
			{
			case platform::pointer_action::move: pointer_move(e.loc, e.keys); break;
			case platform::pointer_action::leave: pointer_leave(); break;
			case platform::pointer_action::down: pointer_down(e.button, e.loc, e.keys); break;
			case platform::pointer_action::up: pointer_up(e.button, e.loc, e.keys); break;
			case platform::pointer_action::double_click: double_click(e.button, e.loc, e.keys); break;
			}
		}, [this](const platform::window_wheel_event& e) { return wheel(e.loc, e.delta, e.axis, e.keys); },
		                                       [this](const platform::gesture_event& e) -> bool
		{
			return std::visit(core::overloaded{
								  [this](const platform::pinch_gesture& g) { return pinch(g.loc, g.delta, g.begins); },
								  [this](const platform::pan_gesture& g)
			{
				if (g.phase == platform::gesture_phase::begin) pan_start(g.start);
				else if (g.phase == platform::gesture_phase::end) pan_end(g.start, g.current);
				else pan(g.start, g.current);
				return true;
			},
								  [this](const platform::double_tap_gesture& g) { return touch_double_tap(g.loc); },
							  },
			                  e.detail);
		}, [this](const platform::window_key_down_event& e) { return key_down(e.key, e.keys, e.system); },
		                                       [this](const platform::window_key_up_event& e)
		{ return key_up(e.key, e.keys, e.system); }, [this](const platform::window_text_event& e) { text(e.utf8); },
		                                       [this](const platform::window_text_editing_event& e)
		{ text_editing(e.utf8, e.start, e.length); }, [this](const platform::window_focus_event& e)
		{ focus_changed(e.has_focus); }, [this](const platform::window_activated_event& e) { activated(e.active); },
		                                       [this](const platform::window_close_event&) { close_requested(); },
		                                       [this](const platform::window_context_menu_event& e)
		{ context_menu(e.screen, e.from_keyboard); }, [this](const platform::window_cancel_mode_event&)
		{ cancel_mode(); }, [this](const platform::window_timer_event& e)
		{ timer(e.id); }, [this](const platform::window_caption_button_event& e) { caption_button(e.action, e.loc); },
		                                       [this](const platform::window_drag_leave_event&)
		{ drag_leave(); }, [this](const platform::window_system_event& e) { system_event(e.event); });
	}

	void frame_impl::created(platform::window&)
	{
	}

	void frame_impl::destroyed()
	{
		_destroyed = true;
		if (_timer_id)
		{
			stop_timer(_timer_id);
			_timer_id = 0;
		}
		if (_fade_timer_id)
		{
			stop_timer(_fade_timer_id);
			_fade_timer_id = 0;
		}
		_controls->detach();
		_visible = false;
		// Destroyed by its owner, the window goes with the frame, which tells its host nothing more.
		if (_destroying) return;
		host().send_event(destroy_event{});
		_device.reset();
		_window.reset();
	}

	void frame_impl::size_changed(const core::sizei client, const bool minimized)
	{
		_extent = client;
		_minimized = minimized;
		if (_device) _device->resize(client, minimized);
		layout_host(minimized);
	}

	void frame_impl::paint(const core::recti damage)
	{
		if (!_device || _destroyed || _destroying) return;
		_device->paint(damage, [this](render::draw_context_device& dc) { paint_native(dc); });
	}

	void frame_impl::scale_changed(const double scale)
	{
		// Popups share the scale of their owner, even when the native popup receives its own
		// monitor-DPI notification. This keeps menus and bubbles measured as their owner draws them.
		update_resize_scale();
		auto effective_scale = scale;
		if (_window && _window->kind() == platform::window_kind::popup)
			if (const auto* const holder = parent()) effective_scale = holder->scale_factor();
		if (_device) _device->scale_changed(effective_scale);
		sync_popup_scale();
		_controls->scale_changed();
		if (auto* const h = live_host()) h->send_event(dpi_changed_event{});
		for (auto* const child : panes()) child->scale_changed(effective_scale);
		// A dialog's window gets its own DPI notification for the monitor it is on.
		for (auto* const child : owned_windows())
			if (child->_kind != kind::dialog) child->scale_changed(effective_scale);
		layout();
	}

}

using ui::frame_detail::frame_impl;
using ui::frame_detail::keyboard_frame;

namespace
{
	ui::window_frame_ptr make_app_frame(ui::app& app, const platform::setting_file_ptr& store, ui::frame_host& host,
	                                    const ui::frame_style& style)
	{
		const auto use_gpu = app.wants_gpu() && !platform::crash_guard_suppressed(platform::crash_guard::gpu_render);
		if (!render::startup(use_gpu))
		{
			platform::show_startup_failure(platform::text().error_graphics_init);
			return nullptr;
		}
		auto app_style = style;
		if (app_style.container && app.wants_gpu()) app_style.hardware_accelerated = true;
		auto result = std::make_unique<frame_impl>(host, app, frame_impl::kind::app, app_style);
		platform::app_window_spec spec;
		spec.can_focus = !app_style.no_focus;
		spec.accepts_drops = app_style.can_drop;
		spec.drawn_caption = app_style.drawn_caption;
		spec.minimum_client = app_style.minimum_client;
		spec.resizable = app_style.resizable;
		spec.resize_scale = static_cast<double>(render::base_font_size()) /
		                    static_cast<double>(render::default_font_size);
		platform::window_options options;
		options.visible = false;
		options.client_size = app_style.client_size;
		options.offscreen = app_style.offscreen;
		options.background = app_style.colors.background;
		options.title = core::app_name();
		if (const auto placement = platform::read_placement(store, platform::placement_setting_name()))
		{
			options.bounds = placement->bounds;
			spec.maximized = placement->maximized;
		}
		options.spec = spec;
		if (!result->initialise_native(options)) return nullptr;
		result->title(core::app_name());

		// The platform asks for these where the system's own file pickers, form dialog or message boxes are missing or
		// foreign; where it has its own, it never does.
		static std::once_flag dialogs_installed;
		std::call_once(dialogs_installed, []
		{
			const auto parent_of = [](platform::window* owner) -> ui::frame*
			{
				return frame_impl::dialog_parent(owner);
			};
			ui::install_file_pickers(parent_of);
			ui::install_modal_dialog(parent_of);
			ui::install_message_boxes(parent_of);
		});
		return result;
	}
}

ui::window_frame_ptr ui::create_app_frame(app& app, const platform::setting_file_ptr& store, frame_host& host,
                                          const frame_style& style)
{
	return make_app_frame(app, store, host, style);
}

ui::focus_snapshot ui::save_focus()
{
	ui::focus_snapshot result;
	if (auto* const frame = ui::frame_detail::find(keyboard_frame))
	{
		result.window = frame->id();
		if (const auto* const control = frame->focused_control()) result.focused = control->id();
	}
	return result;
}

void ui::restore_focus(const ui::focus_snapshot& snapshot)
{
	auto* const frame = ui::frame_detail::find(snapshot.window);
	if (!frame) return;
	if (snapshot.focused != 0)
		if (auto* const controls = frame->keyboard_controls())
			if (auto* const control = controls->find_control(snapshot.focused))
			{
				control->focus();
				return;
			}
	frame->focus();
}

namespace
{
	// Input sent from outside is an event of its own, as real input is: what it deletes lasts until it returns.
	template <class Deliver> bool deliver_to(ui::frame& frame, const Deliver& deliver)
	{
		const platform::dispatch_scope dispatching;
		auto* const f = ui::frame_detail::find(frame.id());
		return f && deliver(*f);
	}
}

bool ui::send_pointer(frame& frame, const platform::pointer_action action, const platform::pointer_button button,
                      const core::pointi loc, const platform::key_state keys)
{
	return deliver_to(frame, [&](frame_impl& f) { return f.deliver_pointer(action, button, loc, keys); });
}

bool ui::send_wheel(frame& frame, const core::pointi loc, const int delta, const platform::key_state keys)
{
	return deliver_to(frame, [&](frame_impl& f) { return f.deliver_wheel(loc, delta, keys); });
}

bool ui::send_context_menu(frame& frame, const core::pointi loc)
{
	return deliver_to(frame, [&](frame_impl& f) { return f.deliver_context_menu(loc); });
}

bool ui::send_key(frame& frame, const platform::key key, const platform::key_state keys)
{
	return deliver_to(frame, [&](frame_impl& f) { return f.deliver_key(key, keys); });
}

bool ui::send_key_down(frame& frame, const platform::key key, const platform::key_state keys)
{
	return deliver_to(frame, [&](frame_impl& f) { return f.deliver_key_down(key, keys); });
}

bool ui::send_key_up(frame& frame, const platform::key key, const platform::key_state keys)
{
	return deliver_to(frame, [&](frame_impl& f) { return f.deliver_key_up(key, keys); });
}

bool ui::send_text(frame& frame, const std::string_view utf8)
{
	return deliver_to(frame, [&](frame_impl& f) { return f.deliver_text(utf8); });
}

bool ui::send_text_editing(frame& frame, const std::string_view utf8, const int start, const int length)
{
	return deliver_to(frame, [&](frame_impl& f) { return f.deliver_text_editing(utf8, start, length); });
}

bool ui::post_key(frame& frame, const platform::key key, const bool down, const bool repeat)
{
	auto* const f = frame_detail::find(frame.id());
	return f && f->post_key(key, down, repeat);
}

bool ui::post_pointer(frame& frame, const platform::pointer_action action, const platform::pointer_button button,
                      const core::pointi loc)
{
	auto* const f = frame_detail::find(frame.id());
	return f && f->post_pointer(action, button, loc);
}

bool ui::post_focus(frame& frame, const bool focused)
{
	auto* const f = frame_detail::find(frame.id());
	return f && f->post_focus(focused);
}

bool ui::is_hidden_from_desktop(frame& frame)
{
	auto* const f = frame_detail::find(frame.id());
	return f && f->hidden_from_desktop();
}

platform::window* ui::native_window(frame& frame)
{
	auto* const f = frame_detail::find(frame.id());
	return f ? f->owner_window() : nullptr;
}

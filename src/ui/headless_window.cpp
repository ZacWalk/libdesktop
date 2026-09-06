// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The headless window a test makes for what an application composes: the frame layer's own application
// window over a stand-in for the platform's, which records what it is asked and hands its input straight back.

#include "frame_internal.h"

#include "libdesktop/ui/test_support.h"

#include <stdexcept>

namespace
{
	// The platform's window as far as the frame layer asks it: what it is told is kept in its record, and what would
	// come back from the system - the keyboard arriving, a new size, input queued on it - comes back at once.
	class headless_window final : public platform::window
	{
	public:
		// events is the frame the window is made for, which owns it.
		headless_window(platform::window_events& events, const core::sizei extent) :
			platform::window(platform::window_backend::headless), _events(events)
		{
			_record.bounds = core::recti(extent);
			_record.visible = true;
		}

		ui::test::headless_record& kept() { return _record; }

		platform::native_window_handle native_handle() const override { return {}; }
		platform::window_kind kind() const override { return platform::window_kind::app; }

		void destroy() override
		{
			// The frame lets go of the window as it hears it go, which then lasts until this returns.
			const platform::dispatch_scope dispatching;
			if (_record.destroyed) return;
			_record.destroyed = true;
			_record.visible = false;
			_events.on_event(platform::window_destroyed_event{});
		}

		core::recti bounds() const override { return _record.bounds; }

		void set_bounds(const core::recti bounds, const bool visible) override
		{
			const platform::dispatch_scope dispatching;
			const auto resized = bounds.extent() != _record.bounds.extent();
			_record.bounds = bounds;
			_record.visible = visible;
			if (resized) _events.on_event(platform::window_size_event{bounds.extent(), false});
		}

		core::sizei client_extent() const override { return _record.bounds.extent(); }
		void show(const bool show) override { _record.visible = show; }
		bool is_visible() const override { return _record.visible; }
		void enable(const bool enable) override { _record.enabled = enable; }
		bool is_enabled() const override { return _record.enabled; }
		void set_title(const std::string_view text) override { _record.title = text; }
		std::string title() const override { return _record.title; }

		void focus() override
		{
			if (!_record.focused) post_focus(true);
		}

		bool has_focus() const override { return _record.focused; }
		void capture(const bool capture) override { _record.captured = capture; }
		void set_cursor(const platform::cursor c) override { _record.cursor = c; }
		core::pointi cursor_location() const override { return _record.pointer; }
		core::pointi client_to_screen(const core::pointi p) const override { return p + _record.bounds.top_left(); }
		core::pointi screen_to_client(const core::pointi p) const override { return p - _record.bounds.top_left(); }
		double scale() const override { return 1.0; }
		void set_resize_scale(double) override {}

		void invalidate(const core::recti bounds) override
		{
			_record.invalidated.push_back(bounds.is_empty() ? core::recti(_record.bounds.extent()) : bounds);
		}

		void update_now() override {}
		void scroll(int, int, const core::recti bounds) override { invalidate(bounds); }

		void start_timer(const uint32_t id, const std::chrono::milliseconds interval) override
		{
			if (interval.count() <= 0) _record.timers.erase(id);
			else _record.timers[id] = interval;
		}

		void stop_timer(const uint32_t id) override { _record.timers.erase(id); }

		bool is_minimized() const override { return false; }
		bool is_maximized() const override { return false; }
		bool is_occluded() const override { return false; }
		bool is_hidden_from_desktop() const override { return true; }
		platform::window_placement placement() const override { return {_record.bounds, false}; }
		void sys_command(const platform::sys_command_type command) override { _record.commands.push_back(command); }
		void full_screen(const bool full) override { _record.full_screen = full; }
		bool is_full_screen() const override { return _record.full_screen; }

		void set_text_input(const bool active, const core::recti caret) override
		{
			_record.text_input = active;
			_record.caret = caret;
		}

		void set_dark_caption(bool) override {}

		// What a system would queue arrives at once, as its event loop would hand it over, with the modifiers held.
		bool post_key(const platform::key key, const bool down, const bool repeat) override
		{
			const platform::dispatch_scope dispatching;
			if (key == platform::key::control) _keys.control = down;
			else if (key == platform::key::shift) _keys.shift = down;
			else if (key == platform::key::alt) _keys.alt = down;
			else if (key == platform::key::left_meta || key == platform::key::right_meta) _keys.meta = down;

			auto keys = _keys;
			keys.repeat = repeat;
			if (down) _events.on_event(platform::window_key_down_event{key, keys, false});
			else _events.on_event(platform::window_key_up_event{key, keys, false});
			return true;
		}

		bool post_pointer(const platform::pointer_action action, const platform::pointer_button button,
		                  const core::pointi loc) override
		{
			const platform::dispatch_scope dispatching;
			_record.pointer = loc;
			_events.on_event(platform::window_pointer_event{action, button, loc, _keys});
			return true;
		}

		bool post_focus(const bool focused) override
		{
			const platform::dispatch_scope dispatching;
			_record.focused = focused;
			_events.on_event(platform::window_focus_event{focused});
			return true;
		}

		void save_placement(const platform::setting_file_ptr&, std::string_view) override {}

		void fire_timers()
		{
			const platform::dispatch_scope dispatching;
			std::vector<uint32_t> running;
			running.reserve(_record.timers.size());
			for (const auto& timer : _record.timers) running.push_back(timer.first);
			// A tick may stop a timer that has yet to tick, or destroy the window: what is gone by then is passed over.
			for (const auto id : running)
				if (!_record.destroyed && _record.timers.contains(id))
					_events.on_event(platform::window_timer_event{id});
		}

	private:
		platform::window_events& _events;
		ui::test::headless_record _record;
		platform::key_state _keys;
	};

	headless_window& headless(ui::frame& frame)
	{
		auto* const native = ui::native_window(frame);
		auto* const result = native && native->backend() == platform::window_backend::headless
		                         ? static_cast<headless_window*>(native)
		                         : nullptr;
		if (!result) throw std::invalid_argument("The frame is not in a headless window.");
		return *result;
	}
}

ui::window_frame_ptr ui::test::make_headless_window(app& application, frame_host& host, const core::sizei extent,
                                                    const frame_style& style)
{
	using frame_detail::frame_impl;
	auto result = std::make_unique<frame_impl>(host, application, frame_impl::kind::app, style);
	result->initialise_headless(std::make_unique<headless_window>(*result, extent),
	                            std::make_unique<fake_measure_context>());
	return result;
}

ui::test::headless_record& ui::test::record(frame& frame)
{
	return headless(frame).kept();
}

void ui::test::fire_timers(frame& frame)
{
	headless(frame).fire_timers();
}

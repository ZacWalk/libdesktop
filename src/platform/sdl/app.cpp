// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's lifetime and event pump over SDL. It deliberately knows only the
// platform::app and platform::window contracts; a UI frame is just a window_events implementation.

#include "window_internal.h"
#include "libdesktop/platform/posix.h"
#include "audio_internal.h"
#include "../posix/system.h"
#include "../agent.h"
#include "../crash_internal.h"
#include "../tasks_internal.h"
#include "../threads_internal.h"

namespace platform::detail
{
	void set_task_shutdown_bounded(bool bounded);
}

#include <SDL3/SDL.h>

#include <cerrno>
#include <clocale>
#include <cstdio>
#include <deque>
#include <condition_variable>
#include <future>
#include <mutex>

namespace
{
	constexpr uint32_t no_event = UINT32_MAX;

	std::map<SDL_WindowID, platform::sdl_detail::sdl_window*> window_map;
	// The application run() is running, for as long as it runs.
	platform::app* active_app = nullptr;
	std::atomic_bool idle_pending = false;
	std::atomic_bool running = false;
	std::atomic_bool quit_requested = false;
	// What run returns when its loop ends, or when init declines to start: the code quit was given.
	int quit_code = 0;
	uint32_t event_idle = no_event;
	uint32_t event_folder = no_event;
	uint32_t event_ui = no_event;
	int frame_delay = 0;
	// Set once the application chooses a delay, so the loop's default never overrides that choice.
	bool frame_delay_chosen = false;
	uint64_t frame_due = UINT64_MAX;
	// The frames asked for, and when they are due: the display's next refresh after the first was asked for.
	std::vector<core::move_only_function<void()>> frame_requests;
	uint64_t frame_request_due = UINT64_MAX;
	uint64_t lock_check_due = UINT64_MAX;
	std::mutex ui_task_mutex;
	std::unordered_set<platform::key> event_keys;
	thread_local bool handling_key_event = false;
	std::condition_variable ui_task_ready;
	std::deque<core::move_only_function<void()>> ui_tasks;
	std::atomic_bool ui_accepting = true;
	std::vector<core::move_only_function<void()>> shutdown_hooks;
	constexpr uint32_t lock_check_period_ms = 1000;
	constexpr int default_frame_delay_ms = 200;
	// Whether the session was locked when the loop last asked, which it does each second: SDL hears nothing of the
	// session's lock.
	bool screen_was_locked = false;
	// Finder "Open With" / Dock drops arriving with windowID == 0 before init() completes, or accumulated during a
	// live windowless drop sequence until SDL_EVENT_DROP_COMPLETE.
	std::vector<std::string> pending_app_drops;
	std::vector<std::string> live_app_drops;
	thread_local bool in_live_resize_watch = false;

	void dispatch_app_open_files(std::vector<std::string> files)
	{
		if (files.empty()) return;

		std::vector<core::file_path> paths;
		paths.reserve(files.size());
		for (const auto& file : files)
		{
			if (!file.empty()) paths.emplace_back(file);
		}
		if (active_app && !paths.empty() && active_app->open_files(paths)) return;

		platform::sdl_detail::sdl_window* target = nullptr;
		for (auto* const candidate : platform::sdl_detail::windows())
		{
			if (candidate->kind() == platform::window_kind::app)
			{
				target = candidate;
				break;
			}
		}
		if (!target) return;

		SDL_Event begin{};
		begin.type = SDL_EVENT_DROP_BEGIN;
		begin.drop.windowID = target->id();
		target->dispatch(begin);
		for (const auto& file : files)
		{
			SDL_Event item{};
			item.type = SDL_EVENT_DROP_FILE;
			item.drop.windowID = target->id();
			item.drop.data = file.c_str();
			target->dispatch(item);
		}
		SDL_Event end{};
		end.type = SDL_EVENT_DROP_COMPLETE;
		end.drop.windowID = target->id();
		target->dispatch(end);
	}

	// On macOS, dragging a window edge enters a modal AppKit tracking loop inside SDL_WaitEventTimeout/SDL_PollEvent
	// so pump() does not return until the drag ends. Watching expose/resize events repaints smoothly during the drag.
	bool SDLCALL live_resize_event_watch(void*, SDL_Event* const event)
	{
		if (!event || !running || in_live_resize_watch || !platform::is_ui_thread()) return true;
		if (event->type != SDL_EVENT_WINDOW_EXPOSED && event->type != SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED &&
		    event->type != SDL_EVENT_WINDOW_METAL_VIEW_RESIZED)
			return true;

		auto* const window = platform::sdl_detail::window_for(event->window.windowID);
		if (!window || !window->is_visible() || window->is_hidden_from_desktop()) return true;

		in_live_resize_watch = true;
		const core::scope_exit reset_guard([] { in_live_resize_watch = false; });
		const platform::dispatch_scope dispatching;
		if (event->type != SDL_EVENT_WINDOW_EXPOSED) window->dispatch(*event);
		else window->invalidate({});
		window->update_now();
		return true;
	}

	void deliver_pending_app_drops()
	{
		if (pending_app_drops.empty()) return;
		dispatch_app_open_files(std::exchange(pending_app_drops, {}));
	}

	void apply_frame_delay(const int milliseconds)
	{
		const auto delay = std::max(0, milliseconds);
		if (delay == frame_delay) return;
		frame_delay = delay;
		frame_due = frame_delay == 0 ? UINT64_MAX : SDL_GetTicks() + static_cast<uint64_t>(frame_delay);
	}

	platform::sys::folder_watcher watcher;

	std::string command_line_of(const int argc, char* argv[])
	{
		std::string result;
		for (auto i = 1; i < argc; ++i)
		{
			const std::string_view argument(argv[i] ? argv[i] : "");
			if (!result.empty()) result += ' ';
			if (argument.find_first_of(" \t") != std::string_view::npos)
			{
				result += '"';
				result += argument;
				result += '"';
			}
			else
			{
				result += argument;
			}
		}
		return result;
	}

	void reset_events()
	{
		event_idle = event_folder = event_ui = no_event;
		idle_pending = false;
		lock_check_due = UINT64_MAX;
		frame_requests.clear();
		frame_request_due = UINT64_MAX;
		{
			std::lock_guard lock(ui_task_mutex);
			ui_tasks.clear();
		}
		ui_task_ready.notify_all();
	}

	void wake_with_idle_event()
	{
		if (event_idle == no_event) return;
		SDL_Event event{};
		event.type = static_cast<SDL_EventType>(event_idle);
		SDL_PushEvent(&event);
	}

	void wake_with_ui_event()
	{
		if (event_ui == no_event) return;
		SDL_Event event{};
		event.type = static_cast<SDL_EventType>(event_ui);
		SDL_PushEvent(&event);
	}

	// The tasks queued when this begins, taken one at a time from the shared queue: a thread that posts as fast as they
	// run cannot hold the caller here, and a nested loop a task runs still takes the rest in turn.
	void run_ui_tasks()
	{
		size_t queued = 0;
		{
			std::lock_guard lock(ui_task_mutex);
			queued = ui_tasks.size();
		}
		while (queued-- > 0)
		{
			core::move_only_function<void()> task;
			{
				std::lock_guard lock(ui_task_mutex);
				if (ui_tasks.empty()) return;
				task = std::move(ui_tasks.front());
				ui_tasks.pop_front();
			}
			if (task)
			{
				const platform::dispatch_scope dispatching;
				task();
			}
		}
	}

	void request_quit()
	{
		quit_requested = true;
		platform::detail::set_closing(true);
		platform::detail::event_exit.set();
		platform::detail::process_closing();
		wake_with_idle_event();
	}

	void fire_frame_tick(const uint64_t now)
	{
		if (frame_delay <= 0 || frame_due > now) return;
		const auto period = frame_delay;
		frame_due = std::max(frame_due + static_cast<uint64_t>(period), now + 1);
		if (active_app) active_app->frame_tick();
		if (frame_delay != period && frame_delay <= 0) frame_due = UINT64_MAX;
	}

	void fire_frame_requests(const uint64_t now)
	{
		if (frame_requests.empty() || frame_request_due > now) return;
		frame_request_due = UINT64_MAX;
		auto requests = std::exchange(frame_requests, {});
		for (auto& frame : requests)
			if (frame) frame();
	}

	void fire_lock_check(const uint64_t now)
	{
		if (lock_check_due > now) return;
		lock_check_due = std::max(lock_check_due + lock_check_period_ms, now + 1);

		const auto locked = platform::is_screen_locked();
		if (locked == screen_was_locked) return;
		screen_was_locked = locked;
		if (active_app)
			active_app->system_event(locked ? platform::os_event_type::screen_locked
			                                : platform::os_event_type::screen_unlocked);
	}

	uint64_t next_due()
	{
		uint64_t result = frame_delay > 0 ? frame_due : UINT64_MAX;
		if (!frame_requests.empty()) result = std::min(result, frame_request_due);
		result = std::min(result, lock_check_due);
		for (auto* const window : platform::sdl_detail::windows()) result = std::min(result, window->next_timer_due());
		return result;
	}

	void paint_dirty_windows()
	{
		for (auto* const window : platform::sdl_detail::windows())
		{
			if (!window->dirty()) continue;
			const auto id = window->id();
			if (platform::sdl_detail::window_for(id) == window) window->update_now();
		}
	}

	void fire_window_timers(const uint64_t now)
	{
		for (auto* const window : platform::sdl_detail::windows())
		{
			const auto id = window->id();
			if (platform::sdl_detail::window_for(id) == window) window->fire_timers(now);
		}
	}

	bool modal_event(const SDL_Event& event, platform::modal_filter* filter)
	{
		if (!filter) return false;
		switch (event.type)
		{
		case SDL_EVENT_KEY_DOWN:
		{
			const auto key = platform::sdl_detail::key_from_sdl(event.key.key);
			if (key != platform::key::none && filter->key_down)
				filter->key_down(key, platform::sdl_detail::key_state_from_sdl(event.key.mod));
			return true;
		}
		case SDL_EVENT_KEY_UP:
		{
			const auto key = platform::sdl_detail::key_from_sdl(event.key.key);
			if (key != platform::key::none && filter->key_up)
				filter->key_up(key, platform::sdl_detail::key_state_from_sdl(event.key.mod));
			return true;
		}
		case SDL_EVENT_TEXT_INPUT:
		case SDL_EVENT_TEXT_EDITING:
		case SDL_EVENT_TEXT_EDITING_CANDIDATES: return true;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		{
			if (auto* const target = platform::sdl_detail::window_for(event.button.windowID))
			{
				const auto loc = target->event_location(event.button.x, event.button.y);
				return filter->pointer_down && filter->pointer_down(*target, target->client_to_screen(loc));
			}
			// A click on a foreign window is outside the menu just as a click on an owned non-popup is.
			if (filter->activation_lost) filter->activation_lost();
			return true;
		}
		case SDL_EVENT_WINDOW_FOCUS_LOST:
			// Focus moving between a menu and one of its popup windows is not activation loss.
			// The old nested menu loop cancelled only when the application itself lost focus.
			if (!SDL_GetKeyboardFocus() && filter->activation_lost) filter->activation_lost();
			return true;
		case SDL_EVENT_WINDOW_FOCUS_GAINED:
			// Popup-menu focus is consumed by the nested menu loop; it must not activate the
			// application's frame underneath it.
			if (const auto* const target = platform::sdl_detail::window_for(event.window.windowID))
				return target->kind() == platform::window_kind::popup;
			return false;
		case SDL_EVENT_WINDOW_HIDDEN:
			// A compositor can hide a popup before its outside click reaches us. Treat that as menu
			// cancellation, but still let the window update its visible state.
			if (const auto* const target = platform::sdl_detail::window_for(event.window.windowID);
			    target && target->kind() == platform::window_kind::popup)
				if (filter->activation_lost) filter->activation_lost();
			return false;
		default: return false;
		}
	}

	SDL_Keycode sdl_keycode_for(const platform::key code)
	{
		using enum platform::key;
		// A letter's keycode is the one its key types unshifted, as SDL reports it in a key event.
		if (platform::is_letter(code))
			return static_cast<SDL_Keycode>(SDLK_A + (std::to_underlying(code) - std::to_underlying(a)));
		if (platform::is_digit(code))
			return static_cast<SDL_Keycode>(SDLK_0 + (std::to_underlying(code) - std::to_underlying(d0)));
		if (code >= f1 && code <= f12)
			return static_cast<SDL_Keycode>(SDLK_F1 + (std::to_underlying(code) - std::to_underlying(f1)));
		if (code >= f13 && code <= f24)
			return static_cast<SDL_Keycode>(SDLK_F13 + (std::to_underlying(code) - std::to_underlying(f13)));
		if (code == numpad0) return SDLK_KP_0;
		if (code >= numpad1 && code <= numpad9)
			return static_cast<SDL_Keycode>(SDLK_KP_1 + (std::to_underlying(code) - std::to_underlying(numpad1)));
		switch (code)
		{
		case backspace: return SDLK_BACKSPACE;
		case tab: return SDLK_TAB;
		case enter: return SDLK_RETURN;
		case pause: return SDLK_PAUSE;
		case caps_lock: return SDLK_CAPSLOCK;
		case escape: return SDLK_ESCAPE;
		case space: return SDLK_SPACE;
		case page_up: return SDLK_PAGEUP;
		case page_down: return SDLK_PAGEDOWN;
		case end: return SDLK_END;
		case home: return SDLK_HOME;
		case left: return SDLK_LEFT;
		case up: return SDLK_UP;
		case right: return SDLK_RIGHT;
		case down: return SDLK_DOWN;
		case print_screen: return SDLK_PRINTSCREEN;
		case insert: return SDLK_INSERT;
		case del: return SDLK_DELETE;
		case left_meta: return SDLK_LGUI;
		case right_meta: return SDLK_RGUI;
		case menu: return SDLK_APPLICATION;
		case numpad_multiply: return SDLK_KP_MULTIPLY;
		case numpad_add: return SDLK_KP_PLUS;
		case numpad_separator: return SDLK_KP_COMMA;
		case numpad_subtract: return SDLK_KP_MINUS;
		case numpad_decimal: return SDLK_KP_PERIOD;
		case numpad_divide: return SDLK_KP_DIVIDE;
		case num_lock: return SDLK_NUMLOCKCLEAR;
		case scroll_lock: return SDLK_SCROLLLOCK;
		case browser_back: return SDLK_AC_BACK;
		case browser_forward: return SDLK_AC_FORWARD;
		case browser_refresh: return SDLK_AC_REFRESH;
		case browser_stop: return SDLK_AC_STOP;
		case browser_search: return SDLK_AC_SEARCH;
		case browser_favorites: return SDLK_AC_BOOKMARKS;
		case browser_home: return SDLK_AC_HOME;
		case volume_mute: return SDLK_MUTE;
		case volume_down: return SDLK_VOLUMEDOWN;
		case volume_up: return SDLK_VOLUMEUP;
		case media_next_track: return SDLK_MEDIA_NEXT_TRACK;
		case media_prev_track: return SDLK_MEDIA_PREVIOUS_TRACK;
		case media_stop: return SDLK_MEDIA_STOP;
		case media_play_pause: return SDLK_MEDIA_PLAY_PAUSE;
		case semicolon: return SDLK_SEMICOLON;
		case equal: return SDLK_EQUALS;
		case comma: return SDLK_COMMA;
		case minus: return SDLK_MINUS;
		case period: return SDLK_PERIOD;
		case slash: return SDLK_SLASH;
		case grave: return SDLK_GRAVE;
		case left_bracket: return SDLK_LEFTBRACKET;
		case backslash: return SDLK_BACKSLASH;
		case right_bracket: return SDLK_RIGHTBRACKET;
		case apostrophe: return SDLK_APOSTROPHE;
		case oem_102: return SDLK_BACKSLASH;
		case shift:
		case left_shift: return SDLK_LSHIFT;
		case right_shift: return SDLK_RSHIFT;
		case control:
		case left_control: return SDLK_LCTRL;
		case right_control: return SDLK_RCTRL;
		case alt:
		case left_alt: return SDLK_LALT;
		case right_alt: return SDLK_RALT;
		default: return static_cast<SDL_Keycode>(std::to_underlying(code));
		}
	}

	void dispatch_event(const SDL_Event& event, platform::modal_filter* filter)
	{
		const platform::dispatch_scope dispatching;
		const bool key_event = event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP;
		if (key_event)
		{
			const auto key = platform::sdl_detail::key_from_sdl(event.key.key);
			const bool down = event.type == SDL_EVENT_KEY_DOWN;
			const auto set_key = [down](const platform::key value)
			{
				if (down) event_keys.insert(value);
				else event_keys.erase(value);
			};
			if (key != platform::key::none) set_key(key);
			switch (event.key.key)
			{
				// clang-format off
			case SDLK_LSHIFT: set_key(platform::key::left_shift); set_key(platform::key::shift); break;
			case SDLK_RSHIFT: set_key(platform::key::right_shift); set_key(platform::key::shift); break;
			case SDLK_LCTRL: set_key(platform::key::left_control); set_key(platform::key::control); break;
			case SDLK_RCTRL: set_key(platform::key::right_control); set_key(platform::key::control); break;
			case SDLK_LALT: set_key(platform::key::left_alt); set_key(platform::key::alt); break;
			case SDLK_RALT: set_key(platform::key::right_alt); set_key(platform::key::alt); break;
			case SDLK_LGUI: set_key(platform::key::left_meta); break;
			case SDLK_RGUI: set_key(platform::key::right_meta); break;
			default: break;
				// clang-format on
			}
			handling_key_event = true;
		}
		const core::scope_exit clear_key_event([key_event]
		{
			if (key_event) handling_key_event = false;
		});
		if (modal_event(event, filter)) return;
		if (event_idle != no_event && event.type == static_cast<SDL_EventType>(event_idle))
		{
			idle_pending = false;
			return;
		}
		if (event_folder != no_event && event.type == static_cast<SDL_EventType>(event_folder))
		{
			for (const auto& folder : watcher.take())
				if (active_app) active_app->folder_changed(folder);
			return;
		}
		if (event_ui != no_event && event.type == static_cast<SDL_EventType>(event_ui))
		{
			run_ui_tasks();
			return;
		}

		switch (event.type)
		{
		case SDL_EVENT_QUIT:
			if (!quit_requested && active_app && active_app->can_exit()) request_quit();
			break;
		case SDL_EVENT_TERMINATING:
			if (active_app) active_app->system_event(platform::os_event_type::session_ending);
			if (!quit_requested && active_app && active_app->can_exit()) request_quit();
			break;
		case SDL_EVENT_WILL_ENTER_BACKGROUND:
			if (active_app) active_app->system_event(platform::os_event_type::system_suspending);
			break;
		case SDL_EVENT_DID_ENTER_FOREGROUND:
			if (active_app) active_app->system_event(platform::os_event_type::system_resumed);
			break;
		case SDL_EVENT_SYSTEM_THEME_CHANGED:
		case SDL_EVENT_LOCALE_CHANGED:
			if (active_app) active_app->system_event(platform::os_event_type::options_changed);
			break;
		case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
			platform::sdl_detail::refresh_display_metrics();
			if (active_app) active_app->system_event(platform::os_event_type::dpi_changed);
			break;
		case SDL_EVENT_DISPLAY_ORIENTATION:
		case SDL_EVENT_DISPLAY_USABLE_BOUNDS_CHANGED:
		case SDL_EVENT_DISPLAY_ADDED:
		case SDL_EVENT_DISPLAY_REMOVED:
		case SDL_EVENT_DISPLAY_MOVED:
		case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
		case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
			platform::sdl_detail::refresh_display_metrics();
			if (active_app) active_app->system_event(platform::os_event_type::options_changed);
			break;
		case SDL_EVENT_AUDIO_DEVICE_ADDED:
		case SDL_EVENT_AUDIO_DEVICE_REMOVED:
		case SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED: platform::sdl_detail::audio_event(event); break;
		case SDL_EVENT_DROP_BEGIN:
		case SDL_EVENT_DROP_POSITION:
		case SDL_EVENT_DROP_FILE:
		case SDL_EVENT_DROP_TEXT:
		case SDL_EVENT_DROP_COMPLETE:
			if (auto* const window = platform::sdl_detail::window_for(event.drop.windowID))
			{
				window->dispatch(event);
			}
			else if (event.drop.windowID == 0)
			{
				// On macOS, Finder "Open With" and Dock icon drops arrive with windowID == 0, sometimes even
				// before init() finishes. Offer completed batches to app::open_files first, falling back to a drop
				// on the app window if unhandled.
				const bool has_app_window = std::ranges::any_of(platform::sdl_detail::windows(), [](const auto* w)
				{ return w->kind() == platform::window_kind::app; });
				if (!running && !has_app_window)
				{
					if (event.type == SDL_EVENT_DROP_FILE && event.drop.data)
						pending_app_drops.emplace_back(event.drop.data);
				}
				else if (event.type == SDL_EVENT_DROP_BEGIN)
				{
					live_app_drops.clear();
				}
				else if (event.type == SDL_EVENT_DROP_FILE && event.drop.data)
				{
					live_app_drops.emplace_back(event.drop.data);
				}
				else if (event.type == SDL_EVENT_DROP_COMPLETE)
				{
					dispatch_app_open_files(std::exchange(live_app_drops, {}));
				}
			}
			break;
		default:
			if (auto* const window = platform::sdl_detail::window_for(event.window.windowID)) window->dispatch(event);
			break;
		}
	}

	bool pump(const core::function_ref<bool()> done, const uint32_t timeout_ms, platform::modal_filter* filter)
	{
		const auto start = SDL_GetTicks();
		const auto deadline = timeout_ms == UINT32_MAX ? UINT64_MAX : start + timeout_ms;
		while (!done())
		{
			if (quit_requested || platform::is_closing()) return false;
			const platform::dispatch_scope dispatching;
			paint_dirty_windows();

			const auto now = SDL_GetTicks();
			if (now >= deadline) return false;
			const auto next = next_due();
			const auto event_deadline = std::min(deadline, next);
			const auto wait = event_deadline == UINT64_MAX ? UINT64_MAX
			                                               : (event_deadline > now ? event_deadline - now : 0);
			const auto wait_ms = wait == UINT64_MAX ? -1 : static_cast<Sint32>(std::min<uint64_t>(wait, INT32_MAX));

			SDL_Event event{};
			if (SDL_WaitEventTimeout(&event, wait_ms))
			{
				dispatch_event(event, filter);
				// Only what has arrived: each run_ui posts an event, and a thread posting steadily must not keep the loop
				// from painting and firing its timers.
				auto arrived = SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST);
				while (!done() && arrived-- > 0 && SDL_PollEvent(&event)) dispatch_event(event, filter);
			}

			const auto after_wait = SDL_GetTicks();
			fire_window_timers(after_wait);
			fire_lock_check(after_wait);
			fire_frame_requests(after_wait);
			fire_frame_tick(after_wait);
			idle_pending = false;
			if (active_app) active_app->idle();
		}
		return true;
	}

	// Handles the events and the UI tasks that had arrived when it began, without waiting for more; whether any events
	// had. A thread that posts as fast as its work runs would otherwise never let it return.
	bool handle_arrived_events()
	{
		auto arrived = false;
		SDL_PumpEvents();
		auto pending = SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST);
		SDL_Event event{};
		while (pending-- > 0 && SDL_PollEvent(&event))
		{
			arrived = true;
			dispatch_event(event, nullptr);
		}
		if (event_ui != no_event) run_ui_tasks();
		return arrived;
	}

	// An application that owns its loop has no pump() to fire its windows' timers or paint what it invalidated, which
	// Windows' message pump does through WM_TIMER and WM_PAINT.
	bool pump_pending_events()
	{
		if (!running) return false;
		const platform::dispatch_scope dispatching;
		handle_arrived_events();
		if (quit_requested || platform::is_closing()) return false;
		fire_window_timers(SDL_GetTicks());
		// An application running its own loop has no pump() to serve the frames asked for.
		fire_frame_requests(SDL_GetTicks());
		paint_dirty_windows();
		return !quit_requested && !platform::is_closing();
	}

	void shutdown_windows()
	{
		for (;;)
		{
			auto current = platform::sdl_detail::windows();
			if (current.empty()) break;
			auto* selected = current.front();
			for (auto* const candidate : current)
			{
				const auto has_child = std::any_of(current.begin(), current.end(), [candidate](auto* child)
				{ return child != candidate && child->parent_native() == candidate; });
				if (!has_child)
				{
					selected = candidate;
					break;
				}
			}
			selected->shutdown_native();
		}
	}

	core::recti display_area(const core::recti requested, const bool work_area)
	{
		const auto all = platform::sdl_detail::displays();
		const auto* const chosen = platform::sdl_detail::display_at(requested, all);
		if (!chosen) return {0, 0, 1920, 1080};
		return work_area ? chosen->physical_usable : chosen->physical_bounds;
	}
}

namespace platform::sdl_detail
{
	SDL_Keycode sdl_key_for(const platform::key key)
	{
		return sdl_keycode_for(key);
	}

	void register_window(sdl_window* window)
	{
		if (window && window->id() != 0) window_map[window->id()] = window;
	}

	void unregister_window(sdl_window* window)
	{
		if (!window) return;
		const auto found = window_map.find(window->id());
		if (found != window_map.end() && found->second == window) window_map.erase(found);
	}

	sdl_window* window_for(const SDL_WindowID id)
	{
		const auto found = window_map.find(id);
		return found == window_map.end() ? nullptr : found->second;
	}

	std::vector<sdl_window*> windows()
	{
		std::vector<sdl_window*> result;
		result.reserve(window_map.size());
		for (const auto& entry : window_map) result.push_back(entry.second);
		return result;
	}
}

namespace platform
{
	core::color32 system_color_value(const system_color c)
	{
		// A light theme's, as Windows' default theme gives them.
		switch (c)
		{
		case system_color::window: return core::rgb(255, 255, 255);
		case system_color::window_text: return core::rgb(0, 0, 0);
		case system_color::desktop: return core::rgb(0, 0, 0);
		case system_color::button_face: return core::rgb(240, 240, 240);
		case system_color::button_text: return core::rgb(0, 0, 0);
		case system_color::highlight: return core::rgb(0, 120, 215);
		case system_color::highlight_text: return core::rgb(255, 255, 255);
		case system_color::gray_text: return core::rgb(109, 109, 109);
		case system_color::scrollbar: return core::rgb(200, 200, 200);
		}
		return 0;
	}

	desktop_appearance system_appearance()
	{
		// SDL asks the desktop's settings portal, which says nothing of high contrast.
		desktop_appearance result;
		result.dark = SDL_WasInit(SDL_INIT_VIDEO) != 0 && SDL_GetSystemTheme() == SDL_SYSTEM_THEME_DARK;
		return result;
	}

	platform::key_state current_key_state()
	{
		return sdl_detail::key_state_from_sdl(SDL_GetModState());
	}

	bool is_key_down(const key k)
	{
		if (handling_key_event) return event_keys.contains(k);
		return is_key_down_async(k);
	}

	bool is_key_down_async(const key k)
	{
		const auto modifiers = SDL_GetModState();
		if (k == key::shift) return (modifiers & SDL_KMOD_SHIFT) != 0;
		if (k == key::control) return (modifiers & SDL_KMOD_CTRL) != 0;
		if (k == key::alt) return (modifiers & SDL_KMOD_ALT) != 0;
		if (k == key::left_meta) return (modifiers & SDL_KMOD_LGUI) != 0;
		if (k == key::right_meta) return (modifiers & SDL_KMOD_RGUI) != 0;
		int count = 0;
		const auto* const state = SDL_GetKeyboardState(&count);
		SDL_Keymod ignored = SDL_KMOD_NONE;
		const auto scan = SDL_GetScancodeFromKey(sdl_keycode_for(k), &ignored);
		return state && scan != SDL_SCANCODE_UNKNOWN && static_cast<int>(scan) < count && state[scan];
	}

	core::recti desktop_bounds(const bool work_area)
	{
		return display_area({}, work_area);
	}

	namespace detail
	{
		bool pump_backend_ui_tasks(const uint32_t timeout_ms)
		{
			std::unique_lock lock(ui_task_mutex);
			if (ui_tasks.empty() && timeout_ms != 0)
				ui_task_ready.wait_for(lock, std::chrono::milliseconds(timeout_ms),
				                       [&] { return !ui_tasks.empty() || !ui_accepting; });
			lock.unlock();
			run_ui_tasks();
			return ui_accepting;
		}

		// What the UI thread does as it waits on an event (wait_for): the events and UI tasks that arrive are handled, and
		// the application's idle work runs for them as the loop's does - an application drains there what it queued for
		// itself, which is often what the wait is for. Once the application is closing the wait only waits: what it
		// would handle is going away.
		void pump_ui_wait()
		{
			if (!running || !active_app || quit_requested || platform::is_closing()) return;
			const platform::dispatch_scope dispatching;
			const auto idle_queued = idle_pending.load();
			const auto arrived = handle_arrived_events();
			if ((!arrived && !idle_queued) || quit_requested || platform::is_closing()) return;
			idle_pending = false;
			active_app->idle();
		}
	}

	bool pump_events()
	{
		return pump_pending_events();
	}

	void quit(const int exit_code)
	{
		if (!running) return;
		quit_code = exit_code;
		request_quit();
	}

	void queue_idle()
	{
		if (!running || event_idle == no_event) return;
		if (!idle_pending.exchange(true)) wake_with_idle_event();
	}

	void set_frame_delay(const std::chrono::milliseconds delay)
	{
		frame_delay_chosen = true;
		apply_frame_delay(static_cast<int>(std::clamp<int64_t>(delay.count(), 0, INT32_MAX)));
	}

	bool request_frame(core::move_only_function<void()> frame)
	{
		if (!running || quit_requested || !frame) return false;
		if (frame_requests.empty())
			frame_request_due = SDL_GetTicks() + static_cast<uint64_t>(1000 / std::max(1, display_frequency()));
		frame_requests.push_back(std::move(frame));
		return true;
	}

	bool run_ui(core::move_only_function<void()> task)
	{
		if (!task) return false;
		{
			std::lock_guard lock(ui_task_mutex);
			if (!ui_accepting) return false;
			ui_tasks.push_back(std::move(task));
		}
		ui_task_ready.notify_one();
		if (running && event_ui != no_event) wake_with_ui_event();
		return true;
	}

	void send_system_event(const os_event_type event)
	{
		// All callers that need ordering (notably device recovery) arrive through run_ui. Keep this
		// call synchronous so the application can release GPU resources before recovery continues.
		if (is_ui_thread())
		{
			const dispatch_scope dispatching;
			if (active_app) active_app->system_event(event);
			return;
		}
		if (!running || event_ui == no_event) return;

		const auto complete = std::make_shared<std::promise<void>>();
		auto finished = complete->get_future();
		run_ui([event, complete]
		{
			const core::scope_exit signal([complete] { complete->set_value(); });
			if (active_app) active_app->system_event(event);
		});
		finished.wait();
	}

	void add_shutdown_hook(core::move_only_function<void()> hook)
	{
		if (hook) shutdown_hooks.push_back(std::move(hook));
	}

	void monitor_folders(const std::vector<watched_folder>& folders)
	{
		watcher.watch(folders);
	}

	void enable_screen_saver(const bool enable)
	{
		if (enable) SDL_EnableScreenSaver();
		else SDL_DisableScreenSaver();
	}

	void show_progress(const int64_t done, const int64_t total)
	{
		for (auto* const window : platform::sdl_detail::windows())
		{
			if (window->kind() != platform::window_kind::app || !window->native()) continue;
			if (total > 0)
			{
				SDL_SetWindowProgressState(window->native(), SDL_PROGRESS_STATE_NORMAL);
				SDL_SetWindowProgressValue(window->native(), static_cast<float>(std::clamp<int64_t>(done, 0, total)) /
				                                                 static_cast<float>(total));
			}
			else
			{
				SDL_SetWindowProgressState(window->native(), SDL_PROGRESS_STATE_INDETERMINATE);
			}
			break;
		}
	}

	void end_progress()
	{
		for (auto* const window : platform::sdl_detail::windows())
		{
			if (window->kind() == platform::window_kind::app && window->native())
			{
				SDL_SetWindowProgressState(window->native(), SDL_PROGRESS_STATE_NONE);
				break;
			}
		}
	}

	bool run_modal_loop(const core::function_ref<bool()> done, modal_filter* filter,
	                    const std::chrono::milliseconds timeout)
	{
		if (!running) return false;
		return pump(done, detail::backend_ms(timeout), filter);
	}

	core::recti monitor_work_area(const core::recti bounds)
	{
		return display_area(bounds, true);
	}

	std::vector<monitor> monitors()
	{
		std::vector<monitor> result;
		const auto primary = SDL_GetPrimaryDisplay();
		for (const auto& display : platform::sdl_detail::displays())
		{
			const auto* const name = SDL_GetDisplayName(display.id);
			monitor m{display.physical_bounds, display.physical_usable, display.id == primary, {}, name ? name : ""};
			// SDL names no connector, so a screen is known from one run to the next by its name, and among screens of
			// one name by where it comes in SDL's order, which follows the system's.
			const auto same_name = std::ranges::count(result, m.name, &monitor::name);
			m.id = std::format("{}#{}", m.name, same_name + 1);
			result.push_back(std::move(m));
		}
		std::ranges::stable_partition(result, &monitor::primary);
		return result;
	}

	core::surface_ptr capture_window_surface(const native_window_handle window_handle)
	{
		auto* const handle = window_handle.as<SDL_Window*>(native_window_kind::sdl);
		if (!handle) return {};
		const auto id = SDL_GetWindowID(handle);
		if (auto* const window = sdl_detail::window_for(id))
		{
			window->update_now();
			if (sdl_detail::window_for(id) != window) return {};
		}
		// A window that has been claimed by SDL_GPU (Metal/Vulkan) refuses SDL_GetWindowSurface and returns null;
		// software windows and bare offscreen test windows supply their surface here without forcing surface
		// creation during sdl_window construction.
		auto* const surface = SDL_GetWindowSurface(handle);
		if (!surface || surface->w < 1 || surface->h < 1) return {};

		auto result = std::make_shared<core::surface>();
		result->alloc(surface->w, surface->h, core::pixel_format::bgra8, core::orientation::top_left);
		if (SDL_MUSTLOCK(surface)) SDL_LockSurface(surface);
		for (auto y = 0; y < surface->h; ++y)
		{
			const auto* const source = static_cast<const uint8_t*>(surface->pixels) +
			                           static_cast<ptrdiff_t>(y) * surface->pitch;
			auto* const destination = result->pixels_line(y);
			SDL_ConvertPixels(surface->w, 1, surface->format, source, surface->pitch, SDL_PIXELFORMAT_ARGB8888,
			                  destination, static_cast<int>(result->stride()));
			auto* const pixels = reinterpret_cast<core::color32*>(destination);
			for (auto x = 0; x < surface->w; ++x) pixels[x] |= 0xff000000u;
		}
		if (SDL_MUSTLOCK(surface)) SDL_UnlockSurface(surface);
		return result;
	}

	int run(app& application, const int argc, char** argv)
	{
		platform::detail::set_task_shutdown_bounded(true);
		set_ui_thread();
		start_log();
		// Declared before the log closes, so it reports a fault in the run's last moments as well.
		const crash_reporter crash_reports;
		const core::scope_exit close_log_at_end([] { close_log(); });
		const core::scope_exit final_exit([&application]
		{
			{
				std::lock_guard lock(ui_task_mutex);
				ui_accepting = false;
				ui_tasks.clear();
			}
			ui_task_ready.notify_all();
			application.final_exit();
			auto hooks = std::exchange(shutdown_hooks, {});
			for (auto& hook : hooks)
				if (hook) hook();
		});
		active_app = &application;
		detail::set_closing(false);
		{
			std::lock_guard lock(ui_task_mutex);
			ui_accepting = true;
		}
		event_keys.clear();
		detail::event_exit.reset();
		quit_requested = false;
		quit_code = 0;
		note_user_action();
		screen_was_locked = false;
		frame_delay = 0;
		frame_delay_chosen = false;
		frame_due = UINT64_MAX;

		// Linux provides "C.UTF-8"; macOS provides "UTF-8". Fall back to the environment's locale if neither exists.
		if (!std::setlocale(LC_CTYPE, "C.UTF-8") && !std::setlocale(LC_CTYPE, "UTF-8") && !std::setlocale(LC_CTYPE, ""))
		{
			std::fprintf(stderr, "Cannot initialize the UTF-8 character locale required for filenames.\n");
			active_app = nullptr;
			return 1;
		}

		int result = 0;
		try
		{
			if (!application.pre_init())
			{
				active_app = nullptr;
				return 0;
			}

			const auto command_line = command_line_of(argc, argv);
			if (application.parse_command_line(command_line))
			{
				platform::detail::set_task_shutdown_bounded(false);
				result = application.run_console_mode();
				active_app = nullptr;
				return result;
			}

			// Claimed before anything can print: from here stdout carries the protocol and nothing else.
			std::unique_ptr<platform::detail::agent_session> agent;
			const core::scope_exit end_agent([] { platform::detail::end_agent_session(); });

			if (const auto server = application.agent_server())
			{
				agent = platform::detail::start_agent_session(server);

				if (!agent)
				{
					std::fprintf(stderr,
					             "An agent session is served on stdin and stdout, and this process has neither\n");
					active_app = nullptr;
					return 1;
				}
			}

			const std::string app_id(core::app_id());
			// SDL holds the screen saver off from SDL_Init unless told otherwise; an application asks for that with
			// enable_screen_saver(false), as on Windows. SDL_Quit forgets hints, so they are set before each init.
			const auto set_hints = [&app_id]
			{
				SDL_SetHint(SDL_HINT_APP_ID, app_id.c_str());
				SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
			};
			set_hints();
			auto video = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS);

			// An agent session needs no screen: without a display its windows are SDL's offscreen ones.
			if (!video && agent)
			{
				SDL_Quit();
				set_hints();
#ifdef __APPLE__
				SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
#else
				SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
#endif
				video = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
			}

			if (!video)
			{
				std::fprintf(stderr, "Cannot open a display: %s\n", SDL_GetError());
				active_app = nullptr;
				return 1;
			}
			platform::sdl_detail::begin_audio();
			platform::sdl_detail::refresh_display_metrics();
			pending_app_drops.clear();
			live_app_drops.clear();
			SDL_AddEventWatch(&live_resize_event_watch, nullptr);
			platform::sys::install_dock_reopen_handler([]
			{
				for (auto* const window : platform::sdl_detail::windows())
				{
					if (window->kind() != platform::window_kind::app) continue;
					if (window->is_minimized()) window->sys_command(platform::sys_command_type::restore);
					window->show(true);
					window->focus();
					break;
				}
			});
			const core::scope_exit quit_sdl([]
			{
				platform::sys::install_dock_reopen_handler({});
				SDL_RemoveEventWatch(&live_resize_event_watch, nullptr);
				pending_app_drops.clear();
				live_app_drops.clear();
				// Run shutdown hooks (including render::shutdown -> SDL_DestroyGPUDevice) while SDL is still active.
				auto hooks = std::exchange(shutdown_hooks, {});
				for (auto& hook : hooks)
					if (hook) hook();
				// Audio first: an output's stream is closed by its owner, and SDL's own quit must not free it
				// under a thread that is still writing to it.
				platform::sdl_detail::end_audio();
				SDL_Quit();
			});
			platform::sys::guard_display_wakeups();
			const core::scope_exit uninstall_clipboard([] { install_text_clipboard({}, {}); });

			install_text_clipboard(
				[]() -> std::optional<std::string>
			{
				if (!SDL_HasClipboardText()) return std::nullopt;
				auto* const text = SDL_GetClipboardText();
				if (!text) return std::nullopt;
				std::string result(text);
				SDL_free(text);
				return result;
			}, [](const std::string_view text)
			{
				// Copied lines are joined with Windows' CRLF; text here breaks its lines with LF alone.
				std::string lf;
				lf.reserve(text.size());
				for (size_t i = 0; i < text.size(); ++i)
					if (text[i] != '\r' || i + 1 == text.size() || text[i + 1] != '\n') lf += text[i];
				return SDL_SetClipboardText(lf.c_str());
			});

			const auto events = SDL_RegisterEvents(3);
			if (events != 0 && events != no_event)
			{
				event_idle = events;
				event_folder = events + 1;
				event_ui = events + 2;
				watcher.start([]
				{
					if (event_folder == no_event) return;
					SDL_Event event{};
					event.type = static_cast<SDL_EventType>(event_folder);
					SDL_PushEvent(&event);
				});
			}
			running = true;
			lock_check_due = SDL_GetTicks() + lock_check_period_ms;
			application.load_settings(settings());
			if (application.init(command_line))
			{
				// Creation is hidden so init can finish laying out the tree. The old loop shows every app
				// window only after init, then paints it once before entering the event pump.
				const auto app_windows = platform::sdl_detail::windows();
				for (auto* const window : app_windows)
				{
					if (window->kind() != platform::window_kind::app) continue;
					window->show(true);
					if (window->native()) SDL_SyncWindow(window->native());
				}
				for (auto* const window : app_windows)
					if (window->kind() == platform::window_kind::app) window->update_now();
				deliver_pending_app_drops();
				if (!frame_delay_chosen) apply_frame_delay(default_frame_delay_ms);
				if (agent) agent->start_reading();
				if (application.owns_loop()) result = application.main_loop();
				else
				{
					pump([] { return quit_requested.load(); }, UINT32_MAX, nullptr);
					result = quit_code;
				}
			}
			else
			{
				result = quit_code;
			}
			if (agent) agent->stop();
			{
				std::lock_guard lock(ui_task_mutex);
				ui_accepting = false;
			}
			application.exit();
			running = false;
			watcher.stop();
			shutdown_windows();
			reset_events();
		}
		catch (const std::exception& exception)
		{
			core::log(__FUNCTION__, exception.what());
			std::fprintf(stderr, "%s\n", exception.what());
			result = 1;
			if (running) running = false;
			watcher.stop();
			shutdown_windows();
			reset_events();
		}
		catch (...)
		{
			core::log(__FUNCTION__, "Unhandled exception");
			std::fprintf(stderr, "Unhandled exception\n");
			result = 1;
			running = false;
			watcher.stop();
			shutdown_windows();
			reset_events();
		}

		active_app = nullptr;
		return result;
	}
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application and its lifecycle: the log, the startup scope, the process's events, run and the event loop
// it turns, the UI thread's tasks and modal loops, watched folders, the desktop's appearance, and the system prompts an
// agent session reads and answers.

#pragma once

#include <chrono>
#include <functional>

#include "libdesktop/core.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/platform/settings.h"
#include "libdesktop/platform/threads.h"

namespace platform
{
	// True once the application has begun to close - quit was called, the session is ending, or its main window
	// closed - from any thread: what runs on, a worker's loop or a long task, checks it and stops.
	bool is_closing();
	extern core::file_path log_path;
	extern core::file_path previous_log_path;

	void start_log();
	core::file_path close_log();

	// Last-resort feedback for a failure that happens before there is a window or a message loop to
	// show the app's own dialog. Blocks until the user dismisses it.
	void show_startup_failure(std::string_view message);

	// What process_events::crash is told of a crash: the thread that took it, and the minidump written beside its report
	// in the application's data folder, empty where none was.
	struct crash_info
	{
		uint32_t thread = 0;
		core::file_path dump;
	};

	// What the process tells the application from outside its message loop, on Windows. A crash, once the crash
	// reporter has written its report and minidump, which stay for the application's next start (crash.h): it is told
	// on the reporter's own thread while the thread that crashed waits, a bounded time, so it must not wait on that
	// thread, nor send to a window of its; it is not told at all where the reporter itself crashed. And a termination by
	// Windows' recovery, before which the application may save its state. Linux tells it nothing, for a signal handler
	// may call nothing of the application's.
	class process_events
	{
	public:
		virtual ~process_events() = default;
		virtual void crash(const crash_info& info) = 0;
		virtual void save_recovery_state() = 0;
	};

	void sync_app_window_enabled();

	// Claimed while this launch has not yet reached the user, and released once it has. Answers false
	// when another instance already holds it, which is a concurrent launch rather than a repeat of one.
	bool claim_startup_scope();
	void release_startup_scope();
}

namespace platform
{
	enum class sys_command_type
	{
		minimize,
		maximize,
		restore,
		// Restore if minimized and request the foreground, without unmaximizing.
		activate
	};
	enum class os_event_type
	{
		options_changed,
		dpi_changed,
		// The session was locked, or its screen saver started: nothing the application shows is seen until
		// screen_unlocked. Linux reports either only in an X11 session, from its screen saver.
		screen_locked,
		screen_unlocked,
		system_device_change,

		// The machine is about to suspend. A suspend is not guaranteed to be followed by a
		// resume, so this is the last chance to persist state, and audio must not survive it.
		system_suspending,

		// Woken from suspend. Volumes, displays and the index may all have moved on.
		system_resumed,

		// The Windows session is ending (shutdown, restart, log off). Persist state without
		// prompting: UI shown here is ignored or force-closed by the shutdown sequence.
		session_ending,

		// The Direct3D device was lost. Release every GPU-backed resource; rendering
		// continues on the CPU software backend for the rest of the session.
		graphics_device_lost
	};

	// Colours supplied by the running desktop theme, kept neutral so UI does not name an OS API. A high-contrast theme
	// is these colours; Linux, which reports none, answers a light theme's.
	enum class system_color
	{
		window,
		window_text,
		desktop,
		button_face,
		button_text,
		highlight,
		highlight_text,
		gray_text,
		scrollbar
	};

	core::color32 system_color_value(system_color c);

	// What the desktop's theme asks of an application: dark rather than light, and high contrast, whose colours are
	// system_color_value's in place of the application's own. Linux says dark where its desktop does, and never high
	// contrast. options_changed follows a change to either.
	struct desktop_appearance
	{
		bool dark = false;
		bool high_contrast = false;
	};

	desktop_appearance system_appearance();

	// Whether the desktop hosts one system menu bar at the top of the screen (macOS NSMenu) rather than drawing a
	// menu bar inside each window.
	bool has_global_menu_bar();
	// Whether native window caption buttons sit at the top-left (macOS traffic lights) rather than top-right.
	bool caption_buttons_on_left();
	// Idiomatic menu text for revealing a file in the system file manager ("Reveal in File &Explorer" on Windows,
	// "Reveal in &Finder" on macOS, "Open Containing &Folder" on Linux).
	std::string_view reveal_in_file_browser_label();

	// Role hint allowing platforms with a system Application menu (macOS) to hoist standard items into it without
	// duplicating them under File/Help.
	enum class app_menu_role : uint8_t
	{
		none,
		about,
		settings,
		quit,
	};

	// Portable declarative menu item mirrored into a native global menu bar on platforms where has_global_menu_bar()
	// is true (macOS NSMenu). Optional on_update / on_open hooks refresh dynamic state on demand when a menu opens.
	struct app_menu_item
	{
		std::string title;
		std::string id;
		std::optional<keyboard_accelerator_t> accelerator;
		app_menu_role role = app_menu_role::none;
		bool separator = false;
		bool enabled = true;
		bool checked = false;
		std::function<void()> invoke;
		std::function<void(app_menu_item&)> on_update;
		std::function<std::vector<app_menu_item>()> on_open;
		std::vector<app_menu_item> children;
	};

	// Mirrors the application's top-level menus into the system's global menu bar (no-op when !has_global_menu_bar()).
	void set_app_menu_bar(std::span<const app_menu_item> menus);

	// Controls how the desktop represents the running process (e.g. macOS NSApplicationActivationPolicy): regular shows
	// a Dock icon and menu bar; accessory hides them for menubar/tray-only utilities. No-op where unsupported.
	enum class app_activation_policy : uint8_t
	{
		regular,
		accessory,
	};

	void set_app_activation_policy(app_activation_policy policy);

	core::recti desktop_bounds(bool work_area);
	bool is_ui_thread();
}
namespace core::mcp
{
	class server;
}
namespace platform
{
	class window;

	// The application's lifecycle, which run() drives on the UI thread.
	class app : public process_events
	{
	public:
		// Before anything else; false ends the process.
		virtual bool pre_init() { return true; }
		// The whole command line, before any window; true when it asks for a headless mode.
		virtual bool parse_command_line(std::string_view /*command_line*/) { return false; }
		// That headless mode, in the console run() has attached; the process's exit code.
		virtual int run_console_mode() { return 0; }
		// Asked once parse_command_line has answered false. A server makes this run an agent session, which
		// serves it on stdin and stdout until stdin closes: load_settings and init as for a window, though init
		// may make none, and its handlers run on the UI thread; but no restart registration, no message box, and
		// nothing on stdout but the protocol - what else is printed there goes to stderr. Null is an ordinary run.
		virtual std::shared_ptr<core::mcp::server> agent_server() { return {}; }
		virtual bool load_settings(const setting_file_ptr& /*store*/) { return true; }
		// Makes the application's windows; false ends the process, with the code given to quit if
		// init called it.
		virtual bool init(std::string_view command_line) = 0;
		// A realtime application (a game, an emulator) replaces run's blocking loop with its own after
		// init: run calls main_loop, which pumps with pump_events, and returns its result after teardown.
		virtual bool owns_loop() const { return false; }
		virtual int main_loop() { return 0; }
		virtual void idle() {}
		// Each tick of the frame delay set with set_frame_delay.
		virtual void frame_tick() {}
		virtual void system_event(os_event_type /*e*/) {}
		virtual void folder_changed(core::folder_path /*folder*/) {}
		// Files handed to the running application by the desktop shell (e.g. macOS Finder Open With / Dock drops).
		// Returning true marks them handled; false falls back to delivering them as a drop on the application window.
		virtual bool open_files(std::span<const core::file_path> /*paths*/) { return false; }
		virtual bool can_exit() { return true; }
		virtual void exit() {}
		virtual void final_exit() {}
		virtual void fail(std::string_view /*message*/, std::string_view /*more_text*/) {}
		virtual std::string restart_command_line() { return {}; }
		void crash(const crash_info& /*info*/) override {}
		void save_recovery_state() override {}
	};

	// The application's main calls this and returns what it returns: process setup (COM, DPI
	// awareness, the UI thread, the log, crash handling), the console for a headless mode, the
	// event loop with idle, frame ticks and folder notifications, and teardown.
	int run(app& a, int argc, char** argv);

	// Zero-inheritance compile-time adapter for platform::run: any struct providing `bool init(std::string_view)` (plus
	// whichever optional lifecycle methods it implements) runs without deriving from platform::app or overriding virtuals.
	template <class App>
		requires(!std::derived_from<std::remove_cvref_t<App>, app> &&
	             requires(App& a, std::string_view cmd) { { a.init(cmd) } -> std::convertible_to<bool>; })
	int run_app(App& instance, const int argc, char** argv)
	{
		struct adapter final : app
		{
			App& target;
			explicit adapter(App& t) noexcept : target(t) {}

			bool pre_init() override
			{
				if constexpr (requires { target.pre_init(); }) return target.pre_init();
				else return true;
			}
			bool parse_command_line(const std::string_view cmd) override
			{
				if constexpr (requires { target.parse_command_line(cmd); }) return target.parse_command_line(cmd);
				else return false;
			}
			int run_console_mode() override
			{
				if constexpr (requires { target.run_console_mode(); }) return target.run_console_mode();
				else return 0;
			}
			std::shared_ptr<core::mcp::server> agent_server() override
			{
				if constexpr (requires { target.agent_server(); }) return target.agent_server();
				else return {};
			}
			bool load_settings(const setting_file_ptr& store) override
			{
				if constexpr (requires { target.load_settings(store); }) return target.load_settings(store);
				else return true;
			}
			bool init(const std::string_view cmd) override { return target.init(cmd); }
			bool owns_loop() const override
			{
				if constexpr (requires(const App& c) { c.owns_loop(); }) return target.owns_loop();
				else return false;
			}
			int main_loop() override
			{
				if constexpr (requires { target.main_loop(); }) return target.main_loop();
				else return 0;
			}
			void idle() override
			{
				if constexpr (requires { target.idle(); }) target.idle();
			}
			void frame_tick() override
			{
				if constexpr (requires { target.frame_tick(); }) target.frame_tick();
			}
			void system_event(const os_event_type e) override
			{
				if constexpr (requires { target.system_event(e); }) target.system_event(e);
			}
			void folder_changed(const core::folder_path folder) override
			{
				if constexpr (requires { target.folder_changed(folder); }) target.folder_changed(folder);
			}
			bool open_files(const std::span<const core::file_path> paths) override
			{
				if constexpr (requires { target.open_files(paths); }) return target.open_files(paths);
				else return false;
			}
			bool can_exit() override
			{
				if constexpr (requires { target.can_exit(); }) return target.can_exit();
				else return true;
			}
			void exit() override
			{
				if constexpr (requires { target.exit(); }) target.exit();
			}
			void final_exit() override
			{
				if constexpr (requires { target.final_exit(); }) target.final_exit();
			}
			void fail(const std::string_view message, const std::string_view more_text) override
			{
				if constexpr (requires { target.fail(message, more_text); }) target.fail(message, more_text);
			}
			std::string restart_command_line() override
			{
				if constexpr (requires { target.restart_command_line(); }) return target.restart_command_line();
				else return {};
			}
			void crash(const crash_info& info) override
			{
				if constexpr (requires { target.crash(info); }) target.crash(info);
			}
			void save_recovery_state() override
			{
				if constexpr (requires { target.save_recovery_state(); }) target.save_recovery_state();
			}
		};

		adapter bound(instance);
		return run(bound, argc, argv);
	}

	// True while run serves an agent session (app::agent_server).
	bool is_agent_session();
	// Whether an agent session may open another program, a folder or a web page - open, run, show_in_file_browser, an
	// Open with handler - which would open on the user's desktop, beyond the session: the application's to allow, as
	// its client grants. Until it does, each is skipped and logged. Outside an agent session, each always opens.
	void allow_agent_to_open(bool allowed);

	// A window the system puts up in front of the application's while a call into it waits - a confirmation, a
	// question, or an error the system reports itself, as the shell's file operations do. An agent session lists one
	// with the application's own dialogs and answers it, since nobody else is there to.
	struct system_prompt
	{
		uintptr_t id = 0;
		std::string title;
		std::vector<std::string> texts;
		std::vector<std::string> buttons;
	};
	// Whether one shows - or, given its id, whether that one still does - without reading it: cheap enough to ask every
	// frame.
	bool system_prompt_shown(uintptr_t id = 0);
	// Those showing, each read as a screen reader reads it.
	std::vector<system_prompt> system_prompts();
	// Presses the prompt's button with that text, or, given none, cancels it as Escape does. False where the prompt has
	// gone or has no such button.
	bool answer_system_prompt(uintptr_t id, std::string_view button);
	// Ends run's loop once the current event has been handled; run then returns exit_code.
	void quit(int exit_code = 0);
	// Handles every pending event, UI tasks included, without blocking; false once the application
	// should stop. For an app whose owns_loop answers true.
	bool pump_events();

	void queue_idle();
	// The time between the application's frame ticks; zero stops them.
	void set_frame_delay(std::chrono::milliseconds delay);
	// Calls frame once, on the UI thread, at the display's next refresh, whatever the frame delay: what animates asks
	// again from frame while it still moves, and frames stop once nothing asks. False, and nothing called, outside
	// run's loop.
	bool request_frame(core::move_only_function<void()> frame);

	// A folder whose changes are reported to app::folder_changed. Watched with its subfolders, a change in
	// one of them is reported as the subfolder it happened in.
	struct watched_folder
	{
		core::folder_path path;
		bool subfolders = false;
	};

	// Replaces the folders watched before.
	void monitor_folders(const std::vector<watched_folder>& folders);
	void enable_screen_saver(bool enable);
	// How far long-running work has got, on the application's taskbar button; a total of zero is
	// work of unknown size.
	void show_progress(int64_t done, int64_t total);
	void end_progress();
	// Queues task for execution by the UI thread's main or modal loop: false, and nothing runs, for an empty task or once
	// the UI thread takes no more.
	bool run_ui(core::move_only_function<void()> task);

	// What an object queues for the UI thread, or hands as a callback to something that calls it there later, that
	// should run only while the object is still there. The object owns a ui_scope and queues through it; what finds
	// the scope gone when its turn comes is dropped, so the work may capture its owner by reference. The scope is made
	// and destroyed on the UI thread, and its work runs there; the work may be queued from any thread.
	class ui_scope
	{
	public:
		ui_scope();
		~ui_scope();
		ui_scope(const ui_scope&) = delete;
		ui_scope& operator=(const ui_scope&) = delete;

		// As platform::run_ui, but task does not run once the scope has gone.
		bool run_ui(core::move_only_function<void()> task) const;

		// f, called on the UI thread, doing nothing - and answering a value-initialized result - once the scope has
		// gone: a callback for a dictionary, a popup or a list that outlives the call that handed it over. Like
		// std::function, it can be called whether it is const or not, and calls f as it was given, mutable or not.
		template <class F> auto guard(F f) const { return _alive.guard(std::move(f)); }

	private:
		detail::lifetime _alive;
	};
	// Delivers e synchronously on the UI thread.
	void send_system_event(os_event_type e);
	// Runs after app::final_exit and before platform COM/OLE teardown.
	void add_shutdown_hook(core::move_only_function<void()> hook);

	// What a modal loop's owner sees of input first, wherever it is going: an open menu takes the
	// keyboard, and closes on a press outside it or when the application loses activation.
	// Plain non-virtual callback struct (synchronous for the duration of run_modal_loop).
	struct modal_filter
	{
		// True when the filter consumed the event.
		core::function_ref<bool(key k, key_state keys)> key_down{};
		// Every release in the loop is the filter's, so none reaches a window; it may pass one on.
		core::function_ref<void(key k, key_state keys)> key_up{};
		core::function_ref<bool(window& target, core::pointi screen)> pointer_down{};
		core::function_ref<void()> activation_lost{};
	};

	// Handles events until done answers true, or the timeout passes - max() waits as long as it takes; false on the
	// timeout. Events that arrive once done answers true are left for the loop outside, so the filter sees none after
	// its loop has finished: the release of a press that closed a menu reaches the window under it unfiltered.
	bool run_modal_loop(core::function_ref<bool()> done, modal_filter* filter = nullptr,
	                    std::chrono::milliseconds timeout = std::chrono::milliseconds::max());
}

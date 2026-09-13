// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows process setup and the UI message loop. Window objects report native events;
// this file owns the application's lifetime, waits, timers and OS-wide notifications.

#include "libdesktop/platform.h"

namespace platform::detail
{
	void set_task_shutdown_bounded(bool bounded);
}
#include "libdesktop/platform/win32.h"
#include "../agent.h"
#include "../tasks_internal.h"
#include "../threads_internal.h"

#include <Dbt.h>
#include <ShlObj.h>
#include <ShObjIdl.h>
#include <wtsapi32.h>
#include <VersionHelpers.h>

#include <io.h>
#include <winsock2.h>

#include <condition_variable>
#include <deque>

#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) static_cast<int>(static_cast<short>(LOWORD(lp)))
#endif
#ifndef GET_Y_LPARAM
#define GET_Y_LPARAM(lp) static_cast<int>(static_cast<short>(HIWORD(lp)))
#endif

// The application run() is running, for as long as it runs.
platform::app* g_platform_app = nullptr;

namespace
{
	constexpr UINT wm_platform_run_ui = WM_APP + 0x3d3;
	constexpr int default_frame_delay_ms = 200;
	constexpr wchar_t ui_task_window_class_name[] = L"LIBDESKTOP_UI_TASK";
	constexpr DWORD create_waitable_timer_high_resolution = 0x00000002;
	constexpr size_t max_wait_handles = MAXIMUM_WAIT_OBJECTS - 1;
	constexpr DWORD folder_watch_filter = FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_LAST_WRITE |
	                                      FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME;

	// How long a loop that runs the application's idle work spends on messages before it does: a frame's worth.
	// Input that keeps arriving - a drag, a held wheel - would otherwise hold it on messages for as long as the
	// gesture lasts, each paint long enough for the next movement to be waiting, and everything the application
	// queued for the UI thread meanwhile - a picture decoded, a map tile arrived - would wait for the gesture to end.
	constexpr int64_t message_budget_us = 16'000;

	// A watched folder read with ReadDirectoryChangesW rather than a change notification, which says only
	// that something under the folder changed, so a change in a watched subtree names the subfolder it was
	// in. The read's event joins the loop's waits. The read writes into the buffer and OVERLAPPED until it
	// completes, so a watch is never moved and waits for its read to be cancelled before it goes.
	class folder_watch
	{
		HANDLE _directory = INVALID_HANDLE_VALUE;
		HANDLE _event = nullptr;
		OVERLAPPED _overlapped{};
		// 64 KB, the most a read of a network folder may ask for; DWORDs keep the records aligned.
		std::vector<DWORD> _buffer = std::vector<DWORD>(16 * 1024);
		bool _pending = false;

		void read()
		{
			_overlapped = {};
			_overlapped.hEvent = _event;
			ResetEvent(_event);
			_pending = ReadDirectoryChangesW(_directory, _buffer.data(),
			                                 static_cast<DWORD>(_buffer.size() * sizeof(DWORD)),
			                                 subfolders ? TRUE : FALSE, folder_watch_filter, nullptr, &_overlapped,
			                                 nullptr) != FALSE;
		}

	public:
		const core::folder_path path;
		const bool subfolders;

		folder_watch(const core::folder_path folder, const bool with_subfolders) :
			path(folder), subfolders(with_subfolders)
		{
			_directory = CreateFileW(platform::to_file_system_path(path).c_str(), FILE_LIST_DIRECTORY,
			                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			                         FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
			if (_directory == INVALID_HANDLE_VALUE) return;
			_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			if (_event) read();
		}

		folder_watch(const folder_watch&) = delete;
		folder_watch& operator=(const folder_watch&) = delete;

		~folder_watch()
		{
			if (_pending)
			{
				CancelIoEx(_directory, &_overlapped);
				DWORD bytes = 0;
				GetOverlappedResult(_directory, &_overlapped, &bytes, TRUE);
			}
			if (_directory != INVALID_HANDLE_VALUE) CloseHandle(_directory);
			if (_event) CloseHandle(_event);
		}

		bool is_watching() const { return _pending; }
		HANDLE event() const { return _event; }

		// The folders the completed read names, each once, before the next read starts. A read that overflowed
		// its buffer, or failed, names nothing, so the watched folder stands for the change.
		std::vector<core::folder_path> take()
		{
			std::vector<core::folder_path> changed;
			if (!_pending) return changed;
			DWORD bytes = 0;
			if (!GetOverlappedResult(_directory, &_overlapped, &bytes, FALSE))
			{
				// Still reading: a second read must not be issued over the buffer this one owns.
				if (GetLastError() == ERROR_IO_INCOMPLETE) return changed;
				bytes = 0;
			}
			_pending = false;
			if (bytes == 0)
			{
				changed.push_back(path);
			}
			else
			{
				const auto* const records = reinterpret_cast<const BYTE*>(_buffer.data());
				for (DWORD offset = 0; offset + sizeof(FILE_NOTIFY_INFORMATION) <= bytes;)
				{
					const auto* const record = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(records + offset);
					const std::wstring_view name(record->FileName, record->FileNameLength / sizeof(wchar_t));
					const auto separator = name.find_last_of(L'\\');
					const auto folder = separator == std::wstring_view::npos
					                        ? path
					                        : path.combine(core::utf16_to_utf8(name.substr(0, separator)));
					if (std::ranges::find(changed, folder) == changed.end()) changed.push_back(folder);
					if (record->NextEntryOffset == 0) break;
					offset += record->NextEntryOffset;
				}
			}
			read();
			return changed;
		}
	};

	struct queued_ui_task
	{
		core::move_only_function<void()> action;
		core::thread_event* completed = nullptr;
	};

	class app_state;
	LRESULT CALLBACK ui_task_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
	HWND create_ui_task_window(app_state* state);
	void run_next_ui_task(app_state& state);

	class app_state
	{
	public:
		platform::app& app;
		std::vector<HANDLE> event_handles;
		std::vector<std::function<void()>> event_actions;
		std::vector<std::unique_ptr<folder_watch>> folders;
		std::vector<core::move_only_function<void()>> shutdown_hooks;
		HANDLE timer = nullptr;
		HWND activity_window = nullptr;
		HWND task_window = nullptr;
		int frame_delay = 0;
		// Set once the application chooses a delay, so the loop's default never overrides that choice.
		bool frame_delay_chosen = false;
		// When the application's next tick is due, by core::now_ms.
		int64_t frame_due_ms = 0;
		// What the timer runs at: the application's delay, or the display's refresh while frames are asked for.
		int timer_period = 0;
		std::vector<core::move_only_function<void()>> frame_requests;
		DWORD ui_thread = 0;
		core::thread_event idle_event{false, false};
		bool screen_saver_enabled = true;
		bool closed = false;
		ComPtr<ITaskbarList3> taskbar;
		bool taskbar_unavailable = false;
		TBPFLAG taskbar_state = TBPF_NOPROGRESS;
		int64_t taskbar_done = -1;
		int64_t taskbar_total = -1;

		explicit app_state(platform::app& value) : app(value), ui_thread(GetCurrentThreadId())
		{
			timer = CreateWaitableTimerExW(nullptr, nullptr, create_waitable_timer_high_resolution,
			                               TIMER_MODIFY_STATE | SYNCHRONIZE);
			if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
			task_window = create_ui_task_window(this);
			MSG message{};
			PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
		}

		~app_state() { close(); }

		void close()
		{
			if (closed) return;
			closed = true;
			if (task_window)
			{
				// A token carries no task; the queued tasks are let go with the queue.
				const auto hwnd = task_window;
				const auto discard_tokens = [hwnd]
				{
					MSG message{};
					while (PeekMessageW(&message, hwnd, wm_platform_run_ui, wm_platform_run_ui, PM_REMOVE))
					{
					}
				};
				discard_tokens();
				DestroyWindow(hwnd);
				discard_tokens();
				task_window = nullptr;
			}
			if (timer)
			{
				CancelWaitableTimer(timer);
				CloseHandle(timer);
				timer = nullptr;
			}
			frame_requests.clear();
			if (activity_window)
			{
				KillTimer(activity_window, platform_activity_timer_id);
				activity_window = nullptr;
			}
			folders.clear();
			if (!screen_saver_enabled) SetThreadExecutionState(ES_CONTINUOUS);
		}

		void ensure_timer()
		{
			if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
		}

		void set_delay(const int milliseconds)
		{
			const auto wanted = std::max(0, milliseconds);
			if (wanted == frame_delay) return;
			frame_delay = wanted;
			frame_due_ms = core::now_ms() + frame_delay;
			arm_timer();
		}

		void arm_timer()
		{
			auto wanted = frame_delay;
			if (!frame_requests.empty())
			{
				const auto refresh = std::max(1, 1000 / std::max(1, platform::display_frequency()));
				wanted = wanted > 0 ? std::min(wanted, refresh) : refresh;
			}
			if (wanted == timer_period) return;
			timer_period = wanted;
			ensure_timer();
			if (!timer) return;
			if (timer_period == 0)
			{
				CancelWaitableTimer(timer);
				return;
			}
			// A frame asked for comes at once; the application's own tick keeps its time.
			const auto first_ms = frame_requests.empty() ? std::max<int64_t>(0, frame_due_ms - core::now_ms()) : 0;
			LARGE_INTEGER due{};
			due.QuadPart = -first_ms * 10'000;
			SetWaitableTimer(timer, &due, timer_period, nullptr, nullptr, FALSE);
		}

		// The frames asked for, then the application's tick once its delay has passed: at its own delay the timer
		// fires as each is due, a little early or late, and running faster for frames it fires it when the time comes.
		void on_frame_timer()
		{
			if (closed) return;
			const platform::dispatch_scope dispatching;
			if (!frame_requests.empty())
			{
				auto requests = std::exchange(frame_requests, {});
				for (auto& frame : requests)
					if (frame) frame();
			}
			if (frame_delay > 0 && !closed)
			{
				const auto now = core::now_ms();
				if (timer_period == frame_delay || now >= frame_due_ms)
				{
					frame_due_ms = now + frame_delay;
					app.frame_tick();
				}
			}
			arm_timer();
		}

		void dispatch_ui_task(queued_ui_task& task)
		{
			if (closed)
			{
				if (task.completed) task.completed->set();
				return;
			}
			const platform::dispatch_scope dispatching;
			try
			{
				if (task.action) task.action();
			}
			catch (...)
			{
				if (task.completed) task.completed->set();
				throw;
			}
			if (task.completed) task.completed->set();
		}

		void frame_tick_if_due()
		{
			if (!timer || timer_period <= 0 || WaitForSingleObject(timer, 0) != WAIT_OBJECT_0) return;
			on_frame_timer();
		}

		void ensure_activity_timer()
		{
			const auto hwnd = app_wnd();
			if (hwnd == activity_window) return;
			if (activity_window) KillTimer(activity_window, platform_activity_timer_id);
			activity_window = nullptr;
			if (hwnd && SetTimer(hwnd, platform_activity_timer_id, 200, nullptr)) activity_window = hwnd;
		}

		void rebuild_events()
		{
			ensure_activity_timer();
			event_handles.clear();
			event_actions.clear();
			if (timer && timer_period > 0)
			{
				event_handles.push_back(timer);
				event_actions.push_back([this] { on_frame_timer(); });
			}
			event_handles.push_back(static_cast<HANDLE>(idle_event._h));
			event_actions.push_back([this] { app.idle(); });
			for (const auto& folder : folders)
			{
				if (event_handles.size() >= max_wait_handles) break;
				if (!folder->is_watching()) continue;
				event_handles.push_back(folder->event());
				// The read is taken, and the next started, before the application hears of it: what the
				// application does may replace every watch, this one among them.
				event_actions.push_back([this, watch = folder.get()]
				{
					for (const auto& changed : watch->take()) app.folder_changed(changed);
				});
			}
		}

		void monitor_folders(const std::vector<platform::watched_folder>& values)
		{
			folders.clear();
			constexpr size_t max_folders = MAXIMUM_WAIT_OBJECTS - 4;
			for (const auto& value : values)
			{
				if (folders.size() >= max_folders) break;
				auto watch = std::make_unique<folder_watch>(value.path, value.subfolders);
				if (watch->is_watching()) folders.push_back(std::move(watch));
			}
			rebuild_events();
		}

		void enable_screen_saver(const bool enable)
		{
			if (screen_saver_enabled == enable) return;
			const auto state = enable ? ES_CONTINUOUS : (ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
			if (SetThreadExecutionState(state) != 0) screen_saver_enabled = enable;
		}

		ITaskbarList3* get_taskbar()
		{
			if (taskbar || taskbar_unavailable) return taskbar.Get();
			ComPtr<ITaskbarList3> candidate;
			if (SUCCEEDED(
					CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&candidate))) &&
			    SUCCEEDED(candidate->HrInit()))
				taskbar = candidate;
			else taskbar_unavailable = true;
			return taskbar.Get();
		}

		void show_progress(const int64_t done, const int64_t total)
		{
			const auto hwnd = app_wnd();
			auto* list = get_taskbar();
			if (!list || !hwnd) return;
			const auto state = total > 0 ? TBPF_NORMAL : TBPF_INDETERMINATE;
			if (state != taskbar_state)
			{
				list->SetProgressState(hwnd, state);
				taskbar_state = state;
				taskbar_done = -1;
			}
			if (state == TBPF_NORMAL)
			{
				const auto value = std::clamp<int64_t>(done, 0, total);
				if (value != taskbar_done || total != taskbar_total)
				{
					list->SetProgressValue(hwnd, static_cast<ULONGLONG>(value), static_cast<ULONGLONG>(total));
					taskbar_done = value;
					taskbar_total = total;
				}
			}
		}

		void end_progress()
		{
			if (taskbar_state == TBPF_NOPROGRESS) return;
			taskbar_state = TBPF_NOPROGRESS;
			taskbar_done = -1;
			taskbar_total = -1;
			const auto hwnd = app_wnd();
			if (!hwnd) return;
			if (taskbar) taskbar->SetProgressState(hwnd, TBPF_NOPROGRESS);
			DWORD process = 0;
			GetWindowThreadProcessId(GetForegroundWindow(), &process);
			if (process != GetCurrentProcessId())
			{
				FLASHWINFO flash{sizeof(flash), hwnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0};
				FlashWindowEx(&flash);
			}
		}
	};

	HWND create_ui_task_window(app_state* state)
	{
		const auto instance = get_resource_instance ? get_resource_instance : GetModuleHandleW(nullptr);
		WNDCLASSEXW klass{sizeof(klass)};
		klass.lpfnWndProc = ui_task_window_proc;
		klass.hInstance = instance;
		klass.lpszClassName = ui_task_window_class_name;
		if (!GetClassInfoExW(instance, ui_task_window_class_name, &klass))
		{
			klass = WNDCLASSEXW{sizeof(klass)};
			klass.lpfnWndProc = ui_task_window_proc;
			klass.hInstance = instance;
			klass.lpszClassName = ui_task_window_class_name;
			if (!RegisterClassExW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
		}
		return CreateWindowExW(0, ui_task_window_class_name, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance,
		                       state);
	}

	LRESULT CALLBACK ui_task_window_proc(const HWND hwnd, const UINT message, const WPARAM wparam, const LPARAM lparam)
	{
		if (message == WM_NCCREATE)
		{
			const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
			SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
			return TRUE;
		}
		auto* const state = reinterpret_cast<app_state*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
		if (message == wm_platform_run_ui)
		{
			if (state) run_next_ui_task(*state);
			return 0;
		}
		if (message == WM_NCDESTROY) SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}

	app_state* current_state = nullptr;
	std::vector<core::move_only_function<void()>> pending_shutdown_hooks;
	// Every task run_ui queues, oldest first, on every thread. The UI thread runs one for each token
	// posted to its task window, so the tasks keep the order, and the place among other messages,
	// that posting each one gave them, and a modal loop runs them as it dispatches any message.
	// Before that window exists, and for a headless caller on another thread, pump_ui_tasks runs them.
	std::mutex ui_task_mutex;
	std::condition_variable ui_task_ready;
	std::deque<queued_ui_task> ui_tasks;
	std::atomic_bool ui_accepting = true;
	LPARAM last_mouse_move = 0;
	int quit_code = 0;

	bool pre_translate(MSG& message)
	{
		if (message.message == WM_MOUSEMOVE)
		{
			if (last_mouse_move != 0 && last_mouse_move != message.lParam) platform::note_user_action();
			last_mouse_move = message.lParam;
		}
		else if (message.message >= WM_LBUTTONDOWN && message.message <= WM_XBUTTONDBLCLK)
		{
			platform::note_user_action();
		}
		else if (message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN)
		{
			platform::note_user_action();
		}
		return false;
	}
	bool post_ui_task(core::move_only_function<void()> action, core::thread_event* completed = nullptr)
	{
		if (!action) return false;
		{
			std::scoped_lock lock(ui_task_mutex);
			if (!ui_accepting || (current_state && (current_state->closed || !current_state->task_window)))
				return false;
			ui_tasks.push_back({std::move(action), completed});
			if (current_state && PostMessageW(current_state->task_window, wm_platform_run_ui, 0, 0) == FALSE)
			{
				ui_tasks.pop_back();
				return false;
			}
		}
		ui_task_ready.notify_one();
		return true;
	}

	// One token, one task: the oldest still queued, which a headless caller may already have run.
	void run_next_ui_task(app_state& state)
	{
		queued_ui_task task;
		{
			std::scoped_lock lock(ui_task_mutex);
			if (ui_tasks.empty()) return;
			task = std::move(ui_tasks.front());
			ui_tasks.pop_front();
		}
		state.dispatch_ui_task(task);
	}

	bool dispatch_platform_message(MSG& message)
	{
		if (message.message != wm_platform_run_ui) return false;
		if (current_state && message.hwnd == current_state->task_window) run_next_ui_task(*current_state);
		return true;
	}

	void dispatch_message(MSG& message)
	{
		const auto platform_window = platform_window_from_native(message.hwnd);
		const auto is_key_down = message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN;
		if (!platform_window || !is_key_down) TranslateMessage(&message);
		DispatchMessageW(&message);
	}

	// Dispatches what is waiting until the queue is empty or, given a budget, until that long has passed. What a
	// budget leaves is taken up on the caller's next pass, which a wait with MWMO_INPUTAVAILABLE starts at once.
	void pump_messages(const std::function<bool(MSG&)>& filter, const int64_t budget_us = 0)
	{
		const auto started_us = budget_us ? core::now_us() : 0;
		MSG message{};
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
		{
			if (message.message == WM_QUIT)
			{
				quit_code = static_cast<int>(message.wParam);
				platform::detail::set_closing(true);
				if (current_state) current_state->closed = true;
			}
			else if (!dispatch_platform_message(message) && !(filter && filter(message)))
			{
				dispatch_message(message);
			}

			if (budget_us && core::now_us() - started_us >= budget_us) break;
		}
	}

	void dispatch_app_event(const size_t index)
	{
		if (!current_state || index >= current_state->event_actions.size()) return;
		const auto action = current_state->event_actions[index];
		const platform::dispatch_scope dispatching;
		action();
	}

	// The application's idle work, which runs as an event does.
	void run_idle()
	{
		if (platform::is_closing() || !current_state) return;
		const platform::dispatch_scope dispatching;
		current_state->app.idle();
	}

	uint32_t wait_for_events(const std::vector<std::reference_wrapper<const core::thread_event>>& caller,
	                         const bool wait_all, const uint32_t timeout_ms, const std::function<bool(MSG&)>& filter)
	{
		constexpr auto wait_timeout = WAIT_TIMEOUT - WAIT_OBJECT_0;
		if (!current_state) return wait_timeout;
		const auto caller_count = caller.size();
		const auto deadline = timeout_ms && timeout_ms != UINT32_MAX ? GetTickCount64() + timeout_ms : UINT64_MAX;
		std::vector<HANDLE> handles;
		while (!platform::is_closing())
		{
			current_state->rebuild_events();
			handles.clear();
			handles.reserve(max_wait_handles);
			for (const auto& event : caller) handles.push_back(static_cast<HANDLE>(event.get()._h));
			const auto room = caller_count < max_wait_handles ? max_wait_handles - caller_count : 0;
			const auto appended = std::min(room, current_state->event_handles.size());
			handles.insert(handles.end(), current_state->event_handles.begin(),
			               current_state->event_handles.begin() + appended);

			DWORD wait_ms = INFINITE;
			if (deadline != UINT64_MAX)
			{
				const auto now = GetTickCount64();
				if (now >= deadline) return wait_timeout;
				wait_ms = static_cast<DWORD>(std::min<uint64_t>(deadline - now, INFINITE - 1ull));
			}

			const auto result = MsgWaitForMultipleObjectsEx(static_cast<DWORD>(handles.size()), handles.data(), wait_ms,
			                                                QS_ALLINPUT, MWMO_ALERTABLE | MWMO_INPUTAVAILABLE);
			if (result == WAIT_TIMEOUT || result == WAIT_FAILED) return wait_timeout;
			if (result != WAIT_IO_COMPLETION && result >= WAIT_OBJECT_0 && result < WAIT_OBJECT_0 + handles.size())
			{
				const auto index = static_cast<size_t>(result - WAIT_OBJECT_0);
				if (index < caller_count)
				{
					if (!wait_all) return static_cast<uint32_t>(index);
					bool all = true;
					for (const auto& event : caller)
						all = all && WaitForSingleObject(static_cast<HANDLE>(event.get()._h), 0) == WAIT_OBJECT_0;
					if (all) return static_cast<uint32_t>(index);
				}
				else dispatch_app_event(index - caller_count);
			}

			// Input and queued UI work are drained after every wake, not only when the message queue won.
			// A frame timer that is ready continuously must not starve paint, sent messages, or a worker
			// completion that is ending this wait. Nor may input that keeps arriving starve the idle work.
			if (!platform::is_closing()) pump_messages(filter, message_budget_us);
			if (!platform::is_closing() &&
			    WaitForSingleObject(static_cast<HANDLE>(current_state->idle_event._h), 0) == WAIT_OBJECT_0)
				run_idle();

			if (caller_count != 0 && !platform::is_closing())
			{
				bool signalled = wait_all;
				uint32_t first = wait_timeout;
				for (size_t i = 0; i < caller_count; ++i)
				{
					const auto ready = WaitForSingleObject(static_cast<HANDLE>(caller[i].get()._h), 0) == WAIT_OBJECT_0;
					if (ready && first == wait_timeout) first = static_cast<uint32_t>(i);
					if (wait_all) signalled = signalled && ready;
					else signalled = signalled || ready;
				}
				if (signalled) return first == wait_timeout ? 0u : first;
			}
		}
		return wait_timeout;
	}

	std::optional<uint32_t> ui_thread_wait_callback(
		const std::vector<std::reference_wrapper<const core::thread_event>>& events, const bool wait_all,
		const uint32_t timeout_ms)
	{
		if (!current_state || !platform::is_ui_thread()) return std::nullopt;
		return wait_for_events(events, wait_all, timeout_ms, [](MSG& message) { return pre_translate(message); });
	}
}

namespace platform::detail
{
	bool pump_backend_ui_tasks(const uint32_t timeout_ms)
	{
		// The UI thread runs its tasks as it dispatches their tokens; any other caller, and every caller
		// before the task window exists, runs them here. Asking about the thread first keeps a worker
		// from reading current_state, which the UI thread clears without the queue's lock.
		if (platform::is_ui_thread() && current_state)
		{
			if (timeout_ms != 0) MsgWaitForMultipleObjectsEx(0, nullptr, timeout_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
			if (!platform::is_closing()) pump_messages([](MSG& message) { return pre_translate(message); });
			return !platform::is_closing() && !current_state->closed;
		}

		std::deque<queued_ui_task> tasks;
		{
			std::unique_lock lock(ui_task_mutex);
			if (ui_tasks.empty() && timeout_ms != 0)
				ui_task_ready.wait_for(lock, std::chrono::milliseconds(timeout_ms),
				                       [&] { return !ui_tasks.empty() || !ui_accepting; });
			tasks.swap(ui_tasks);
		}
		for (auto& task : tasks)
		{
			try
			{
				const platform::dispatch_scope dispatching;
				if (task.action) task.action();
			}
			catch (const std::exception& error)
			{
				core::log("platform UI task", error.what());
			}
			catch (...)
			{
				core::log("platform UI task", "unknown exception");
			}
			if (task.completed) task.completed->set();
		}
		return ui_accepting;
	}
}

void dispatch_frame_tick_if_due()
{
	if (current_state) current_state->frame_tick_if_due();
}

void reset_mouse_move_baseline()
{
	last_mouse_move = 0;
}

namespace
{
	// Windows reports its virtual-key codes, which match platform::key's underlying values.
	constexpr std::pair<platform::key, int> virtual_keys[] = {
		{platform::key::menu, VK_APPS},
		{platform::key::backspace, VK_BACK},
		{platform::key::browser_back, VK_BROWSER_BACK},
		{platform::key::browser_favorites, VK_BROWSER_FAVORITES},
		{platform::key::browser_forward, VK_BROWSER_FORWARD},
		{platform::key::browser_home, VK_BROWSER_HOME},
		{platform::key::browser_refresh, VK_BROWSER_REFRESH},
		{platform::key::browser_search, VK_BROWSER_SEARCH},
		{platform::key::browser_stop, VK_BROWSER_STOP},
		{platform::key::del, VK_DELETE},
		{platform::key::down, VK_DOWN},
		{platform::key::escape, VK_ESCAPE},
		{platform::key::f1, VK_F1},
		{platform::key::f2, VK_F2},
		{platform::key::f3, VK_F3},
		{platform::key::f4, VK_F4},
		{platform::key::f5, VK_F5},
		{platform::key::f6, VK_F6},
		{platform::key::f7, VK_F7},
		{platform::key::f8, VK_F8},
		{platform::key::f9, VK_F9},
		{platform::key::f10, VK_F10},
		{platform::key::f11, VK_F11},
		{platform::key::f12, VK_F12},
		{platform::key::insert, VK_INSERT},
		{platform::key::left, VK_LEFT},
		{platform::key::media_next_track, VK_MEDIA_NEXT_TRACK},
		{platform::key::media_play_pause, VK_MEDIA_PLAY_PAUSE},
		{platform::key::media_prev_track, VK_MEDIA_PREV_TRACK},
		{platform::key::media_stop, VK_MEDIA_STOP},
		{platform::key::page_down, VK_NEXT},
		{platform::key::semicolon, VK_OEM_1},
		{platform::key::slash, VK_OEM_2},
		{platform::key::grave, VK_OEM_3},
		{platform::key::left_bracket, VK_OEM_4},
		{platform::key::backslash, VK_OEM_5},
		{platform::key::right_bracket, VK_OEM_6},
		{platform::key::apostrophe, VK_OEM_7},
		{platform::key::oem_102, VK_OEM_102},
		{platform::key::comma, VK_OEM_COMMA},
		{platform::key::period, VK_OEM_PERIOD},
		{platform::key::minus, VK_OEM_MINUS},
		{platform::key::equal, VK_OEM_PLUS},
		{platform::key::page_up, VK_PRIOR},
		{platform::key::enter, VK_RETURN},
		{platform::key::right, VK_RIGHT},
		{platform::key::space, VK_SPACE},
		{platform::key::tab, VK_TAB},
		{platform::key::up, VK_UP},
		{platform::key::volume_down, VK_VOLUME_DOWN},
		{platform::key::volume_mute, VK_VOLUME_MUTE},
		{platform::key::volume_up, VK_VOLUME_UP},
		{platform::key::home, VK_HOME},
		{platform::key::end, VK_END},
		{platform::key::shift, VK_SHIFT},
		{platform::key::control, VK_CONTROL},
		{platform::key::alt, VK_MENU},
		{platform::key::left_shift, VK_LSHIFT},
		{platform::key::right_shift, VK_RSHIFT},
		{platform::key::left_control, VK_LCONTROL},
		{platform::key::right_control, VK_RCONTROL},
		{platform::key::left_alt, VK_LMENU},
		{platform::key::right_alt, VK_RMENU},
		{platform::key::left_meta, VK_LWIN},
		{platform::key::right_meta, VK_RWIN},
		{platform::key::pause, VK_PAUSE},
		{platform::key::caps_lock, VK_CAPITAL},
		{platform::key::num_lock, VK_NUMLOCK},
		{platform::key::scroll_lock, VK_SCROLL},
		{platform::key::print_screen, VK_SNAPSHOT},
		{platform::key::numpad0, VK_NUMPAD0},
		{platform::key::numpad1, VK_NUMPAD1},
		{platform::key::numpad2, VK_NUMPAD2},
		{platform::key::numpad3, VK_NUMPAD3},
		{platform::key::numpad4, VK_NUMPAD4},
		{platform::key::numpad5, VK_NUMPAD5},
		{platform::key::numpad6, VK_NUMPAD6},
		{platform::key::numpad7, VK_NUMPAD7},
		{platform::key::numpad8, VK_NUMPAD8},
		{platform::key::numpad9, VK_NUMPAD9},
		{platform::key::numpad_multiply, VK_MULTIPLY},
		{platform::key::numpad_add, VK_ADD},
		{platform::key::numpad_subtract, VK_SUBTRACT},
		{platform::key::numpad_decimal, VK_DECIMAL},
		{platform::key::numpad_divide, VK_DIVIDE},
		{platform::key::numpad_separator, VK_SEPARATOR},
	};
	static_assert(std::ranges::all_of(virtual_keys, [](const auto& kv)
	{ return std::to_underlying(kv.first) == static_cast<uint16_t>(kv.second); }));
}

namespace platform
{
	key_state current_key_state()
	{
		return {
			.control = GetAsyncKeyState(VK_CONTROL) < 0,
			.shift = GetAsyncKeyState(VK_SHIFT) < 0,
			.alt = GetAsyncKeyState(VK_MENU) < 0,
			.meta = GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0,
		};
	}

	bool is_key_down(const key k)
	{
		return (GetKeyState(static_cast<int>(std::to_underlying(k))) & 0x8000) != 0;
	}

	bool is_key_down_async(const key k)
	{
		return (GetAsyncKeyState(static_cast<int>(std::to_underlying(k))) & 0x8000) != 0;
	}

	key_state wheel_key_state(const uint32_t message, const WPARAM parameter, const key_state keyboard)
	{
		return message == 0x024e || message == 0x024f
		           ? keyboard
		           : key_state{(parameter & MK_CONTROL) != 0, (parameter & MK_SHIFT) != 0, false};
	}

	core::recti desktop_bounds(const bool work_area)
	{
		RECT window_rect{};
		const auto hwnd = app_wnd();
		if (hwnd) GetWindowRect(hwnd, &window_rect);
		else window_rect = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
		const auto monitor = MonitorFromRect(&window_rect, MONITOR_DEFAULTTONEAREST);
		MONITORINFO info{sizeof(info)};
		if (monitor && GetMonitorInfoW(monitor, &info))
			return {work_area ? info.rcWork.left : info.rcMonitor.left,
			        work_area ? info.rcWork.top : info.rcMonitor.top,
			        work_area ? info.rcWork.right : info.rcMonitor.right,
			        work_area ? info.rcWork.bottom : info.rcMonitor.bottom};
		if (work_area && SystemParametersInfoW(SPI_GETWORKAREA, 0, &window_rect, 0))
			return {window_rect.left, window_rect.top, window_rect.right, window_rect.bottom};
		return {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
	}
}

namespace
{

	std::string command_line_without_executable()
	{
		const auto raw = std::wstring(GetCommandLineW());
		size_t pos = 0;
		const auto whitespace = [](const wchar_t value)
		{
			return value == L' ' || value == L'\t';
		};
		while (pos < raw.size() && whitespace(raw[pos])) ++pos;
		if (pos < raw.size() && raw[pos] == L'\"')
		{
			++pos;
			while (pos < raw.size() && raw[pos] != L'\"') ++pos;
			if (pos < raw.size()) ++pos;
		}
		else
		{
			while (pos < raw.size() && !whitespace(raw[pos])) ++pos;
		}
		while (pos < raw.size() && whitespace(raw[pos])) ++pos;
		return core::utf16_to_utf8(std::wstring_view(raw).substr(pos));
	}

	void set_dpi_awareness()
	{
		using set_process_dpi_awareness = HRESULT(WINAPI*)(int);
		const auto module = LoadLibraryW(L"shcore.dll");
		if (!module) return;
		const auto set = reinterpret_cast<set_process_dpi_awareness>(GetProcAddress(module, "SetProcessDpiAwareness"));
		if (set) set(2); // PROCESS_PER_MONITOR_DPI_AWARE; the manifest may already have selected a newer mode.
		FreeLibrary(module);
	}

	int run_message_loop()
	{
		if (!current_state) return 0;
		// Keep the old five-times-per-second cadence alive before the first frame can choose a
		// more specific delay - unless init already chose one. This also arms the fallback tick
		// used by native modal loops.
		if (!current_state->frame_delay_chosen) current_state->set_delay(default_frame_delay_ms);
		MSG ignored{};
		PeekMessageW(&ignored, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
		while (!platform::is_closing() && !current_state->closed)
		{
			current_state->rebuild_events();
			const auto count = static_cast<DWORD>(current_state->event_handles.size());
			const auto result = MsgWaitForMultipleObjectsEx(count, current_state->event_handles.data(), INFINITE,
			                                                QS_ALLINPUT, MWMO_ALERTABLE | MWMO_INPUTAVAILABLE);
			if (result == WAIT_FAILED) return -1;
			if (result != WAIT_IO_COMPLETION && result >= WAIT_OBJECT_0 && result < WAIT_OBJECT_0 + count)
				dispatch_app_event(static_cast<size_t>(result - WAIT_OBJECT_0));
			// Drain input after every wake. A frame timer that wins repeatedly must not starve messages, nor
			// input that keeps arriving the idle work.
			if (!platform::is_closing())
				pump_messages([](MSG& message) { return pre_translate(message); }, message_budget_us);
			run_idle();
		}
		return quit_code;
	}

	bool pump_message_events()
	{
		if (!current_state) return false;
		pump_messages([](MSG& message) { return pre_translate(message); });
		// An application running its own loop waits on no timer, so the frames asked for are served here.
		if (!platform::is_closing() && current_state && !current_state->closed) current_state->frame_tick_if_due();
		return !platform::is_closing() && !current_state->closed;
	}

	bool modal_filter_message(MSG& message, platform::modal_filter* filter)
	{
		if (!filter) return false;
		switch (message.message)
		{
		case WM_KEYDOWN:
		case WM_SYSKEYDOWN:
			return filter->key_down &&
			       filter->key_down(static_cast<platform::key>(message.wParam), platform::current_key_state());
		case WM_KEYUP:
		case WM_SYSKEYUP:
			// A drawn menu owns the keyboard for the duration of its modal loop. Its key-down handler
			// has already acted, so no release leaks to the host; the filter may pass it on.
			if (filter->key_up)
				filter->key_up(static_cast<platform::key>(message.wParam), platform::current_key_state());
			return true;
		case WM_CHAR:
		case WM_SYSCHAR:
		case WM_DEADCHAR:
		case WM_SYSDEADCHAR:
			// Nor does a typed character.
			return true;
		case WM_LBUTTONDOWN:
		case WM_RBUTTONDOWN:
		case WM_MBUTTONDOWN:
		case WM_XBUTTONDOWN:
		case WM_LBUTTONDBLCLK:
		case WM_RBUTTONDBLCLK:
		case WM_MBUTTONDBLCLK:
		case WM_XBUTTONDBLCLK:
		case WM_NCLBUTTONDOWN:
		case WM_NCRBUTTONDOWN:
		case WM_NCMBUTTONDOWN:
		case WM_NCXBUTTONDOWN:
		case WM_NCLBUTTONDBLCLK:
		case WM_NCRBUTTONDBLCLK:
		case WM_NCMBUTTONDBLCLK:
		{
			const bool nonclient = message.message == WM_NCLBUTTONDOWN || message.message == WM_NCRBUTTONDOWN ||
			                       message.message == WM_NCMBUTTONDOWN || message.message == WM_NCXBUTTONDOWN ||
			                       message.message == WM_NCLBUTTONDBLCLK || message.message == WM_NCRBUTTONDBLCLK ||
			                       message.message == WM_NCMBUTTONDBLCLK;
			POINT point{GET_X_LPARAM(message.lParam), GET_Y_LPARAM(message.lParam)};
			if (auto* target = platform_window_from_native(message.hwnd))
			{
				if (!nonclient) ClientToScreen(message.hwnd, &point);
				return filter->pointer_down && filter->pointer_down(*target, {point.x, point.y});
			}
			// A click on a foreign window is outside every popup owned by this process.
			if (filter->activation_lost) filter->activation_lost();
			return true;
		}
		case WM_ACTIVATEAPP:
			if (!message.wParam && filter->activation_lost) filter->activation_lost();
			return false;
		case WM_ACTIVATE:
			if (LOWORD(message.wParam) == WA_INACTIVE && filter->activation_lost) filter->activation_lost();
			return false;
		default: return false;
		}
	}

	int run_modal(const core::function_ref<bool()> done, platform::modal_filter* filter, const uint32_t timeout_ms)
	{
		if (!current_state) return done();
		const auto deadline = timeout_ms == UINT32_MAX ? UINT64_MAX : GetTickCount64() + timeout_ms;
		while (!platform::is_closing() && !done())
		{
			current_state->rebuild_events();
			DWORD wait_ms = INFINITE;
			if (deadline != UINT64_MAX)
			{
				const auto now = GetTickCount64();
				if (now >= deadline) return false;
				wait_ms = static_cast<DWORD>(std::min<uint64_t>(deadline - now, INFINITE - 1ull));
			}
			const auto count = static_cast<DWORD>(current_state->event_handles.size());
			const auto result = MsgWaitForMultipleObjectsEx(count, current_state->event_handles.data(), wait_ms,
			                                                QS_ALLINPUT, MWMO_ALERTABLE | MWMO_INPUTAVAILABLE);
			if (result == WAIT_TIMEOUT || result == WAIT_FAILED) return false;
			if (result != WAIT_IO_COMPLETION && result >= WAIT_OBJECT_0 && result < WAIT_OBJECT_0 + count)
				dispatch_app_event(static_cast<size_t>(result - WAIT_OBJECT_0));

			// Within the same budget as the main loop, so a drag inside a popup does not hold the idle work either.
			const auto started_us = core::now_us();
			MSG message{};
			while (!platform::is_closing() && !done() && core::now_us() - started_us < message_budget_us &&
			       PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
			{
				if (message.message == WM_QUIT)
				{
					quit_code = static_cast<int>(message.wParam);
					platform::detail::set_closing(true);
					if (current_state) current_state->closed = true;
					continue;
				}
				if (dispatch_platform_message(message)) continue;
				if (modal_filter_message(message, filter)) continue;
				// A tracked drawn menu treats a right release inside one of its popups as a left
				// release, matching the native menu convention. An outside right-down already ended
				// the modal session, so this is only reached for a popup target.
				if (filter && message.message == WM_RBUTTONUP && platform_window_from_native(message.hwnd))
					message.message = WM_LBUTTONUP;
				if (pre_translate(message)) continue;
				dispatch_message(message);
			}
			run_idle();
		}
		return !platform::is_closing() && done();
	}

}
namespace platform
{
	core::color32 system_color_value(const system_color c)
	{
		switch (c)
		{
		case system_color::window: return static_cast<core::color32>(GetSysColor(COLOR_WINDOW));
		case system_color::window_text: return static_cast<core::color32>(GetSysColor(COLOR_WINDOWTEXT));
		case system_color::desktop: return static_cast<core::color32>(GetSysColor(COLOR_DESKTOP));
		case system_color::button_face: return static_cast<core::color32>(GetSysColor(COLOR_BTNFACE));
		case system_color::button_text: return static_cast<core::color32>(GetSysColor(COLOR_BTNTEXT));
		case system_color::highlight: return static_cast<core::color32>(GetSysColor(COLOR_HIGHLIGHT));
		case system_color::highlight_text: return static_cast<core::color32>(GetSysColor(COLOR_HIGHLIGHTTEXT));
		case system_color::gray_text: return static_cast<core::color32>(GetSysColor(COLOR_GRAYTEXT));
		case system_color::scrollbar: return static_cast<core::color32>(GetSysColor(COLOR_SCROLLBAR));
		}
		return 0;
	}

	desktop_appearance system_appearance()
	{
		desktop_appearance result;
		HIGHCONTRASTW contrast{sizeof(contrast)};
		result.high_contrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, contrast.cbSize, &contrast, 0) != FALSE &&
		                       (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
		// The applications' preference, not SystemUsesLightTheme, which is the taskbar's. A system that keeps
		// neither - Windows before 10 - is light.
		DWORD light = 1;
		DWORD size = sizeof(light);
		if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
		                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) == ERROR_SUCCESS)
			result.dark = light == 0;
		return result;
	}

	int run(app& application, const int argc, char** argv)
	{
		(void)argc;
		(void)argv;
		platform::detail::set_task_shutdown_bounded(true);
		get_resource_instance = GetModuleHandleW(nullptr);
		set_ui_thread();
		start_log();
		// For the whole of the run, teardown too. Held by a Store package as well, which writes no report but tells the
		// application, for what it keeps of a crash.
		const crash_reporter crash_reports;
		detail::set_closing(false);
		ui_accepting = true;
		quit_code = 0;
		last_mouse_move = 0;
		note_user_action();
		g_platform_app = &application;
		g_process_events = &application;
		std::unique_ptr<app_state> state;
		bool finalized = false;
		std::vector<core::move_only_function<void()>> hooks;
		const auto finalize = [&]
		{
			if (finalized) return;
			{
				std::scoped_lock lock(ui_task_mutex);
				ui_accepting = false;
				for (auto& task : ui_tasks)
					if (task.completed) task.completed->set();
				ui_tasks.clear();
			}
			ui_task_ready.notify_all();
			if (current_state)
			{
				current_state->close();
				hooks = std::move(current_state->shutdown_hooks);
			}
			unregister_restart();
			current_state = nullptr;
			set_ui_thread_wait(nullptr);
			set_app_window_enabled_sync(nullptr);
			g_process_events = nullptr;
			g_platform_app = nullptr;
			application.final_exit();
			for (auto& hook : pending_shutdown_hooks) hooks.emplace_back(std::move(hook));
			pending_shutdown_hooks.clear();
			for (auto& hook : hooks)
				if (hook) hook();
			finalized = true;
		};
		const core::scope_exit finish([&]
		{
			finalize();
			close_log();
		});

		try
		{
			if (!application.pre_init()) return 0;
			set_dpi_awareness();
			core::set_thread_description("main");

			WSADATA wsa_data{};
			if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0)
			{
				show_fatal_error(text().error_winsock_failed);
				return 0;
			}
			const core::scope_exit cleanup_winsock([] { WSACleanup(); });

			const auto command_line = command_line_without_executable();
			const auto hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
			if (FAILED(hr))
			{
				show_fatal_error(text().error_ole_failed);
				return 0;
			}
			const core::scope_exit cleanup_com([] { CoUninitialize(); });
			const auto ole_hr = OleInitialize(nullptr);
			if (FAILED(ole_hr))
			{
				show_fatal_error(text().error_ole_failed);
				return 0;
			}
			const core::scope_exit cleanup_ole([] { OleUninitialize(); });
			// finalise is declared after the COM/OLE guards, so its guard runs first on every return.
			const core::scope_exit finalize_before_ole([&]
			{
				finalize();
				state.reset();
			});

			state = std::make_unique<app_state>(application);
			{
				// Tasks queued before the task window existed get their tokens now, in their order.
				std::scoped_lock lock(ui_task_mutex);
				current_state = state.get();
				if (current_state->task_window)
					for (size_t i = 0; i < ui_tasks.size(); ++i)
						if (PostMessageW(current_state->task_window, wm_platform_run_ui, 0, 0) == FALSE) break;
			}
			current_state->shutdown_hooks = std::move(pending_shutdown_hooks);
			set_ui_thread_wait(ui_thread_wait_callback);
			set_app_window_enabled_sync(sync_app_window_enabled);

			if (application.parse_command_line(command_line))
			{
				platform::detail::set_task_shutdown_bounded(false);
				setup_headless_console();
				return application.run_console_mode();
			}

			// Claimed before anything can print: from here stdout carries the protocol and nothing else.
			std::unique_ptr<platform::detail::agent_session> agent;
			const core::scope_exit end_agent([] { platform::detail::end_agent_session(); });

			if (const auto server = application.agent_server())
			{
				agent = platform::detail::start_agent_session(server);

				if (!agent)
				{
					show_fatal_error("An agent session is served on stdin and stdout, and this process has neither");
					return 1;
				}
			}

#if defined(_M_IX86) || defined(_M_X64)
			if (!core::sse2_supported)
			{
				show_fatal_error(text().error_sse2_needed);
				return 0;
			}
#endif
			if (!IsWindows7OrGreater())
			{
				show_fatal_error(text().error_unsupported_os);
				return 0;
			}

			// A false result means settings were unavailable, not that the process must silently exit.
			application.load_settings(settings());
			int exit_code = 0;
			if (application.init(command_line))
			{
				show_app_windows();

				// An agent session is its client's to restart, with the pipes Windows would not give a restarted one.
				if (agent) agent->start_reading();
				else setup_restart(application.restart_command_line());

				exit_code = application.owns_loop() ? application.main_loop() : run_message_loop();
			}
			else
			{
				exit_code = quit_code;
			}
			if (agent) agent->stop();
			application.exit();
			return exit_code;
		}
		catch (const std::exception& error)
		{
			core::log(__FUNCTION__, error.what());
			show_fatal_error(error.what());
			return -1;
		}
		catch (...)
		{
			show_fatal_error("Unhandled exception");
			return -1;
		}
	}

	bool pump_events()
	{
		return pump_message_events();
	}

	void quit(const int exit_code)
	{
		quit_code = exit_code;
		detail::set_closing(true);
		detail::event_exit.set();
		detail::process_closing();
		PostQuitMessage(exit_code);
	}

	void queue_idle()
	{
		if (current_state) current_state->idle_event.set();
	}

	void set_frame_delay(const std::chrono::milliseconds delay)
	{
		if (!current_state) return;
		current_state->frame_delay_chosen = true;
		current_state->set_delay(static_cast<int>(std::clamp<int64_t>(delay.count(), 0, INT32_MAX)));
	}

	bool request_frame(core::move_only_function<void()> frame)
	{
		if (!current_state || current_state->closed || !frame) return false;
		current_state->frame_requests.push_back(std::move(frame));
		current_state->arm_timer();
		return true;
	}

	void monitor_folders(const std::vector<watched_folder>& folders)
	{
		if (current_state) current_state->monitor_folders(folders);
	}

	void enable_screen_saver(const bool enable)
	{
		if (current_state) current_state->enable_screen_saver(enable);
		else
			SetThreadExecutionState(enable ? ES_CONTINUOUS
			                               : (ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED));
	}

	void show_progress(const int64_t done, const int64_t total)
	{
		if (current_state) current_state->show_progress(done, total);
	}

	void end_progress()
	{
		if (current_state) current_state->end_progress();
	}

	bool run_ui(core::move_only_function<void()> task)
	{
		return post_ui_task(std::move(task));
	}

	void send_system_event(const os_event_type event)
	{
		if (!current_state) return;
		if (GetCurrentThreadId() == current_state->ui_thread)
		{
			const dispatch_scope dispatching;
			current_state->app.system_event(event);
			return;
		}
		core::thread_event completed(false, false);
		const auto queued = post_ui_task([event]
		{
			if (current_state) current_state->app.system_event(event);
		}, &completed);
		if (queued) WaitForSingleObject(static_cast<HANDLE>(completed._h), INFINITE);
	}

	void add_shutdown_hook(core::move_only_function<void()> hook)
	{
		if (!hook) return;
		if (current_state) current_state->shutdown_hooks.emplace_back(std::move(hook));
		else pending_shutdown_hooks.emplace_back(std::move(hook));
	}

	bool run_modal_loop(const core::function_ref<bool()> done, modal_filter* filter,
	                    const std::chrono::milliseconds timeout)
	{
		return run_modal(done, filter, detail::backend_ms(timeout)) != 0;
	}
}

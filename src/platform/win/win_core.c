// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows backend's core: the process made ready - per-monitor DPI, COM and OLE, the window class and the
// hidden window that hears what no application window does - the loop's wait, which is one MsgWaitForMultipleObjectsEx
// over a wake event and a high-resolution timer, and the message dispatch that goes with it. It is fenced: it calls the
// system.

#include "win_internal.h"

#include "libdesktop/draw/text_dwrite.h"

#include <inttypes.h>
#include <ole2.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include <wtsapi32.h>

win_state win;

/* Guards win.wake across pf_native_wake (any thread) and pf_native_end_run (loop thread). Kept outside win_state so
   memset(&win, 0, ...) never clears a mutex while another thread may lock it. */
static sys_mutex win_wake_lock;

/* ---- Helpers ----------------------------------------------------------------------------------------------------- */

ld_rect win_rect(RECT r)
{
	ld_rect out;
	out.left = r.left;
	out.top = r.top;
	out.right = r.right;
	out.bottom = r.bottom;
	return out;
}

RECT win_to_rect(ld_rect r)
{
	RECT out;
	out.left = r.left;
	out.top = r.top;
	out.right = r.right;
	out.bottom = r.bottom;
	return out;
}

wchar_t* win_widen(dd_arena* arena, dd_string text)
{
	const int needed = text.len == 0 ? 0 : MultiByteToWideChar(CP_UTF8, 0, (const char*)text.p, (int)text.len, NULL, 0);
	wchar_t* out = (wchar_t*)dd_arena_alloc(arena, ((size_t)needed + 1) * sizeof(wchar_t), sizeof(wchar_t));
	if (out == NULL)
	{
		return NULL;
	}
	if (needed > 0)
	{
		MultiByteToWideChar(CP_UTF8, 0, (const char*)text.p, (int)text.len, out, needed);
	}
	out[needed] = 0;
	return out;
}

win_wide win_wide_cstr(const wchar_t* text)
{
	win_wide w;
	w.p = text;
	w.len = text != NULL ? wcslen(text) : 0;
	return w;
}

dd_string win_narrow(dd_arena* arena, win_wide wide)
{
	dd_string none;
	none.p = NULL;
	none.len = 0;
	if (wide.p == NULL || wide.len == 0 || wide.len > INT32_MAX)
	{
		return none;
	}
	const wchar_t* text = wide.p;
	const int length = (int)wide.len;
	const int needed = WideCharToMultiByte(CP_UTF8, 0, text, length, NULL, 0, NULL, NULL);
	if (needed <= 0)
	{
		return none;
	}
	uint8_t* out = (uint8_t*)dd_arena_alloc(arena, (size_t)needed + 1, 1);
	if (out == NULL)
	{
		return none;
	}
	WideCharToMultiByte(CP_UTF8, 0, text, length, (char*)out, needed, NULL, NULL);
	out[needed] = 0;
	dd_string result;
	result.p = out;
	result.len = (size_t)needed;
	return result;
}

bool win_is_windows_11(void)
{
	return win.win11;
}

pf_native* win_native_of(HWND hwnd)
{
	if (hwnd == NULL)
	{
		return NULL;
	}
	if (GetWindowLongPtrW(hwnd, GWLP_WNDPROC) != (LONG_PTR)win_window_proc)
	{
		return NULL;
	}
	return (pf_native*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
}

void win_arena(dd_arena* arena, size_t chunk)
{
	dd_arena_init_growable(arena, pf_core_alloc(), chunk);
}

uint32_t win_report(pf_native* native, const pf_event* event)
{
	if (native != NULL && (native->dead || native->window == NULL))
	{
		return 0;
	}
	return pf_core_event(native != NULL ? native->window : NULL, event);
}

/* ---- Starting and ending a run ----------------------------------------------------------------------------------- */

typedef LONG(WINAPI* rtl_get_version_fn)(PRTL_OSVERSIONINFOW);
typedef BOOL(WINAPI* set_dpi_context_fn)(DPI_AWARENESS_CONTEXT);
typedef HRESULT(WINAPI* set_dpi_awareness_fn)(int);
typedef HRESULT(WINAPI* set_app_id_fn)(PCWSTR);

static void read_version(void)
{
	HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
	rtl_get_version_fn get = ntdll != NULL ? (rtl_get_version_fn)GetProcAddress(ntdll, "RtlGetVersion") : NULL;
	RTL_OSVERSIONINFOW info;
	memset(&info, 0, sizeof info);
	info.dwOSVersionInfoSize = sizeof info;
	if (get != NULL && get(&info) == 0)
	{
		win.build = info.dwBuildNumber;
		win.win11 = info.dwMajorVersion > 10 || (info.dwMajorVersion == 10 && info.dwBuildNumber >= 22000);
		/* "Windows 11 10.0.26100": the product as people name it, and the number the system gives it. */
		const int length = snprintf(win.description, sizeof win.description,
		                            "Windows %s %" PRIu32 ".%" PRIu32 ".%" PRIu32, win.win11 ? "11" : "10",
		                            (uint32_t)info.dwMajorVersion, (uint32_t)info.dwMinorVersion,
		                            (uint32_t)info.dwBuildNumber);
		if (length < 0)
		{
			win.description[0] = 0;
		}
	}
}

static void set_dpi_awareness(void)
{
	HMODULE user32 = GetModuleHandleW(L"user32.dll");
	set_dpi_context_fn set_context = user32 != NULL
	                                     ? (set_dpi_context_fn)GetProcAddress(user32, "SetProcessDpiAwarenessContext")
	                                     : NULL;
	/* A manifest may have chosen already; the call then fails, and the choice stands. */
	if (set_context != NULL)
	{
		(void)set_context(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
		return;
	}
	HMODULE shcore = LoadLibraryW(L"shcore.dll");
	if (shcore == NULL)
	{
		return;
	}
	set_dpi_awareness_fn set = (set_dpi_awareness_fn)GetProcAddress(shcore, "SetProcessDpiAwareness");
	if (set != NULL)
	{
		(void)set(2);
	}
	FreeLibrary(shcore);
}

/* The class's name from the application's: its lower-case letters and digits, so two applications' classes differ. */
static void class_names(const pf_config* config)
{
	static const wchar_t prefix[] = L"libdesktop_next_";
	wchar_t* out = win.class_name;
	size_t n = 0;
	for (; prefix[n] != 0; ++n)
	{
		out[n] = prefix[n];
	}
	for (size_t i = 0; i < config->name.len && n < 60; ++i)
	{
		const uint8_t c = config->name.p[i];
		if (c >= 'A' && c <= 'Z')
		{
			out[n++] = (wchar_t)(c - 'A' + 'a');
		}
		else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
		{
			out[n++] = (wchar_t)c;
		}
	}
	out[n] = 0;
}

static dd_status make_sink(void)
{
	WNDCLASSEXW klass;
	memset(&klass, 0, sizeof klass);
	klass.cbSize = sizeof klass;
	klass.lpfnWndProc = win_sink_proc;
	klass.hInstance = win.instance;
	wcscpy_s(win.sink_class, sizeof win.sink_class / sizeof win.sink_class[0], win.class_name);
	wcscat_s(win.sink_class, sizeof win.sink_class / sizeof win.sink_class[0], L"_sink");
	klass.lpszClassName = win.sink_class;
	if (RegisterClassExW(&klass) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
	{
		return DD_IO;
	}
	/* A top-level window that is never shown, not a message-only one: only a top-level window is sent the broadcasts -
	   a setting changed, the screens, the power, the session. */
	win.sink = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, win.sink_class, L"", WS_POPUP, 0, 0, 0, 0, NULL,
	                           NULL, win.instance, NULL);
	return win.sink != NULL ? DD_OK : DD_IO;
}

/* Hand over completed dialogs and drags, and recover a lost device. */
static void win_pass(const uint64_t now_ns)
{
	win_drag_pass();
	win_dialogs_pass();
	win_gpu_prepare_present(now_ns);
}

/* The shell cloaks the windows of a desktop left and uncloaks those of the one gone to, and sends them no message: a
   window's own state is read again, and a frame owed is drawn once it can be seen. The system calls this from the
   loop's own wait. */
static void CALLBACK heard_cloak(HWINEVENTHOOK hook, DWORD id, HWND hwnd, LONG object, LONG child, DWORD thread,
                                 DWORD time)
{
	(void)hook;
	(void)id;
	(void)child;
	(void)thread;
	(void)time;
	/* Another process's window may have a procedure at the address of this one's: only the loop's own are looked at. */
	const bool own = object == OBJID_WINDOW && hwnd != NULL &&
	                 GetWindowThreadProcessId(hwnd, NULL) == GetCurrentThreadId();
	pf_native* native = own ? win_native_of(hwnd) : NULL;
	if (native != NULL)
	{
		pf_event event;
		memset(&event, 0, sizeof event);
		event.kind = PF_EV_EXPOSE;
		(void)win_report(native, &event);
	}
}

dd_status pf_native_begin_run(pf_native_begin* begin)
{
	memset(&win, 0, sizeof win);
	win.instance = GetModuleHandleW(NULL);
	read_version();
	set_dpi_awareness();
	win.gpu_allowed = begin->render != PF_RENDER_SOFTWARE;

	const pf_config* config = begin->config;
	class_names(config);
	{
		uint8_t storage[2048];
		dd_arena temp;
		dd_arena_init(&temp, dd_slice_u8_make(storage, sizeof storage));
		if (config->app_id.len != 0)
		{
			const wchar_t* id = win_widen(&temp, config->app_id);
			HMODULE shell32 = GetModuleHandleW(L"shell32.dll");
			set_app_id_fn set_id = shell32 != NULL
			                           ? (set_app_id_fn)GetProcAddress(shell32,
			                                                           "SetCurrentProcessExplicitAppUserModelID")
			                           : NULL;
			if (id != NULL && set_id != NULL)
			{
				(void)set_id(id);
			}
		}
		const wchar_t* title = win_widen(&temp, config->name);
		if (title != NULL)
		{
			wcsncpy_s(win.title, sizeof win.title / sizeof win.title[0], title, _TRUNCATE);
		}
	}

	/* OLE, which is COM too: apartment-threaded, as drag and drop and the clipboard need. A host that made COM
	   multithreaded first keeps its choice, and what needs OLE answers DD_UNSUPPORTED. */
	const HRESULT ole = OleInitialize(NULL);
	win.com_up = SUCCEEDED(ole);

	win.icon_big = (HICON)LoadImageW(win.instance, MAKEINTRESOURCEW(1), IMAGE_ICON, 64, 64, 0);
	win.icon_small = (HICON)LoadImageW(win.instance, MAKEINTRESOURCEW(1), IMAGE_ICON, 32, 32, 0);
	HANDLE wake = CreateEventW(NULL, FALSE, FALSE, NULL);
	sys_mutex_lock_exclusive(&win_wake_lock);
	win.wake = wake;
	sys_mutex_unlock_exclusive(&win_wake_lock);
	win.timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
	if (win.timer == NULL)
	{
		win.timer = CreateWaitableTimerW(NULL, FALSE, NULL);
	}
	win.message_taskbar_created = RegisterWindowMessageW(L"TaskbarButtonCreated");
	win_cursors_make();

	dd_status status = win.wake != NULL ? win_class_register() : DD_IO;
	if (status == DD_OK)
	{
		status = make_sink();
	}
	if (status != DD_OK)
	{
		/* The run ends here, before a window: what the application has of why is the log's. */
		sys_log_write(pf_log(), SYS_LOG_MESSAGE, dd_string_cstr("pf_native_begin_run"),
		              dd_string_cstr(
						  "the window classes or the hidden window for the system's messages could not be made"));
		pf_native_end_run();
		return status;
	}
	WTSRegisterSessionNotification(win.sink, NOTIFY_FOR_THIS_SESSION);
	/* Every process's, since the shell cloaks a window from its own. */
	win.cloak_hook = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, NULL, heard_cloak, 0, 0,
	                                 WINEVENT_OUTOFCONTEXT);
	win_clipboard_attach(win.sink);
	win_shell_attach(win.sink);
	win.begun = true;
	win.dark = pf_system_appearance().dark;

	/* The families Windows' windows draw in where the application names none. */
	begin->fonts.text = dd_string_cstr("Calibri, Segoe UI");
	begin->fonts.code = dd_string_cstr("Consolas, Cascadia Mono");
	begin->fonts.icons = dd_string_cstr("Segoe Fluent Icons, Segoe MDL2 Assets");
	begin->encode_png = win_encode_png;
	begin->pass = win_pass;
	/* Times are written as the user's locale writes them. */
	begin->format_time = win_format_time;
	return DD_OK;
}

void pf_native_end_run(void)
{
	win_drag_end();
	/* A file dialog still showing has lost its owner: it is waited for, and its answer dropped, before the wake its
	   thread would set goes. */
	win_dialogs_end();
	if (win.cloak_hook != NULL)
	{
		UnhookWinEvent(win.cloak_hook);
		win.cloak_hook = NULL;
	}
	if (win.sink != NULL)
	{
		win_shell_detach(win.sink);
		win_clipboard_detach(win.sink);
		WTSUnRegisterSessionNotification(win.sink);
		DestroyWindow(win.sink);
		win.sink = NULL;
	}
	win_gpu_end();
	win_class_unregister();
	UnregisterClassW(win.sink_class, win.instance);
	win_cursors_free();
	if (win.timer != NULL)
	{
		CloseHandle(win.timer);
	}
	sys_mutex_lock_exclusive(&win_wake_lock);
	HANDLE wake = win.wake;
	win.wake = NULL;
	sys_mutex_unlock_exclusive(&win_wake_lock);
	if (wake != NULL)
	{
		CloseHandle(wake);
	}
	win.timer = NULL;
	if (win.icon_big != NULL)
	{
		DestroyIcon(win.icon_big);
	}
	if (win.icon_small != NULL)
	{
		DestroyIcon(win.icon_small);
	}
	win.icon_big = NULL;
	win.icon_small = NULL;
	if (win.com_up)
	{
		OleUninitialize();
	}
	win.com_up = false;
	win.appearance_known = false;
	memset(&win.last_appearance, 0, sizeof win.last_appearance);
	win.begun = false;
}

dd_status pf_native_args(dd_arena* arena, dd_view_string* out)
{
	int argc = 0;
	wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (argv == NULL)
	{
		return DD_IO;
	}
	dd_string* items = (dd_string*)dd_arena_array(arena, (size_t)argc, sizeof(dd_string), 8);
	if (items == NULL && argc != 0)
	{
		LocalFree(argv);
		return DD_NO_MEMORY;
	}
	for (int i = 0; i < argc; ++i)
	{
		items[i] = win_narrow(arena, win_wide_cstr(argv[i]));
	}
	LocalFree(argv);
	out->p = items;
	out->len = (size_t)argc;
	return DD_OK;
}

dd_status pf_native_run_loop(void)
{
	return DD_UNSUPPORTED;
}

dd_status pf_native_text_host(draw_text_host* host)
{
	return draw_dwrite_host_create(pf_core_alloc(), host);
}

void pf_native_text_host_free(draw_text_host* host)
{
	draw_dwrite_host_destroy(host, pf_core_alloc());
}

/* ---- Waiting and dispatching ------------------------------------------------------------------------------------- */

void pf_native_wake(void)
{
	sys_mutex_lock_exclusive(&win_wake_lock);
	if (win.wake != NULL)
	{
		SetEvent(win.wake);
	}
	sys_mutex_unlock_exclusive(&win_wake_lock);
}

/* Keys are translated by the window procedure, after the window has declined them: a key the window takes types
   nothing. */
static void dispatch_one(MSG* msg)
{
	const bool key_down = msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN;
	if (!key_down || win_native_of(msg->hwnd) == NULL)
	{
		TranslateMessage(msg);
	}
	DispatchMessageW(msg);
}

static void pump(uint64_t budget_ns)
{
	const uint64_t started = sys_monotonic_ns();
	MSG msg;
	while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
	{
		if (msg.message == WM_QUIT)
		{
			win.quit_seen = true;
			win.quit_code = (int)msg.wParam;
			pf_quit(win.quit_code);
			break;
		}
		dispatch_one(&msg);
		if (budget_ns != 0 && sys_monotonic_ns() - started >= budget_ns)
		{
			/* What is left is taken by the next call, which a wait with MWMO_INPUTAVAILABLE does not wait for. */
			break;
		}
	}
}

bool pf_native_wait(uint32_t timeout_ms)
{
	if (win.quit_seen)
	{
		return false;
	}
	if (timeout_ms != 0)
	{
		HANDLE handles[2];
		DWORD count = 0;
		handles[count++] = win.wake;
		DWORD wait = timeout_ms == PF_WAIT_FOREVER ? INFINITE : timeout_ms;
		bool timed = false;
		if (wait != INFINITE && win.timer != NULL)
		{
			/* A high-resolution timer for the deadline: the wait's own is the system tick's, a frame too coarse. */
			LARGE_INTEGER due;
			due.QuadPart = -(LONGLONG)wait * 10000;
			if (SetWaitableTimer(win.timer, &due, 0, NULL, NULL, FALSE))
			{
				handles[count++] = win.timer;
				wait = INFINITE;
				timed = true;
			}
		}
		MsgWaitForMultipleObjectsEx(count, handles, wait, QS_ALLINPUT, MWMO_ALERTABLE | MWMO_INPUTAVAILABLE);
		if (timed)
		{
			CancelWaitableTimer(win.timer);
		}
	}
	pump((uint64_t)WIN_DISPATCH_BUDGET_US * 1000);
	return !win.quit_seen;
}

/* ---- Showing a failure ------------------------------------------------------------------------------------------- */

void pf_fatal(dd_string text)
{
	/* A run that cannot go on may have no allocator to ask: the message is made on the stack, cut to what fits. */
	static wchar_t storage[4096];
	dd_arena temp;
	dd_arena_init(&temp, dd_slice_of(storage, sizeof storage));
	const size_t most = sizeof storage / sizeof storage[0] / 2 - 1;
	const wchar_t* body = win_widen(&temp, dd_string_make(text.p, text.len < most ? text.len : most));
	MessageBoxW(NULL, body != NULL ? body : L"", win.title[0] != 0 ? win.title : L"Error",
	            MB_OK | MB_ICONERROR | MB_TOPMOST);
}

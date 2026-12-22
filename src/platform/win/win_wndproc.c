// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows backend's window procedure: what each message means to the loop. Keys and typed text, the
// pointer and the wheel, touch and gestures, the input method's composition, focus and activation, size and DPI, the
// drawn caption through WM_NCCALCSIZE and the hit test - the maximise node answers HTMAXBUTTON, so snap layouts work -
// and the hidden window that hears the session's. Every report goes through win_report to pf_core_event. It is fenced:
// it calls the system.

#include "win_internal.h"

#include <dwmapi.h>
#include <imm.h>
#include <math.h>
#include <shellapi.h>
#include <string.h>
#include <wtsapi32.h>

#include <dbt.h>

enum
{
	WM_POINTERWHEEL_ = 0x024e,
	WM_POINTERHWHEEL_ = 0x024f,
	WM_NCUAH_DRAW_CAPTION = 0xae,
	WM_NCUAH_DRAW_FRAME = 0xaf,
	/* The width of the strip of an auto-hidden taskbar a maximised window leaves, so the taskbar can be reached. */
	AUTOHIDE_THICKNESS = 2
};

/* ---- The keyboard ------------------------------------------------------------------------------------------------ */

uint16_t win_modifiers(void)
{
	uint16_t mods = 0;
	if (GetKeyState(VK_SHIFT) < 0)
	{
		mods |= PF_MOD_SHIFT;
	}
	if (GetKeyState(VK_CONTROL) < 0)
	{
		mods |= PF_MOD_CTRL;
	}
	if (GetKeyState(VK_MENU) < 0)
	{
		mods |= PF_MOD_ALT;
	}
	if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0)
	{
		mods |= PF_MOD_META;
	}
	return mods;
}

/* Whether a key-down with Ctrl and Alt held types a character on the keyboard's layout: AltGr, which Windows reports as
   Ctrl+Alt, rather than a Ctrl+Alt shortcut. Flag 4 keeps ToUnicodeEx from consuming a pending dead key, so asking
   leaves what TranslateMessage then types unchanged. */
static bool types_with_alt_graph(WPARAM key, LPARAM lparam)
{
	BYTE state[256];
	memset(state, 0, sizeof state);
	if (!GetKeyboardState(state))
	{
		return false;
	}
	if ((state[VK_CONTROL] & 0x80) == 0 || (state[VK_MENU] & 0x80) == 0)
	{
		return false;
	}
	wchar_t typed[8];
	memset(typed, 0, sizeof typed);
	const UINT scan = (UINT)((lparam >> 16) & 0xff);
	const int count = ToUnicodeEx((UINT)key, scan, state, typed, (int)(sizeof typed / sizeof typed[0]), 4,
	                              GetKeyboardLayout(0));
	/* A negative count is a dead key, which types the character the next key completes. */
	return count < 0 || (count > 0 && typed[0] >= L' ' && typed[0] != 0x7f);
}

/* ---- Reports ----------------------------------------------------------------------------------------------------- */

static uint32_t report_input(pf_native* n, const pf_input* in)
{
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_INPUT;
	e.input = *in;
	return win_report(n, &e);
}

static uint32_t report_simple(pf_native* n, pf_event_kind kind, bool flag)
{
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = (uint32_t)kind;
	e.flag = flag;
	return win_report(n, &e);
}

static void report_system(uint32_t what)
{
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_SYSTEM;
	e.value = what;
	win_report(NULL, &e);
}

static void report_expose(pf_native* n, ld_rect rect)
{
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_EXPOSE;
	e.rect = rect;
	win_report(n, &e);
}

/* ---- Typed text -------------------------------------------------------------------------------------------------- */

static void report_text(pf_native* n, const win_wide text)
{
	uint8_t utf8[16];
	const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.p, (int)text.len, (char*)utf8, (int)sizeof utf8, NULL, NULL);
	if (bytes <= 0)
	{
		return;
	}
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = PF_IN_TEXT;
	in.text.p = utf8;
	in.text.len = (size_t)bytes;
	report_input(n, &in);
}

static void handle_char(pf_native* n, wchar_t value)
{
	wchar_t text[2];
	size_t length = 0;
	if (value >= 0xd800 && value <= 0xdbff)
	{
		n->high_surrogate = value;
		return;
	}
	if (value >= 0xdc00 && value <= 0xdfff)
	{
		if (n->high_surrogate != 0)
		{
			text[0] = n->high_surrogate;
			text[1] = value;
			length = 2;
		}
		n->high_surrogate = 0;
	}
	else
	{
		n->high_surrogate = 0;
		if (value >= L' ' && value != 0x7f)
		{
			text[0] = value;
			length = 1;
		}
	}
	if (length != 0)
	{
		report_text(n, (win_wide){text, length});
	}
}

/* ---- The input method -------------------------------------------------------------------------------------------- */

/* The bytes UTF-16 text takes as UTF-8. */
static int utf8_length(const win_wide text)
{
	if (text.len == 0)
	{
		return 0;
	}
	return WideCharToMultiByte(CP_UTF8, 0, text.p, (int)text.len, NULL, 0, NULL, NULL);
}

static void report_compose(pf_native* n, const dd_string text, int caret, int clause)
{
	pf_event e;
	memset(&e, 0, sizeof e);
	e.kind = PF_EV_INPUT;
	e.input.kind = PF_IN_COMPOSE;
	e.input.text = text;
	e.input.dx = caret;
	e.input.dy = clause;
	win_report(n, &e);
}

/* The composition string and what the converter is working on, in UTF-8 byte offsets of the string. */
static LRESULT handle_ime_composition(pf_native* n, LPARAM lparam)
{
	if (lparam == 0)
	{
		report_compose(n, dd_string_make(NULL, 0), 0, 0);
		return 0;
	}
	HIMC himc = ImmGetContext(n->hwnd);
	if (himc == NULL)
	{
		return DefWindowProcW(n->hwnd, WM_IME_COMPOSITION, 0, lparam);
	}
	bool handled = false;
	dd_arena arena;
	win_arena(&arena, 4096);

	if ((lparam & GCS_RESULTSTR) != 0)
	{
		const LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, NULL, 0);
		report_compose(n, dd_string_make(NULL, 0), 0, 0);
		if (bytes > 0)
		{
			wchar_t* wide = (wchar_t*)dd_arena_alloc(&arena, (size_t)bytes + 2, sizeof(wchar_t));
			if (wide != NULL && ImmGetCompositionStringW(himc, GCS_RESULTSTR, wide, (DWORD)bytes) > 0)
			{
				const dd_string utf8 = win_narrow(&arena, (win_wide){wide, (size_t)bytes / sizeof(wchar_t)});
				if (utf8.len != 0)
				{
					pf_input in;
					memset(&in, 0, sizeof in);
					in.kind = PF_IN_TEXT;
					in.text = utf8;
					report_input(n, &in);
				}
			}
		}
		handled = true;
	}
	if ((lparam & GCS_COMPSTR) != 0)
	{
		const LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, NULL, 0);
		wchar_t* wide = NULL;
		size_t units = 0;
		if (bytes > 0)
		{
			wide = (wchar_t*)dd_arena_alloc(&arena, (size_t)bytes + 2, sizeof(wchar_t));
			if (wide != NULL)
			{
				const LONG read = ImmGetCompositionStringW(himc, GCS_COMPSTR, wide, (DWORD)bytes);
				units = read > 0 ? (size_t)read / sizeof(wchar_t) : 0;
			}
		}
		dd_string utf8;
		utf8.p = NULL;
		utf8.len = 0;
		int caret = 0;
		int clause = 0;
		if (units != 0)
		{
			utf8 = win_narrow(&arena, (win_wide){wide, units});
			const LONG cursor = ImmGetCompositionStringW(himc, GCS_CURSORPOS, NULL, 0);
			if (cursor >= 0)
			{
				caret = utf8_length((win_wide){wide, (size_t)cursor < units ? (size_t)cursor : units});
			}
			const LONG attr_bytes = ImmGetCompositionStringW(himc, GCS_COMPATTR, NULL, 0);
			if (attr_bytes > 0)
			{
				BYTE* attrs = (BYTE*)dd_arena_alloc(&arena, (size_t)attr_bytes, 1);
				if (attrs != NULL && ImmGetCompositionStringW(himc, GCS_COMPATTR, attrs, (DWORD)attr_bytes) > 0)
				{
					size_t begin = (size_t)attr_bytes;
					size_t end = 0;
					for (size_t i = 0; i < (size_t)attr_bytes; ++i)
					{
						if (attrs[i] != ATTR_TARGET_CONVERTED && attrs[i] != ATTR_TARGET_NOTCONVERTED)
						{
							continue;
						}
						if (begin == (size_t)attr_bytes)
						{
							begin = i;
						}
						end = i + 1;
					}
					if (begin < end)
					{
						const size_t lo = begin < units ? begin : units;
						const size_t hi = end < units ? end : units;
						caret = utf8_length((win_wide){wide, lo});
						clause = utf8_length((win_wide){wide, hi}) - caret;
					}
				}
			}
		}
		report_compose(n, utf8, caret, clause);
		handled = true;
	}
	dd_arena_free(&arena);
	ImmReleaseContext(n->hwnd, himc);
	return handled ? 0 : DefWindowProcW(n->hwnd, WM_IME_COMPOSITION, 0, lparam);
}

/* ---- The pointer ------------------------------------------------------------------------------------------------- */

static uint16_t pointer_mods(WPARAM wparam)
{
	uint16_t mods = win_modifiers();
	if ((wparam & MK_CONTROL) != 0)
	{
		mods |= PF_MOD_CTRL;
	}
	if ((wparam & MK_SHIFT) != 0)
	{
		mods |= PF_MOD_SHIFT;
	}
	return mods;
}

static bool button_of(UINT message, uint8_t* button)
{
	switch (message)
	{
	case WM_LBUTTONDOWN:
	case WM_LBUTTONUP:
	case WM_LBUTTONDBLCLK:
	case WM_NCLBUTTONDOWN:
	case WM_NCLBUTTONUP:
	case WM_NCLBUTTONDBLCLK: *button = PF_BUTTON_LEFT; return true;
	case WM_MBUTTONDOWN:
	case WM_MBUTTONUP:
	case WM_MBUTTONDBLCLK: *button = PF_BUTTON_MIDDLE; return true;
	case WM_RBUTTONDOWN:
	case WM_RBUTTONUP:
	case WM_RBUTTONDBLCLK: *button = PF_BUTTON_RIGHT; return true;
	default: return false;
	}
}

static uint32_t report_pointer(pf_native* n, uint8_t kind, uint8_t button, uint8_t clicks, ld_point at, uint16_t mods)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = kind;
	in.button = button;
	in.clicks = clicks;
	in.at = at;
	in.mods = mods;
	return report_input(n, &in);
}

static void track_leave(pf_native* n, bool nonclient)
{
	if (nonclient ? n->nc_tracking : n->tracking)
	{
		return;
	}
	TRACKMOUSEEVENT track;
	memset(&track, 0, sizeof track);
	track.cbSize = sizeof track;
	track.dwFlags = TME_LEAVE | (nonclient ? TME_NONCLIENT : 0);
	track.hwndTrack = n->hwnd;
	if (!TrackMouseEvent(&track))
	{
		return;
	}
	if (nonclient)
	{
		n->nc_tracking = true;
	}
	else
	{
		n->tracking = true;
	}
}

static ld_point client_point(pf_native* n, LPARAM screen_lparam)
{
	POINT p;
	p.x = GET_X_LPARAM(screen_lparam);
	p.y = GET_Y_LPARAM(screen_lparam);
	ScreenToClient(n->hwnd, &p);
	ld_point out;
	out.x = p.x;
	out.y = p.y;
	return out;
}

static LRESULT handle_wheel(pf_native* n, UINT message, WPARAM wparam, LPARAM lparam)
{
	const bool horizontal = message == WM_MOUSEHWHEEL || message == WM_POINTERHWHEEL_;
	const double detents = (double)(int16_t)HIWORD(wparam) / 120.0;
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = PF_IN_WHEEL;
	in.at = client_point(n, lparam);
	in.mods = pointer_mods(message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL ? LOWORD(wparam) : 0);
	const int32_t pixels = pf_wheel_pixels(n->window, detents);
	/* A wheel turned away from the user moves the content down; a tilt to the right shows what is right of it, so moves
	   the content left. */
	if (horizontal)
	{
		in.dx = -pixels;
	}
	else
	{
		in.dy = pixels;
	}
	if ((report_input(n, &in) & PF_INPUT_HANDLED) != 0)
	{
		return 0;
	}
	return DefWindowProcW(n->hwnd, message, wparam, lparam);
}

/* Two-finger pan is the wheel; a pinch is the wheel with Ctrl, as a notch of the wheel is a fifth of a doubling. */
static void handle_gesture(pf_native* n, LPARAM lparam)
{
	GESTUREINFO info;
	memset(&info, 0, sizeof info);
	info.cbSize = sizeof info;
	HGESTUREINFO gesture = (HGESTUREINFO)lparam;
	if (!GetGestureInfo(gesture, &info))
	{
		CloseGestureInfoHandle(gesture);
		return;
	}
	POINT p;
	p.x = info.ptsLocation.x;
	p.y = info.ptsLocation.y;
	ScreenToClient(n->hwnd, &p);
	ld_point at;
	at.x = p.x;
	at.y = p.y;
	if (info.dwID == GID_PAN)
	{
		if ((info.dwFlags & GF_BEGIN) != 0)
		{
			n->pan_last = at;
		}
		pf_input in;
		memset(&in, 0, sizeof in);
		in.kind = PF_IN_WHEEL;
		in.at = at;
		in.dx = at.x - n->pan_last.x;
		in.dy = at.y - n->pan_last.y;
		n->pan_last = at;
		if (in.dx != 0 || in.dy != 0)
		{
			report_input(n, &in);
		}
	}
	else if (info.dwID == GID_ZOOM)
	{
		if ((info.dwFlags & GF_BEGIN) != 0)
		{
			n->zoom_distance = info.ullArguments;
		}
		else if (n->zoom_distance != 0 && info.ullArguments != 0)
		{
			const double ratio = (double)info.ullArguments / (double)n->zoom_distance;
			const double units = floor(log(ratio) * 480.0 + 0.5);
			if (units != 0.0)
			{
				pf_input in;
				memset(&in, 0, sizeof in);
				in.kind = PF_IN_WHEEL;
				in.at = at;
				in.mods = PF_MOD_CTRL;
				in.dy = pf_wheel_pixels(n->window, units / 120.0);
				report_input(n, &in);
			}
			n->zoom_distance = info.ullArguments;
		}
		if ((info.dwFlags & GF_END) != 0)
		{
			n->zoom_distance = 0;
		}
	}
	CloseGestureInfoHandle(gesture);
}

/* ---- The drawn caption ------------------------------------------------------------------------------------------- */

static bool presents_maximise_button(const pf_native* n)
{
	if (!n->drawn_caption || !win_is_windows_11())
	{
		return false;
	}
	const DWORD style = (DWORD)GetWindowLongPtrW(n->hwnd, GWL_STYLE);
	const DWORD wanted = WS_THICKFRAME | WS_MAXIMIZEBOX;
	return (style & wanted) == wanted && (style & WS_MAXIMIZE) == 0;
}

static LRESULT nonclient_hit(pf_native* n, LPARAM lparam)
{
	if (n->layered)
	{
		return HTTRANSPARENT;
	}
	if (!n->drawn_caption)
	{
		return DefWindowProcW(n->hwnd, WM_NCHITTEST, 0, lparam);
	}
	const ld_point at = client_point(n, lparam);
	switch (pf_core_hit(n->window, at))
	{
	case PF_HIT_CAPTION: return HTCAPTION;
	case PF_HIT_MAXIMISE: return presents_maximise_button(n) ? HTMAXBUTTON : HTCLIENT;
	case PF_HIT_RESIZE_TOP: return HTTOP;
	case PF_HIT_RESIZE_BOTTOM: return HTBOTTOM;
	case PF_HIT_RESIZE_LEFT: return HTLEFT;
	case PF_HIT_RESIZE_RIGHT: return HTRIGHT;
	case PF_HIT_RESIZE_TOP_LEFT: return HTTOPLEFT;
	case PF_HIT_RESIZE_TOP_RIGHT: return HTTOPRIGHT;
	case PF_HIT_RESIZE_BOTTOM_LEFT: return HTBOTTOMLEFT;
	case PF_HIT_RESIZE_BOTTOM_RIGHT: return HTBOTTOMRIGHT;
	case PF_HIT_CLIENT: return HTCLIENT;
	}
	return HTCLIENT;
}

/* The shell's auto-hiding taskbar on an edge, or null. ABM_GETAUTOHIDEBAR is the precise query, but it can fail on a
   secondary monitor: the shell's global state and its reported edge answer then. */
static HWND query_autohide_bar(UINT edge)
{
	APPBARDATA query;
	memset(&query, 0, sizeof query);
	query.cbSize = sizeof query;
	query.uEdge = edge;
	query.hWnd = GetForegroundWindow();
	HWND taskbar = (HWND)SHAppBarMessage(ABM_GETAUTOHIDEBAR, &query);
	if (IsWindow(taskbar))
	{
		return taskbar;
	}
	APPBARDATA state;
	memset(&state, 0, sizeof state);
	state.cbSize = sizeof state;
	if ((SHAppBarMessage(ABM_GETSTATE, &state) & ABS_AUTOHIDE) == 0)
	{
		return NULL;
	}
	state.hWnd = FindWindowW(L"Shell_TrayWnd", NULL);
	if (!IsWindow(state.hWnd))
	{
		return NULL;
	}
	SHAppBarMessage(ABM_GETTASKBARPOS, &state);
	return state.uEdge == edge ? state.hWnd : NULL;
}

/* The shell is asked across processes, so its answers are kept until the work area or the screens change. */
static void forget_autohide_bars(void)
{
	win.autohide_known = false;
}

static bool taskbar_autohides(UINT edge, HMONITOR monitor)
{
	_Static_assert(ABE_LEFT == 0 && ABE_TOP == 1 && ABE_RIGHT == 2 && ABE_BOTTOM == 3, "the edges index the cache");
	if (win.autohide_known)
	{
		for (UINT e = ABE_LEFT; e <= ABE_BOTTOM; ++e)
		{
			/* A bar gone - Explorer restarted - is asked for again. */
			if (win.autohide_bar[e] != NULL && !IsWindow(win.autohide_bar[e]))
			{
				win.autohide_known = false;
			}
		}
	}
	if (!win.autohide_known)
	{
		for (UINT e = ABE_LEFT; e <= ABE_BOTTOM; ++e)
		{
			win.autohide_bar[e] = query_autohide_bar(e);
		}
		win.autohide_known = true;
	}
	HWND taskbar = edge <= ABE_BOTTOM ? win.autohide_bar[edge] : NULL;
	if (taskbar == NULL)
	{
		return false;
	}
	if (MonitorFromWindow(taskbar, MONITOR_DEFAULTTONEAREST) == monitor)
	{
		return true;
	}
	POINT at;
	GetCursorPos(&at);
	return MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST) == monitor;
}

/* A drawn caption's client area is the whole window: the system's frame is taken away, and a maximised window takes the
   work area, less a strip where the taskbar hides. */
static LRESULT handle_nc_calc_size(pf_native* n, WPARAM wparam, LPARAM lparam)
{
	if (!n->drawn_caption)
	{
		return DefWindowProcW(n->hwnd, WM_NCCALCSIZE, wparam, lparam);
	}
	if (n->first_nccalc)
	{
		n->first_nccalc = false;
		return DefWindowProcW(n->hwnd, WM_NCCALCSIZE, wparam, lparam);
	}
	if (wparam == 0 || lparam == 0)
	{
		return DefWindowProcW(n->hwnd, WM_NCCALCSIZE, wparam, lparam);
	}
	NCCALCSIZE_PARAMS* params = (NCCALCSIZE_PARAMS*)lparam;
	RECT* client = &params->rgrc[0];
	HMONITOR monitor = MonitorFromWindow(n->hwnd, MONITOR_DEFAULTTONULL);
	if (monitor == NULL)
	{
		monitor = MonitorFromRect(client, MONITOR_DEFAULTTONULL);
	}
	if (monitor == NULL)
	{
		return 0;
	}
	if (!n->fullscreen && IsZoomed(n->hwnd))
	{
		MONITORINFO info;
		memset(&info, 0, sizeof info);
		info.cbSize = sizeof info;
		if (GetMonitorInfoW(monitor, &info))
		{
			*client = info.rcWork;
		}
		if (taskbar_autohides(ABE_LEFT, monitor))
		{
			client->left += AUTOHIDE_THICKNESS;
		}
		if (taskbar_autohides(ABE_TOP, monitor))
		{
			client->top += AUTOHIDE_THICKNESS;
		}
		if (taskbar_autohides(ABE_RIGHT, monitor))
		{
			client->right -= AUTOHIDE_THICKNESS;
		}
		if (taskbar_autohides(ABE_BOTTOM, monitor))
		{
			client->bottom -= AUTOHIDE_THICKNESS;
		}
	}
	const RECT* old_client = &params->rgrc[2];
	const bool changed = client->right - client->left != old_client->right - old_client->left ||
	                     client->bottom - client->top != old_client->bottom - old_client->top;
	/* WVR_REDRAW rather than DefWindowProc keeps the window all client area, and stale pixels from being copied in a
	   size. */
	return changed ? WVR_REDRAW : 0;
}

static void handle_min_max_info(pf_native* n, LPARAM lparam)
{
	if (lparam == 0 || (n->min_logical.width <= 0 && n->min_logical.height <= 0))
	{
		return;
	}
	const DWORD style = (DWORD)GetWindowLongPtrW(n->hwnd, GWL_STYLE);
	const DWORD ex_style = (DWORD)GetWindowLongPtrW(n->hwnd, GWL_EXSTYLE);
	RECT r;
	r.left = 0;
	r.top = 0;
	r.right = (LONG)floor((double)(n->min_logical.width > 0 ? n->min_logical.width : 0) * n->scale + 0.5);
	r.bottom = (LONG)floor((double)(n->min_logical.height > 0 ? n->min_logical.height : 0) * n->scale + 0.5);
	if (!n->drawn_caption)
	{
		AdjustWindowRectExForDpi(&r, style, FALSE, ex_style, n->dpi);
	}
	MINMAXINFO* info = (MINMAXINFO*)lparam;
	if (info->ptMinTrackSize.x < r.right - r.left)
	{
		info->ptMinTrackSize.x = r.right - r.left;
	}
	if (info->ptMinTrackSize.y < r.bottom - r.top)
	{
		info->ptMinTrackSize.y = r.bottom - r.top;
	}
}

/* A press on the maximise button is the system's non-client message; ui hears it as the pointer's, so the button
   answers with its own action - which the application turns into PF_CMD_MAXIMISE - and the system's own tracking never
   starts. */
static bool caption_message(pf_native* n, UINT message, WPARAM wparam, LPARAM lparam, LRESULT* result)
{
	*result = 0;
	if (!n->drawn_caption)
	{
		return false;
	}
	switch (message)
	{
	case WM_NCMOUSEMOVE:
	{
		track_leave(n, true);
		const bool over = wparam == HTMAXBUTTON;
		if (over || n->caption_hot)
		{
			report_pointer(n, PF_IN_POINTER_MOVE, 0, 0, client_point(n, lparam), win_modifiers());
			n->caption_hot = over;
		}
		return false;
	}
	case WM_NCMOUSELEAVE:
		n->nc_tracking = false;
		if (n->caption_hot)
		{
			n->caption_hot = false;
			report_pointer(n, PF_IN_POINTER_LEAVE, 0, 0, client_point(n, (LPARAM)GetMessagePos()), win_modifiers());
		}
		return false;
	case WM_NCLBUTTONDOWN:
	case WM_NCLBUTTONDBLCLK:
		if (wparam != HTMAXBUTTON)
		{
			return false;
		}
		n->caption_hot = true;
		report_pointer(n, PF_IN_POINTER_DOWN, PF_BUTTON_LEFT, message == WM_NCLBUTTONDBLCLK ? 2 : 1,
		               client_point(n, lparam), win_modifiers());
		return true;
	case WM_NCLBUTTONUP:
		if (wparam != HTMAXBUTTON && !n->caption_hot)
		{
			return false;
		}
		report_pointer(n, PF_IN_POINTER_UP, PF_BUTTON_LEFT, 0, client_point(n, lparam), win_modifiers());
		return true;
	default: return false;
	}
}

/* ---- Size and scale ---------------------------------------------------------------------------------------------- */

static void handle_dpi_changed(pf_native* n, WPARAM wparam, LPARAM lparam)
{
	const UINT dpi = LOWORD(wparam) != 0 ? LOWORD(wparam) : 96;
	n->dpi = dpi;
	n->scale = (double)dpi / 96.0;
	/* A popup keeps its size, and a presentation the monitor's it fills, whatever the new scale suggests. */
	if (lparam != 0 && n->kind != PF_WINDOW_POPUP && n->kind != PF_WINDOW_PRESENTATION)
	{
		const RECT* suggested = (const RECT*)lparam;
		SetWindowPos(n->hwnd, NULL, suggested->left, suggested->top, suggested->right - suggested->left,
		             suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
	}
	/* The window has its new size now; the loop reads it and the scale together. */
	report_simple(n, PF_EV_SIZE, false);
	if (n->size_move_depth != 0)
	{
		pf_core_iterate();
	}
}

static bool in_system_loop(const pf_native* n)
{
	return n->size_move_depth != 0 || n->menu_depth != 0;
}

static void enter_system_loop(pf_native* n, uint32_t* depth)
{
	const bool was_in = in_system_loop(n);
	++(*depth);
	if (!was_in)
	{
		SetTimer(n->hwnd, WIN_TIMER_ITERATE, WIN_ITERATE_MS, NULL);
	}
}

static void leave_system_loop(pf_native* n, uint32_t* depth)
{
	if (*depth != 0)
	{
		--(*depth);
	}
	if (!in_system_loop(n))
	{
		KillTimer(n->hwnd, WIN_TIMER_ITERATE);
	}
}

static void clear_system_loops(pf_native* n)
{
	if (in_system_loop(n))
	{
		n->size_move_depth = 0;
		n->menu_depth = 0;
		KillTimer(n->hwnd, WIN_TIMER_ITERATE);
	}
}

/* ---- The window procedure ---------------------------------------------------------------------------------------- */

LRESULT win_handle_message(pf_native* n, UINT message, WPARAM wparam, LPARAM lparam)
{
	HWND hwnd = n->hwnd;
	if (n->dead)
	{
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}

	/* The taskbar made this window's button again: its progress is shown on it again. */
	if (win.message_taskbar_created != 0 && message == win.message_taskbar_created)
	{
		win_shell_taskbar_created(n);
		return 0;
	}

	LRESULT caption_result = 0;
	if (n->drawn_caption && (message == WM_NCMOUSEMOVE || message == WM_NCMOUSELEAVE || message == WM_NCLBUTTONDOWN ||
	                         message == WM_NCLBUTTONDBLCLK || message == WM_NCLBUTTONUP))
	{
		if (caption_message(n, message, wparam, lparam, &caption_result))
		{
			return caption_result;
		}
		if (message == WM_NCMOUSEMOVE || message == WM_NCMOUSELEAVE)
		{
			return DefWindowProcW(hwnd, message, wparam, lparam);
		}
	}

	switch (message)
	{
	/* ---- The keyboard ---- */
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
	{
		/* The input method took the key: it turns what follows into composition messages. */
		if (wparam == VK_PROCESSKEY)
		{
			MSG translated;
			memset(&translated, 0, sizeof translated);
			translated.hwnd = hwnd;
			translated.message = message;
			translated.wParam = wparam;
			translated.lParam = lparam;
			TranslateMessage(&translated);
			return DefWindowProcW(hwnd, message, wparam, lparam);
		}
		pf_input in;
		memset(&in, 0, sizeof in);
		in.kind = PF_IN_KEY_DOWN;
		in.key = (uint16_t)wparam;
		in.mods = win_modifiers();
		/* Bit 30 is the key's previous state: down already means the keyboard is repeating it. */
		if ((lparam & ((LPARAM)1 << 30)) != 0)
		{
			in.mods |= PF_MOD_REPEAT;
		}
		if (types_with_alt_graph(wparam, lparam))
		{
			in.mods |= PF_MOD_ALTGR;
		}
		if ((report_input(n, &in) & PF_INPUT_HANDLED) != 0)
		{
			return 0;
		}
		/* Translated only now that the window has declined the key: a key it took types nothing. */
		MSG translated;
		memset(&translated, 0, sizeof translated);
		translated.hwnd = hwnd;
		translated.message = message;
		translated.wParam = wparam;
		translated.lParam = lparam;
		TranslateMessage(&translated);
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}
	case WM_KEYUP:
	case WM_SYSKEYUP:
	{
		pf_input in;
		memset(&in, 0, sizeof in);
		in.kind = PF_IN_KEY_UP;
		in.key = (uint16_t)wparam;
		in.mods = win_modifiers();
		if ((report_input(n, &in) & PF_INPUT_HANDLED) != 0)
		{
			return 0;
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}
	case WM_CHAR: handle_char(n, (wchar_t)wparam); return 0;
	case WM_SYSCHAR:
		/* Alt with a letter is the window's own - a menu's mnemonic, a shortcut the application reads as a key - and
		   left to the system would only beep. Alt+Space still opens the system menu. */
		if (wparam == L' ')
		{
			return DefWindowProcW(hwnd, message, wparam, lparam);
		}
		return 0;

	/* ---- The input method ---- */
	case WM_IME_SETCONTEXT:
		/* The system's composition window is suppressed: the focused edit draws the composition inline. */
		return DefWindowProcW(hwnd, message, wparam, lparam & ~(LPARAM)ISC_SHOWUICOMPOSITIONWINDOW);
	case WM_IME_COMPOSITION: return handle_ime_composition(n, lparam);
	case WM_IME_ENDCOMPOSITION:
		report_compose(n, dd_string_make(NULL, 0), 0, 0);
		return DefWindowProcW(hwnd, message, wparam, lparam);

	/* ---- The pointer ---- */
	case WM_MOUSEMOVE:
		track_leave(n, false);
		n->mouse_inside = true;
		report_pointer(n, PF_IN_POINTER_MOVE, 0, 0, (ld_point){GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)},
		               pointer_mods(wparam));
		return 0;
	case WM_MOUSELEAVE:
		n->tracking = false;
		n->mouse_inside = false;
		report_pointer(n, PF_IN_POINTER_LEAVE, 0, 0, (ld_point){GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)},
		               win_modifiers());
		return 0;
	case WM_LBUTTONDOWN:
	case WM_MBUTTONDOWN:
	case WM_RBUTTONDOWN:
	case WM_LBUTTONDBLCLK:
	case WM_MBUTTONDBLCLK:
	case WM_RBUTTONDBLCLK:
	{
		uint8_t button = 0;
		if (!button_of(message, &button))
		{
			return 0;
		}
		const bool second = message == WM_LBUTTONDBLCLK || message == WM_MBUTTONDBLCLK || message == WM_RBUTTONDBLCLK;
		report_pointer(n, PF_IN_POINTER_DOWN, button, second ? 2 : 1,
		               (ld_point){GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}, pointer_mods(wparam));
		return 0;
	}
	case WM_LBUTTONUP:
	case WM_MBUTTONUP:
	case WM_RBUTTONUP:
	{
		uint8_t button = 0;
		if (!button_of(message, &button))
		{
			return 0;
		}
		report_pointer(n, PF_IN_POINTER_UP, button, 0, (ld_point){GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)},
		               pointer_mods(wparam));
		return 0;
	}
	/* The side buttons of a mouse are the browser keys of a keyboard - Back and Forward - which is how a view hears
	   them, and how a game polls them. */
	case WM_XBUTTONDOWN:
	case WM_XBUTTONDBLCLK:
	case WM_XBUTTONUP:
	{
		pf_input in;
		memset(&in, 0, sizeof in);
		in.kind = message == WM_XBUTTONUP ? PF_IN_KEY_UP : PF_IN_KEY_DOWN;
		in.key = GET_XBUTTON_WPARAM(wparam) == XBUTTON1 ? (uint16_t)VK_BROWSER_BACK : (uint16_t)VK_BROWSER_FORWARD;
		in.mods = pointer_mods(wparam);
		report_input(n, &in);
		return TRUE;
	}
	case WM_MOUSEWHEEL:
	case WM_MOUSEHWHEEL:
	case WM_POINTERWHEEL_:
	case WM_POINTERHWHEEL_: return handle_wheel(n, message, wparam, lparam);
	case WM_GESTURENOTIFY:
	{
		/* Two fingers pan and pinch; one finger stays the pointer's, so a slider or a drag works under it. */
		GESTURECONFIG config[2];
		memset(config, 0, sizeof config);
		config[0].dwID = GID_PAN;
		config[0].dwWant = GC_PAN | GC_PAN_WITH_INERTIA;
		config[0].dwBlock = GC_PAN_WITH_SINGLE_FINGER_VERTICALLY | GC_PAN_WITH_SINGLE_FINGER_HORIZONTALLY;
		config[1].dwID = GID_ZOOM;
		config[1].dwWant = GC_ZOOM;
		SetGestureConfig(hwnd, 0, 2, config, sizeof(GESTURECONFIG));
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}
	case WM_GESTURE: handle_gesture(n, lparam); return 0;
	case WM_SETCURSOR:
		if ((HWND)wparam == hwnd && LOWORD(lparam) == HTCLIENT)
		{
			SetCursor(n->cursor_handle);
			return TRUE;
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_MOUSEACTIVATE:
		if (n->kind == PF_WINDOW_POPUP || n->kind == PF_WINDOW_PRESENTATION || (n->flags & PF_WINDOW_NO_FOCUS) != 0 ||
		    n->layered || n->offscreen)
		{
			return MA_NOACTIVATE;
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_CAPTURECHANGED:
		/* lParam names the window taking the pointer. One this window did not give up itself - to the system, to
		   another window, to a drag - ends the press it was holding the pointer for. */
		if (n->capturing && (HWND)lparam != hwnd)
		{
			n->capturing = false;
			pf_input in;
			memset(&in, 0, sizeof in);
			in.kind = PF_IN_CAPTURE_LOST;
			report_input(n, &in);
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_CANCELMODE:
		if (n->capturing)
		{
			n->capturing = false;
			pf_input in;
			memset(&in, 0, sizeof in);
			in.kind = PF_IN_CAPTURE_LOST;
			report_input(n, &in);
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);

	/* ---- Focus and activation ---- */
	case WM_SETFOCUS:
		n->focused = true;
		report_simple(n, PF_EV_FOCUS, true);
		win_apply_ime(n);
		return 0;
	case WM_KILLFOCUS:
		n->focused = false;
		if (n->ime_caret_made)
		{
			DestroyCaret();
		}
		n->ime_caret_made = false;
		n->zoom_distance = 0;
		report_simple(n, PF_EV_FOCUS, false);
		return 0;
	case WM_ACTIVATE:
	{
		const LRESULT result = DefWindowProcW(hwnd, message, wparam, lparam);
		n->active = LOWORD(wparam) != WA_INACTIVE;
		report_simple(n, PF_EV_ACTIVE, n->active);
		return result;
	}
	case WM_CLOSE: report_simple(n, PF_EV_CLOSE, false); return 0;

	/* ---- Size, scale and state ---- */
	case WM_SIZE:
	{
		win_update_region(n);
		report_simple(n, PF_EV_SIZE, false);
		/* The loop draws live while the user drags a frame: the system's size loop owns the thread. */
		if (n->size_move_depth != 0 && wparam != SIZE_MINIMIZED)
		{
			pf_core_iterate();
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}
	case WM_MOVE:
		/* The window's place changed: what is placed by it - its popups - is placed again. */
		report_simple(n, PF_EV_SIZE, false);
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_ENTERSIZEMOVE:
		enter_system_loop(n, &n->size_move_depth);
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_ENTERMENULOOP: enter_system_loop(n, &n->menu_depth); return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_EXITSIZEMOVE:
		leave_system_loop(n, &n->size_move_depth);
		report_simple(n, PF_EV_SIZE, false);
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_EXITMENULOOP:
		leave_system_loop(n, &n->menu_depth);
		report_simple(n, PF_EV_SIZE, false);
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_TIMER:
		if (wparam == WIN_TIMER_ITERATE)
		{
			pf_core_iterate();
			return 0;
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_DPICHANGED: handle_dpi_changed(n, wparam, lparam); return 0;
	case WM_SHOWWINDOW:
		if (wparam != 0)
		{
			report_expose(n, (ld_rect){0, 0, 0, 0});
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_DISPLAYCHANGE:
		forget_autohide_bars();
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;
	case WM_GETMINMAXINFO: handle_min_max_info(n, lparam); return DefWindowProcW(hwnd, message, wparam, lparam);

	/* ---- Painting ---- */
	case WM_ERASEBKGND: return 1;
	case WM_PRINTCLIENT:
	{
		/* PrintWindow and the like ask a window to draw itself into a DC: the CPU path's surface holds the frame. */
		RECT all;
		GetClientRect(hwnd, &all);
		if (win_paint_from_surface(n, (HDC)wparam, &all))
		{
			return 0;
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}
	case WM_PAINT:
	{
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		if (dc != NULL)
		{
			/* The CPU path's surface holds the whole frame: what the system uncovered is copied again. A window drawn
			   by a GPU keeps its last frame with the compositor; one never drawn asks for its first. */
			if (!win_paint_from_surface(n, dc, &ps.rcPaint) && !n->gpu_ready && !n->presented_once)
			{
				report_expose(n, win_rect(ps.rcPaint));
			}
			EndPaint(hwnd, &ps);
		}
		return 0;
	}

	/* ---- The drawn caption ---- */
	case WM_NCHITTEST: return nonclient_hit(n, lparam);
	case WM_NCACTIVATE:
		if (n->drawn_caption)
		{
			return DefWindowProcW(hwnd, message, wparam, (LPARAM)-1);
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_NCCALCSIZE: return handle_nc_calc_size(n, wparam, lparam);
	case WM_NCPAINT:
		if (n->drawn_caption && !n->composition)
		{
			return 0;
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_NCUAH_DRAW_CAPTION:
	case WM_NCUAH_DRAW_FRAME:
		if (n->drawn_caption)
		{
			return 0;
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_DWMCOMPOSITIONCHANGED:
		if (n->drawn_caption)
		{
			win_update_composition(n);
		}
		return 0;
	case WM_SYSCOMMAND:
		/* An Alt tapped alone would put the thread in the system's menu loop, which takes the keyboard: the
		   application's own menus answer to the key. Alt+Space still opens the system menu. */
		if ((wparam & 0xfff0) == SC_KEYMENU && lparam == 0)
		{
			return 0;
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);

	/* ---- Creation and accessibility ---- */
	case WM_CREATE:
		if (n->kind == PF_WINDOW_APP)
		{
			if (win.icon_big != NULL)
			{
				SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)win.icon_big);
			}
			if (win.icon_small != NULL)
			{
				SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)win.icon_small);
			}
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	case WM_GETOBJECT:
	{
		const LRESULT answer = win_access_get_object(n, wparam, lparam);
		if (answer != 0)
		{
			return answer;
		}
		return DefWindowProcW(hwnd, message, wparam, lparam);
	}
	case WM_DESTROY: clear_system_loops(n); return DefWindowProcW(hwnd, message, wparam, lparam);
	default: break;
	}
	return DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK win_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
	if (message == WM_NCCREATE)
	{
		const CREATESTRUCTW* create = (const CREATESTRUCTW*)lparam;
		if (create != NULL && create->lpCreateParams != NULL)
		{
			pf_native* n = (pf_native*)create->lpCreateParams;
			SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)n);
			n->hwnd = hwnd;
		}
	}
	pf_native* n = (pf_native*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
	if (n != NULL)
	{
		struct pf_window* w = n->window;
		pf_window_dispatch_enter(w);
		const LRESULT result = win_handle_message(n, message, wparam, lparam);
		pf_window_dispatch_leave(w);
		return result;
	}
	return DefWindowProcW(hwnd, message, wparam, lparam);
}

/* ---- The hidden window ------------------------------------------------------------------------------------------- */

static void report_appearance(void)
{
	/* One report for what changed: the system sends several messages for one theme switch. */
	const pf_appearance now = pf_system_appearance();
	if (win.appearance_known && win.last_appearance.dark == now.dark &&
	    win.last_appearance.high_contrast == now.high_contrast && win.last_appearance.accent == now.accent)
	{
		return;
	}
	win.appearance_known = true;
	win.last_appearance = now;
	win.dark = now.dark;
	report_system(PF_SYS_APPEARANCE_CHANGED);
}

LRESULT CALLBACK win_sink_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
	LRESULT result = 0;
	if (win_clipboard_message(message, wparam, lparam, &result))
	{
		return result;
	}
	if (win_shell_message(message, wparam, lparam, &result))
	{
		return result;
	}
	if (win_drag_message(message, wparam, lparam, &result))
	{
		return result;
	}
	switch (message)
	{
	case WM_SETTINGCHANGE:
		forget_autohide_bars();
		if (lparam != 0 && wcscmp((const wchar_t*)lparam, L"ImmersiveColorSet") == 0)
		{
			report_appearance();
		}
		else if (wparam == SPI_SETHIGHCONTRAST)
		{
			report_appearance();
		}
		else
		{
			report_system(PF_SYS_OPTIONS_CHANGED);
		}
		return 0;
	case WM_SYSCOLORCHANGE:
	case WM_THEMECHANGED:
	case WM_DWMCOLORIZATIONCOLORCHANGED: report_appearance(); return 0;
	case WM_DISPLAYCHANGE:
		forget_autohide_bars();
		report_system(PF_SYS_SCREENS_CHANGED);
		return 0;
	case WM_WTSSESSION_CHANGE:
		if (wparam == WTS_SESSION_LOCK)
		{
			report_system(PF_SYS_SCREEN_LOCKED);
		}
		else if (wparam == WTS_SESSION_UNLOCK)
		{
			report_system(PF_SYS_SCREEN_UNLOCKED);
		}
		return 0;
	case WM_POWERBROADCAST:
		if (wparam == PBT_APMSUSPEND)
		{
			report_system(PF_SYS_SUSPENDING);
		}
		else if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND)
		{
			report_system(PF_SYS_RESUMED);
		}
		return TRUE;
	/* The session may still be kept: another program can refuse to end it. Only its end is told, and the application
	   stops then, since the system ends the process as WM_ENDSESSION returns. */
	case WM_QUERYENDSESSION: return TRUE;
	case WM_ENDSESSION:
		if (wparam != 0 && !win.session_ending_sent)
		{
			win.session_ending_sent = true;
			report_system(PF_SYS_SESSION_ENDING);
		}
		return 0;
	case WM_DEVICECHANGE:
		if (wparam == DBT_DEVNODES_CHANGED)
		{
			report_system(PF_SYS_DEVICES_CHANGED);
		}
		return TRUE;
	default: break;
	}
	return DefWindowProcW(hwnd, message, wparam, lparam);
}

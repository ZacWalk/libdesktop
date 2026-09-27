// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows backend's windows: the class, creating and destroying a window of each kind, what the system
// says of one, and what the loop asks of it - its title, place, state, cursor, capture and input method. The window
// procedure is win_wndproc.c's. It is fenced: it calls the system.

#include "win_internal.h"

#include <dwmapi.h>
#include <imm.h>
#include <math.h>
#include <shellscalingapi.h>
#include <string.h>

/* The cursors the platform brings, which CMake turns from src/platform/win/res into these arrays. */
extern const uint8_t pf_cursor_hand[];
extern const size_t pf_cursor_hand_size;
extern const uint8_t pf_cursor_hand_down[];
extern const size_t pf_cursor_hand_down_size;
extern const uint8_t pf_cursor_hand_up[];
extern const size_t pf_cursor_hand_up_size;
extern const uint8_t pf_cursor_move[];
extern const size_t pf_cursor_move_size;
extern const uint8_t pf_cursor_select[];
extern const size_t pf_cursor_select_size;
extern const uint8_t pf_cursor_zoom[];
extern const size_t pf_cursor_zoom_size;

/* ---- Cursors ----------------------------------------------------------------------------------------------------- */

static uint16_t read_u16(const uint8_t* p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t read_u32(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* A .cur file is an ICONDIR and one or more images; CreateIconFromResourceEx wants the image resource, which is a
   header with the hotspot and then the image. */
static HCURSOR create_cursor(const dd_view_u8 cur)
{
	const uint8_t* const file = cur.p;
	const size_t size = cur.len;
	if (file == NULL || size < 22 || read_u16(file) != 0 || read_u16(file + 2) != 2 || read_u16(file + 4) == 0)
	{
		return NULL;
	}
	const size_t image_size = read_u32(file + 14);
	const size_t image_offset = read_u32(file + 18);
	/* The platform's cursors are small: a resource larger than this one would make is not one of them. */
	BYTE resource[8192];
	if (image_size == 0 || image_offset < 22 || image_offset > size || image_size > size - image_offset ||
	    image_size > sizeof resource - 4)
	{
		return NULL;
	}
	resource[0] = file[10];
	resource[1] = file[11];
	resource[2] = file[12];
	resource[3] = file[13];
	memcpy(resource + 4, file + image_offset, image_size);
	/* Zero dimensions with LR_DEFAULTSIZE are the system-metric scaling LoadCursor applies, and the header keeps the
	   hotspot. */
	HCURSOR cursor = (HCURSOR)CreateIconFromResourceEx(resource, (DWORD)(4 + image_size), FALSE, 0x00030000, 0, 0,
	                                                   LR_DEFAULTSIZE);
	return cursor;
}

void win_cursors_make(void)
{
	if (win.cursors_made)
	{
		return;
	}
	win.cursors_made = true;
	win.cursors[PF_CURSOR_NORMAL] = LoadCursorW(NULL, IDC_ARROW);
	win.cursors[PF_CURSOR_NONE] = NULL;
	win.cursors[PF_CURSOR_LINK] = create_cursor(dd_view_u8_make(pf_cursor_hand, pf_cursor_hand_size));
	win.cursors[PF_CURSOR_ZOOM] = create_cursor(dd_view_u8_make(pf_cursor_zoom, pf_cursor_zoom_size));
	win.cursors[PF_CURSOR_SELECT] = create_cursor(dd_view_u8_make(pf_cursor_select, pf_cursor_select_size));
	win.cursors[PF_CURSOR_TEXT] = LoadCursorW(NULL, IDC_IBEAM);
	win.cursors[PF_CURSOR_MOVE] = create_cursor(dd_view_u8_make(pf_cursor_move, pf_cursor_move_size));
	win.cursors[PF_CURSOR_SIZE_ALL] = LoadCursorW(NULL, IDC_SIZEALL);
	win.cursors[PF_CURSOR_SIZE_WE] = LoadCursorW(NULL, IDC_SIZEWE);
	win.cursors[PF_CURSOR_SIZE_NS] = LoadCursorW(NULL, IDC_SIZENS);
	win.cursors[PF_CURSOR_SIZE_NWSE] = LoadCursorW(NULL, IDC_SIZENWSE);
	win.cursors[PF_CURSOR_SIZE_NESW] = LoadCursorW(NULL, IDC_SIZENESW);
	win.cursors[PF_CURSOR_HAND_UP] = create_cursor(dd_view_u8_make(pf_cursor_hand_up, pf_cursor_hand_up_size));
	win.cursors[PF_CURSOR_HAND_DOWN] = create_cursor(dd_view_u8_make(pf_cursor_hand_down, pf_cursor_hand_down_size));
	win.cursors[PF_CURSOR_WAIT] = LoadCursorW(NULL, IDC_WAIT);
	win.cursors[PF_CURSOR_NO] = LoadCursorW(NULL, IDC_NO);
	win.cursor_owned[PF_CURSOR_LINK] = win.cursors[PF_CURSOR_LINK] != NULL;
	win.cursor_owned[PF_CURSOR_ZOOM] = win.cursors[PF_CURSOR_ZOOM] != NULL;
	win.cursor_owned[PF_CURSOR_SELECT] = win.cursors[PF_CURSOR_SELECT] != NULL;
	win.cursor_owned[PF_CURSOR_MOVE] = win.cursors[PF_CURSOR_MOVE] != NULL;
	win.cursor_owned[PF_CURSOR_HAND_UP] = win.cursors[PF_CURSOR_HAND_UP] != NULL;
	win.cursor_owned[PF_CURSOR_HAND_DOWN] = win.cursors[PF_CURSOR_HAND_DOWN] != NULL;
	/* A file that would not make a cursor falls back to the arrow, never to a hidden pointer. */
	for (int i = 0; i < PF_CURSOR_COUNT; ++i)
	{
		if (i != PF_CURSOR_NONE && win.cursors[i] == NULL)
		{
			win.cursors[i] = win.cursors[PF_CURSOR_NORMAL];
		}
	}
}

void win_cursors_free(void)
{
	for (int i = 0; i < 16; ++i)
	{
		if (win.cursor_owned[i] && win.cursors[i] != NULL)
		{
			DestroyCursor(win.cursors[i]);
		}
		win.cursors[i] = NULL;
		win.cursor_owned[i] = false;
	}
	win.cursors_made = false;
}

void win_set_cursor_now(pf_native* n)
{
	POINT at;
	if (!GetCursorPos(&at))
	{
		return;
	}
	if (WindowFromPoint(at) != n->hwnd)
	{
		return;
	}
	SetCursor(n->cursor_handle);
}

/* ---- The class --------------------------------------------------------------------------------------------------- */

dd_status win_class_register(void)
{
	WNDCLASSEXW klass;
	memset(&klass, 0, sizeof klass);
	klass.cbSize = sizeof klass;
	klass.style = CS_DBLCLKS;
	klass.lpfnWndProc = win_window_proc;
	klass.hInstance = win.instance;
	klass.hIcon = win.icon_big;
	klass.hIconSm = win.icon_small;
	klass.hCursor = win.cursors[PF_CURSOR_NORMAL];
	klass.lpszClassName = win.class_name;
	if (RegisterClassExW(&klass) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
	{
		return DD_IO;
	}
	return DD_OK;
}

void win_class_unregister(void)
{
	if (win.class_name[0] != 0)
	{
		UnregisterClassW(win.class_name, win.instance);
	}
}

/* ---- Measures ---------------------------------------------------------------------------------------------------- */

typedef UINT(WINAPI* get_dpi_for_window_fn)(HWND);
typedef BOOL(WINAPI* adjust_rect_for_dpi_fn)(LPRECT, DWORD, BOOL, DWORD, UINT);

UINT win_dpi_of(HWND hwnd)
{
	static get_dpi_for_window_fn get = NULL;
	static bool looked = false;
	if (!looked)
	{
		looked = true;
		get = (get_dpi_for_window_fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
	}
	if (get != NULL && hwnd != NULL)
	{
		const UINT dpi = get(hwnd);
		if (dpi >= 96)
		{
			return dpi;
		}
	}
	HDC dc = GetDC(hwnd);
	UINT dpi = dc != NULL ? (UINT)GetDeviceCaps(dc, LOGPIXELSX) : 96;
	if (dc != NULL)
	{
		ReleaseDC(hwnd, dc);
	}
	return dpi < 96 ? 96 : dpi;
}

static UINT monitor_dpi(HMONITOR monitor)
{
	UINT x = 96;
	UINT y = 96;
	if (monitor == NULL || FAILED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y)) || x == 0)
	{
		return 96;
	}
	return x;
}

/* The frame of a window whose client area is client pixels. A drawn caption has no frame: its client area is the
   window. */
static ld_size frame_for_client(ld_size client, DWORD style, DWORD ex_style, UINT dpi, bool drawn)
{
	if (drawn || ((style & WS_POPUP) != 0 && (style & WS_CAPTION) != WS_CAPTION))
	{
		return client;
	}
	static adjust_rect_for_dpi_fn adjust = NULL;
	static bool looked = false;
	if (!looked)
	{
		looked = true;
		adjust = (adjust_rect_for_dpi_fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
	}
	RECT r;
	r.left = 0;
	r.top = 0;
	r.right = client.width > 0 ? client.width : 0;
	r.bottom = client.height > 0 ? client.height : 0;
	const BOOL ok = adjust != NULL ? adjust(&r, style, FALSE, ex_style, dpi)
	                               : AdjustWindowRectEx(&r, style, FALSE, ex_style);
	ld_size out;
	out.width = ok ? r.right - r.left : client.width;
	out.height = ok ? r.bottom - r.top : client.height;
	return out;
}

static int32_t scaled(int32_t logical, UINT dpi)
{
	return (int32_t)floor((double)logical * (double)dpi / 96.0 + 0.5);
}

ld_size win_client_size(const pf_native* n)
{
	RECT r;
	ld_size size;
	size.width = 0;
	size.height = 0;
	if (n->hwnd != NULL && GetClientRect(n->hwnd, &r))
	{
		size.width = r.right - r.left;
		size.height = r.bottom - r.top;
	}
	return size;
}

static bool cloaked_by_shell(HWND hwnd)
{
	DWORD cloaked = 0;
	return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked != 0 &&
	       (cloaked & DWM_CLOAKED_APP) == 0;
}

/* The input method takes a window's keys only while text is edited in it: left on, it would take a shortcut's letter
   for a composition. */
static void associate_ime(pf_native* n)
{
	if (n->ime_off != n->ime_active)
	{
		return;
	}
	HIMC context = n->ime_active ? NULL : ImmGetContext(n->hwnd);
	if (ImmAssociateContextEx(n->hwnd, NULL, n->ime_active ? IACE_DEFAULT : 0))
	{
		n->ime_off = !n->ime_active;
	}
	if (context != NULL)
	{
		/* What was being composed goes with the edit, rather than wait in the context for the next one. */
		(void)ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
		ImmReleaseContext(n->hwnd, context);
	}
}

bool win_can_be_seen(const pf_native* n)
{
	if (n->hwnd == NULL || !IsWindowVisible(n->hwnd) || IsIconic(n->hwnd))
	{
		return false;
	}
	return !cloaked_by_shell(n->hwnd);
}

/* ---- DWM --------------------------------------------------------------------------------------------------------- */

void win_update_region(pf_native* n)
{
	if (!n->drawn_caption)
	{
		return;
	}
	RECT region;
	memset(&region, 0, sizeof region);
	bool use = false;
	if (IsZoomed(n->hwnd))
	{
		WINDOWINFO info;
		memset(&info, 0, sizeof info);
		info.cbSize = sizeof info;
		if (GetWindowInfo(n->hwnd, &info))
		{
			region.left = info.rcClient.left - info.rcWindow.left;
			region.top = info.rcClient.top - info.rcWindow.top;
			region.right = info.rcClient.right - info.rcWindow.left;
			region.bottom = info.rcClient.bottom - info.rcWindow.top;
			use = true;
		}
	}
	else if (!n->composition)
	{
		region.right = 32767;
		region.bottom = 32767;
		use = true;
	}
	ld_rect wanted;
	memset(&wanted, 0, sizeof wanted);
	if (use)
	{
		wanted = win_rect(region);
	}
	if (n->window_region_set && memcmp(&wanted, &n->window_region, sizeof wanted) == 0)
	{
		return;
	}
	n->window_region_set = true;
	n->window_region = wanted;
	HRGN rgn = use ? CreateRectRgnIndirect(&region) : NULL;
	if (use && rgn == NULL)
	{
		return;
	}
	if (!SetWindowRgn(n->hwnd, rgn, TRUE) && rgn != NULL)
	{
		DeleteObject(rgn);
	}
}

void win_update_composition(pf_native* n)
{
	BOOL enabled = FALSE;
	DwmIsCompositionEnabled(&enabled);
	n->composition = enabled != FALSE;
	if (n->drawn_caption && n->composition)
	{
		/* One pixel of frame, for DWM to hang the shadow on: at the top before Windows 11 and at the bottom on it,
		   where the rounded corners and the snap layouts are. */
		const int shadow = n->fullscreen ? 0 : 1;
		const bool at_bottom = win_is_windows_11() && (GetWindowLongPtrW(n->hwnd, GWL_STYLE) & WS_THICKFRAME) != 0;
		MARGINS margins;
		margins.cxLeftWidth = 0;
		margins.cxRightWidth = 0;
		margins.cyTopHeight = at_bottom ? 0 : shadow;
		margins.cyBottomHeight = at_bottom ? shadow : 0;
		DwmExtendFrameIntoClientArea(n->hwnd, &margins);
		const DWORD policy = DWMNCRP_ENABLED;
		DwmSetWindowAttribute(n->hwnd, DWMWA_NCRENDERING_POLICY, &policy, sizeof policy);
	}
	win_update_region(n);
}

/* ---- Creating and destroying ------------------------------------------------------------------------------------- */

static ld_rect placement_to_screen(ld_rect saved, ld_rect monitor, ld_rect work)
{
	const int32_t x = work.left - monitor.left;
	const int32_t y = work.top - monitor.top;
	ld_rect r;
	r.left = saved.left + x;
	r.top = saved.top + y;
	r.right = saved.right + x;
	r.bottom = saved.bottom + y;
	return r;
}

static ld_rect screen_to_placement(ld_rect screen, ld_rect monitor, ld_rect work)
{
	const int32_t x = work.left - monitor.left;
	const int32_t y = work.top - monitor.top;
	ld_rect r;
	r.left = screen.left - x;
	r.top = screen.top - y;
	r.right = screen.right - x;
	r.bottom = screen.bottom - y;
	return r;
}

/* ---- Where an application's window opens ------------------------------------------------------------------------- */

/* A saved place is reached while this much of it lies in a work area: the width of a caption's buttons and its
   height. */
enum
{
	REACH_WIDTH = 96,
	REACH_HEIGHT = 32
};

static bool monitor_work(HMONITOR monitor, ld_rect* work)
{
	MONITORINFO info;
	memset(&info, 0, sizeof info);
	info.cbSize = sizeof info;
	if (monitor == NULL || !GetMonitorInfoW(monitor, &info))
	{
		return false;
	}
	*work = win_rect(info.rcWork);
	return true;
}

/* A window of saved's size, as near saved as the work area lets it be, and no larger than the work area. */
static ld_rect fitted_in(ld_rect saved, ld_rect work)
{
	int32_t width = saved.right - saved.left;
	int32_t height = saved.bottom - saved.top;
	if (width > work.right - work.left)
	{
		width = work.right - work.left;
	}
	if (height > work.bottom - work.top)
	{
		height = work.bottom - work.top;
	}
	int32_t x = saved.left > work.right - width ? work.right - width : saved.left;
	int32_t y = saved.top > work.bottom - height ? work.bottom - height : saved.top;
	if (x < work.left)
	{
		x = work.left;
	}
	if (y < work.top)
	{
		y = work.top;
	}
	ld_rect r;
	r.left = x;
	r.top = y;
	r.right = x + width;
	r.bottom = y + height;
	return r;
}

/* Whether a saved place no longer suits the screens: it reaches none, is larger than the work area of the nearest, or
   shows less of itself there than a caption's width and height. */
static bool needs_refit(ld_rect saved, ld_rect work, bool reaches_a_display)
{
	if (!reaches_a_display)
	{
		return true;
	}
	if (saved.right - saved.left > work.right - work.left || saved.bottom - saved.top > work.bottom - work.top)
	{
		return true;
	}
	const ld_rect shared = ld_rect_intersect(saved, work);
	return shared.right - shared.left < REACH_WIDTH || shared.bottom - shared.top < REACH_HEIGHT;
}

/* Where an application's window opens when its place was saved: where it was, unless
   that no longer suits the screens, and then no larger than the work area of the nearest, inside it. */
static ld_rect place_saved(ld_rect saved)
{
	const RECT rect = win_to_rect(saved);
	ld_rect work;
	if (!monitor_work(MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST), &work))
	{
		return saved;
	}
	const bool reaches_a_display = MonitorFromRect(&rect, MONITOR_DEFAULTTONULL) != NULL;
	return needs_refit(saved, work, reaches_a_display) ? fitted_in(saved, work) : saved;
}

static void styles_for(const pf_native* n, DWORD* style, DWORD* ex_style)
{
	DWORD s = 0;
	DWORD e = 0;
	switch ((pf_window_kind)n->kind)
	{
	case PF_WINDOW_APP:
		s = WS_CAPTION | WS_OVERLAPPED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_SYSMENU;
		if (!n->fixed_size)
		{
			s |= WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
		}
		e = WS_EX_WINDOWEDGE | WS_EX_APPWINDOW;
		break;
	case PF_WINDOW_DIALOG:
		s = WS_CAPTION | WS_OVERLAPPED | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_SYSMENU;
		if (!n->fixed_size)
		{
			s |= WS_THICKFRAME;
		}
		e = WS_EX_WINDOWEDGE;
		if (!n->drawn_caption)
		{
			e |= WS_EX_DLGMODALFRAME;
		}
		break;
	case PF_WINDOW_PRESENTATION:
		/* Never the foreground window, and no taskbar button: it shows what the application's window shows. */
		s = WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
		e = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
		break;
	case PF_WINDOW_POPUP:
		s = WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
		e = WS_EX_TOOLWINDOW;
		if ((n->popup_flags & PF_POPUP_FOCUS) == 0 || n->layered)
		{
			e |= WS_EX_NOACTIVATE;
		}
		if (n->layered)
		{
			e |= WS_EX_LAYERED;
		}
		break;
	}
	if ((n->flags & PF_WINDOW_NO_FOCUS) != 0)
	{
		e |= WS_EX_NOACTIVATE;
	}
	if (n->offscreen)
	{
		e = (e & ~(DWORD)WS_EX_APPWINDOW) | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
	}
	*style = s;
	*ex_style = e;
}

size_t pf_native_size(void)
{
	return sizeof(pf_native);
}

dd_status pf_native_window_create(const pf_native_desc* desc, dd_slice_u8 block, pf_native** out)
{
	if (block.p == NULL || block.len < sizeof(pf_native))
	{
		return DD_INVALID_ARGUMENT;
	}
	pf_native* n = (pf_native*)(void*)block.p;
	memset(n, 0, sizeof *n);
	n->window = desc->window;
	n->kind = desc->kind;
	n->flags = desc->flags;
	n->popup_flags = desc->popup_flags;
	n->owner = desc->owner != NULL ? desc->owner->hwnd : NULL;
	n->drawn_caption = (desc->flags & PF_WINDOW_DRAWN_CAPTION) != 0 &&
	                   (desc->kind == PF_WINDOW_APP || desc->kind == PF_WINDOW_DIALOG);
	n->offscreen = (desc->flags & PF_WINDOW_OFFSCREEN) != 0;
	n->layered = desc->kind == PF_WINDOW_POPUP && (desc->popup_flags & PF_POPUP_LAYERED) != 0;
	n->fixed_size = (desc->flags & PF_WINDOW_FIXED_SIZE) != 0;
	n->accepts_drops = (desc->flags & PF_WINDOW_ACCEPTS_DROPS) != 0;
	n->first_nccalc = true;
	n->alpha = desc->alpha != 0 ? desc->alpha : 255;
	n->min_logical = desc->min_size;
	n->cursor = PF_CURSOR_NORMAL;
	n->cursor_handle = win.cursors[PF_CURSOR_NORMAL];
	n->dpi = 96;
	n->scale = 1.0;
	n->restore_placement.length = sizeof n->restore_placement;

	DWORD style = 0;
	DWORD ex_style = 0;
	styles_for(n, &style, &ex_style);
	const bool start_maximised = n->kind == PF_WINDOW_APP &&
	                             ((desc->flags & PF_WINDOW_MAXIMISED) != 0 || desc->placement.maximised);
	if (start_maximised)
	{
		style |= WS_MAXIMIZE;
	}

	/* An application's window the user sees opens where it was saved, kept on the screens, or else in the middle of the
	   primary's work area. */
	const bool places = n->kind == PF_WINDOW_APP && !n->offscreen;
	ld_rect place = desc->placement.bounds;
	bool placed = desc->placement.valid;
	if (places && placed)
	{
		placed = !ld_rect_is_empty(place);
		if (placed)
		{
			place = place_saved(place);
		}
	}

	/* The size at the density of the screen it opens on: where it was saved, else the primary's. */
	POINT origin;
	origin.x = 0;
	origin.y = 0;
	HMONITOR monitor = NULL;
	if (placed)
	{
		const RECT want = win_to_rect(place);
		monitor = MonitorFromRect(&want, MONITOR_DEFAULTTONEAREST);
	}
	else
	{
		monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
	}
	UINT dpi = monitor_dpi(monitor);

	int x = CW_USEDEFAULT;
	int y = CW_USEDEFAULT;
	int cx = 0;
	int cy = 0;
	if (n->kind == PF_WINDOW_POPUP || n->kind == PF_WINDOW_PRESENTATION)
	{
		/* Their rectangle is where they appear, in screen pixels. */
		ld_rect bounds = place;
		if (!placed)
		{
			MONITORINFO info;
			memset(&info, 0, sizeof info);
			info.cbSize = sizeof info;
			if (monitor != NULL && GetMonitorInfoW(monitor, &info))
			{
				bounds = win_rect(info.rcMonitor);
			}
		}
		x = bounds.left;
		y = bounds.top;
		cx = bounds.right - bounds.left;
		cy = bounds.bottom - bounds.top;
	}
	else if (placed)
	{
		x = place.left;
		y = place.top;
		cx = place.right - place.left;
		cy = place.bottom - place.top;
	}
	else
	{
		ld_size client;
		client.width = scaled(desc->size.width, dpi);
		client.height = scaled(desc->size.height, dpi);
		const ld_size frame = frame_for_client(client, style, ex_style, dpi, n->drawn_caption);
		cx = frame.width;
		cy = frame.height;
		ld_rect work;
		if (places && monitor_work(monitor, &work))
		{
			if (cx > work.right - work.left)
			{
				cx = work.right - work.left;
			}
			if (cy > work.bottom - work.top)
			{
				cy = work.bottom - work.top;
			}
			x = (work.left + work.right) / 2 - cx / 2;
			y = (work.top + work.bottom) / 2 - cy / 2;
		}
	}

	dd_arena temp;
	win_arena(&temp, 1024);
	const wchar_t* title = win_widen(&temp, desc->title);
	n->hwnd = CreateWindowExW(ex_style, win.class_name, title != NULL ? title : L"", style, x, y, cx, cy, n->owner,
	                          NULL, win.instance, n);
	dd_arena_free(&temp);
	if (n->hwnd == NULL)
	{
		return DD_IO;
	}

	n->dpi = win_dpi_of(n->hwnd);
	n->scale = (double)n->dpi / 96.0;
	if (n->kind == PF_WINDOW_POPUP && desc->owner != NULL)
	{
		n->scale = desc->owner->scale;
	}
	/* The density of the screen it landed on may not be the one it was sized for. */
	if ((n->kind == PF_WINDOW_APP || n->kind == PF_WINDOW_DIALOG) && !placed && n->dpi != dpi && !start_maximised)
	{
		ld_size client;
		client.width = scaled(desc->size.width, n->dpi);
		client.height = scaled(desc->size.height, n->dpi);
		const ld_size frame = frame_for_client(client, style, ex_style, n->dpi, n->drawn_caption);
		SetWindowPos(n->hwnd, NULL, 0, 0, frame.width, frame.height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	}
	if (start_maximised && placed)
	{
		/* Where it returns to when restored, in the workspace's coordinates. */
		MONITORINFO info;
		memset(&info, 0, sizeof info);
		info.cbSize = sizeof info;
		WINDOWPLACEMENT placement;
		memset(&placement, 0, sizeof placement);
		placement.length = sizeof placement;
		if (monitor != NULL && GetMonitorInfoW(monitor, &info) && GetWindowPlacement(n->hwnd, &placement))
		{
			const ld_rect saved = screen_to_placement(place, win_rect(info.rcMonitor), win_rect(info.rcWork));
			placement.rcNormalPosition = win_to_rect(saved);
			placement.showCmd = SW_HIDE;
			SetWindowPlacement(n->hwnd, &placement);
		}
	}
	/* Cloaked before it is ever shown: the shell never shows an offscreen window, while it paints, is composed and is
	   captured as any is - which a window put beyond every monitor is not. */
	if (n->offscreen)
	{
		const BOOL cloak = TRUE;
		DwmSetWindowAttribute(n->hwnd, DWMWA_CLOAK, &cloak, sizeof cloak);
	}
	if (n->kind == PF_WINDOW_APP || n->kind == PF_WINDOW_DIALOG)
	{
		pf_native_set_dark_caption(n, win.dark);
	}
	if (n->kind == PF_WINDOW_APP || n->kind == PF_WINDOW_DIALOG)
	{
		win_update_composition(n);
	}
	if (n->accepts_drops)
	{
		win_drag_attach(n);
	}
	associate_ime(n);
	*out = n;
	return DD_OK;
}

void pf_native_window_destroy(pf_native* n)
{
	if (n == NULL)
	{
		return;
	}
	n->dead = true;
	win_access_detach(n);
	win_drag_detach(n);
	win_gpu_detach(n);
	win_surface_free(n);
	if (n->ime_caret_made)
	{
		DestroyCaret();
	}
	if (n->capturing && GetCapture() == n->hwnd)
	{
		ReleaseCapture();
	}
	if (n->hwnd != NULL && IsWindow(n->hwnd))
	{
		SetWindowLongPtrW(n->hwnd, GWLP_USERDATA, 0);
		DestroyWindow(n->hwnd);
	}
	n->hwnd = NULL;
}

/* ---- What the system says of a window ---------------------------------------------------------------------------- */

void pf_native_get(const pf_native* n, pf_native_state* out)
{
	memset(out, 0, sizeof *out);
	if (n->hwnd == NULL)
	{
		return;
	}
	out->client = win_client_size(n);
	out->scale = n->scale;
	RECT frame;
	if (GetWindowRect(n->hwnd, &frame))
	{
		out->bounds = win_rect(frame);
	}
	out->visible = IsWindowVisible(n->hwnd) != FALSE;
	out->minimised = IsIconic(n->hwnd) != FALSE;
	out->fullscreen = n->fullscreen;
	/* What the window procedure was told: WM_SETFOCUS and WM_KILLFOCUS. */
	out->focused = n->focused;

	WINDOWPLACEMENT native;
	memset(&native, 0, sizeof native);
	native.length = sizeof native;
	const bool have = n->kind != PF_WINDOW_POPUP && GetWindowPlacement(n->hwnd, &native);
	if (!have)
	{
		out->placement.bounds = out->bounds;
		out->placement.maximised = IsZoomed(n->hwnd) != FALSE;
		out->placement.valid = true;
		out->maximised = out->placement.maximised;
	}
	else
	{
		/* Full screen, the window returns to the placement it had before it went full screen. */
		const WINDOWPLACEMENT* source = n->fullscreen ? &n->restore_placement : &native;
		ld_rect normal = win_rect(source->rcNormalPosition);
		/* Workspace coordinates - the work area's, not the monitor's - for any window but a tool window. */
		if ((GetWindowLongPtrW(n->hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) == 0)
		{
			HMONITOR monitor = MonitorFromRect(&source->rcNormalPosition, MONITOR_DEFAULTTONEAREST);
			MONITORINFO info;
			memset(&info, 0, sizeof info);
			info.cbSize = sizeof info;
			if (monitor != NULL && GetMonitorInfoW(monitor, &info))
			{
				normal = placement_to_screen(normal, win_rect(info.rcMonitor), win_rect(info.rcWork));
			}
		}
		out->placement.bounds = normal;
		out->placement.maximised = n->fullscreen ? source->showCmd == SW_SHOWMAXIMIZED : IsZoomed(n->hwnd) != FALSE;
		out->placement.valid = true;
		out->maximised = IsZoomed(n->hwnd) != FALSE;
	}
	if (n->offscreen)
	{
		out->occluded = IsIconic(n->hwnd) != FALSE;
	}
	else
	{
		out->occluded = !IsWindowVisible(n->hwnd) || IsIconic(n->hwnd) || cloaked_by_shell(n->hwnd);
	}
}

/* ---- What the loop asks of a window ------------------------------------------------------------------------------ */

void pf_native_set_title(pf_native* n, dd_string title)
{
	if (n->hwnd == NULL)
	{
		return;
	}
	dd_arena temp;
	win_arena(&temp, 1024);
	const wchar_t* wide = win_widen(&temp, title);
	SetWindowTextW(n->hwnd, wide != NULL ? wide : L"");
	dd_arena_free(&temp);
}

void pf_native_set_bounds(pf_native* n, ld_rect bounds)
{
	if (n->hwnd == NULL)
	{
		return;
	}
	RECT old;
	GetWindowRect(n->hwnd, &old);
	const int w = bounds.right - bounds.left;
	const int h = bounds.bottom - bounds.top;
	UINT flags = SWP_NOACTIVATE;
	if (!n->offscreen)
	{
		flags |= SWP_NOZORDER;
	}
	if (old.right - old.left != w || old.bottom - old.top != h)
	{
		flags |= SWP_NOCOPYBITS;
	}
	SetWindowPos(n->hwnd, n->offscreen ? HWND_BOTTOM : NULL, bounds.left, bounds.top, w, h, flags);
}

void pf_native_set_client_size(pf_native* n, ld_size size)
{
	if (n->hwnd == NULL || IsZoomed(n->hwnd) || IsIconic(n->hwnd) || n->fullscreen)
	{
		return;
	}
	const DWORD style = (DWORD)GetWindowLongPtrW(n->hwnd, GWL_STYLE);
	const DWORD ex_style = (DWORD)GetWindowLongPtrW(n->hwnd, GWL_EXSTYLE);
	const ld_size frame = frame_for_client(size, style, ex_style, n->dpi, n->drawn_caption);
	UINT flags = SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOCOPYBITS;
	if (!n->offscreen)
	{
		flags |= SWP_NOZORDER;
	}
	SetWindowPos(n->hwnd, n->offscreen ? HWND_BOTTOM : NULL, 0, 0, frame.width, frame.height, flags);
}

static void leave_full_screen(pf_native* n)
{
	SetWindowLongPtrW(n->hwnd, GWL_STYLE, n->restore_style);
	SetWindowLongPtrW(n->hwnd, GWL_EXSTYLE, n->restore_ex_style);
	SetWindowPlacement(n->hwnd, &n->restore_placement);
	SetWindowPos(n->hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
}

/* Sets fullscreen and takes the monitor; false, with the window as it was, where its monitor or placement cannot be
   read. */
static bool enter_full_screen(pf_native* n)
{
	HMONITOR monitor = MonitorFromWindow(n->hwnd, MONITOR_DEFAULTTONEAREST);
	MONITORINFO info;
	memset(&info, 0, sizeof info);
	info.cbSize = sizeof info;
	if (monitor == NULL || !GetMonitorInfoW(monitor, &info))
	{
		return false;
	}
	WINDOWPLACEMENT restore;
	memset(&restore, 0, sizeof restore);
	restore.length = sizeof restore;
	if (!GetWindowPlacement(n->hwnd, &restore))
	{
		return false;
	}
	n->restore_placement = restore;
	n->fullscreen = true;
	n->restore_style = GetWindowLongPtrW(n->hwnd, GWL_STYLE);
	n->restore_ex_style = GetWindowLongPtrW(n->hwnd, GWL_EXSTYLE);
	const DWORD style = (DWORD)n->restore_style & ~(DWORD)(WS_CAPTION | WS_THICKFRAME);
	const DWORD ex_style = (DWORD)n->restore_ex_style &
	                       ~(DWORD)(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE);
	SetWindowLongPtrW(n->hwnd, GWL_STYLE, (LONG_PTR)style);
	SetWindowLongPtrW(n->hwnd, GWL_EXSTYLE, (LONG_PTR)ex_style);
	WINDOWPLACEMENT placement = n->restore_placement;
	placement.showCmd = SW_SHOWNORMAL;
	placement.rcNormalPosition = info.rcMonitor;
	/* The placement is in workspace coordinates; the work area's origin is the monitor's less the taskbar's. */
	placement.rcNormalPosition.left -= info.rcWork.left - info.rcMonitor.left;
	placement.rcNormalPosition.right -= info.rcWork.left - info.rcMonitor.left;
	placement.rcNormalPosition.top -= info.rcWork.top - info.rcMonitor.top;
	placement.rcNormalPosition.bottom -= info.rcWork.top - info.rcMonitor.top;
	SetWindowPlacement(n->hwnd, &placement);
	SetWindowPos(n->hwnd, NULL, info.rcMonitor.left, info.rcMonitor.top, info.rcMonitor.right - info.rcMonitor.left,
	             info.rcMonitor.bottom - info.rcMonitor.top, SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
	return true;
}

void pf_native_command(pf_native* n, pf_command command)
{
	if (n->hwnd == NULL)
	{
		return;
	}
	switch (command)
	{
	case PF_CMD_SHOW:
	{
		if (n->offscreen)
		{
			/* Shown where it is, in the state it has: ShowWindow would restore a window that was made maximised. */
			SetWindowPos(n->hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
			UpdateWindow(n->hwnd);
			return;
		}
		const bool activates = n->kind == PF_WINDOW_APP || n->kind == PF_WINDOW_DIALOG;
		const bool maximised = (GetWindowLongPtrW(n->hwnd, GWL_STYLE) & WS_MAXIMIZE) != 0;
		ShowWindow(n->hwnd, !activates || (n->flags & PF_WINDOW_NO_FOCUS) != 0 ? SW_SHOWNOACTIVATE
		                    : maximised                                        ? SW_SHOWMAXIMIZED
		                                                                       : SW_SHOWNORMAL);
		break;
	}
	case PF_CMD_HIDE: ShowWindow(n->hwnd, SW_HIDE); break;
	case PF_CMD_MINIMISE: ShowWindow(n->hwnd, SW_MINIMIZE); break;
	case PF_CMD_MAXIMISE:
		if (n->fullscreen)
		{
			break;
		}
		ShowWindow(n->hwnd, IsZoomed(n->hwnd) ? SW_RESTORE : SW_MAXIMIZE);
		break;
	case PF_CMD_RESTORE: ShowWindow(n->hwnd, SW_RESTORE); break;
	case PF_CMD_FULLSCREEN:
		if (n->kind == PF_WINDOW_POPUP)
		{
			break;
		}
		if (!n->fullscreen)
		{
			if (!enter_full_screen(n))
			{
				break;
			}
		}
		else
		{
			n->fullscreen = false;
			leave_full_screen(n);
		}
		win_update_composition(n);
		break;
	case PF_CMD_ACTIVATE:
	{
		if (n->offscreen)
		{
			break;
		}
		ShowWindow(n->hwnd, IsIconic(n->hwnd) ? SW_RESTORE : SW_SHOW);
		HWND popup = GetLastActivePopup(n->hwnd);
		HWND target = popup != NULL && IsWindowVisible(popup) ? popup : n->hwnd;
		if (!SetForegroundWindow(target))
		{
			/* Windows declined to move the foreground: the taskbar button flashes instead. */
			FLASHWINFO flash;
			memset(&flash, 0, sizeof flash);
			flash.cbSize = sizeof flash;
			flash.hwnd = n->hwnd;
			flash.dwFlags = FLASHW_TRAY;
			flash.uCount = 3;
			FlashWindowEx(&flash);
		}
		break;
	}
	case PF_CMD_FOCUS:
		if (!n->offscreen && (n->flags & PF_WINDOW_NO_FOCUS) == 0)
		{
			SetFocus(n->hwnd);
		}
		break;
	}
}

void pf_native_set_cursor(pf_native* n, pf_cursor cursor)
{
	if ((int)cursor < 0 || (int)cursor >= PF_CURSOR_COUNT)
	{
		cursor = PF_CURSOR_NORMAL;
	}
	n->cursor = cursor;
	n->cursor_handle = win.cursors[cursor];
	win_set_cursor_now(n);
}

void pf_native_set_capture(pf_native* n, bool capture)
{
	if (n->hwnd == NULL)
	{
		return;
	}
	/* Cleared before ReleaseCapture, so the WM_CAPTURECHANGED it sends is known to be the loop's own doing. */
	n->capturing = capture;
	if (capture)
	{
		SetCapture(n->hwnd);
	}
	else if (GetCapture() == n->hwnd)
	{
		ReleaseCapture();
	}
}

void win_apply_ime(pf_native* n)
{
	if (n->hwnd == NULL)
	{
		return;
	}
	associate_ime(n);
	const ld_rect caret = n->ime_caret;
	const bool empty = caret.right <= caret.left || caret.bottom <= caret.top;
	if (!n->ime_active || empty)
	{
		if (n->ime_caret_made)
		{
			DestroyCaret();
		}
		n->ime_caret_made = false;
		return;
	}
	/* A system caret at the place, so the system's accessibility and the input method's own windows follow the text. */
	if (!n->ime_caret_made && GetFocus() == n->hwnd)
	{
		const int w = caret.right - caret.left;
		const int h = caret.bottom - caret.top;
		n->ime_caret_made = CreateCaret(n->hwnd, NULL, w > 1 ? w : 1, h > 1 ? h : 1) != FALSE;
	}
	if (n->ime_caret_made)
	{
		SetCaretPos(caret.left, caret.top);
	}
	HIMC context = ImmGetContext(n->hwnd);
	if (context != NULL)
	{
		COMPOSITIONFORM composition;
		memset(&composition, 0, sizeof composition);
		composition.dwStyle = CFS_POINT;
		composition.ptCurrentPos.x = caret.left;
		composition.ptCurrentPos.y = caret.top;
		ImmSetCompositionWindow(context, &composition);
		CANDIDATEFORM candidate;
		memset(&candidate, 0, sizeof candidate);
		candidate.dwIndex = 0;
		candidate.dwStyle = CFS_CANDIDATEPOS;
		candidate.ptCurrentPos.x = caret.left;
		candidate.ptCurrentPos.y = caret.bottom;
		ImmSetCandidateWindow(context, &candidate);
		ImmReleaseContext(n->hwnd, context);
	}
}

void pf_native_set_ime(pf_native* n, bool active, ld_rect caret)
{
	n->ime_active = active;
	n->ime_caret = caret;
	win_apply_ime(n);
}

void pf_native_set_dark_caption(pf_native* n, bool dark)
{
	if (n->hwnd == NULL || (n->kind != PF_WINDOW_APP && n->kind != PF_WINDOW_DIALOG))
	{
		return;
	}
	n->dark_caption = dark;
	/* DWMWA_USE_IMMERSIVE_DARK_MODE, which Windows 10 before 20H1 numbers 19 and later builds 20. */
	const BOOL value = dark ? TRUE : FALSE;
	if (FAILED(DwmSetWindowAttribute(n->hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &value, sizeof value)))
	{
		DwmSetWindowAttribute(n->hwnd, 19, &value, sizeof value);
	}
	/* The title bar keeps the colours it was drawn in until it is drawn again. */
	RedrawWindow(n->hwnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
}

void pf_native_set_enabled(pf_native* n, bool enabled)
{
	if (n->hwnd == NULL)
	{
		return;
	}
	if (enabled)
	{
		if (n->disable_count != 0)
		{
			--n->disable_count;
		}
	}
	else
	{
		++n->disable_count;
	}
	EnableWindow(n->hwnd, n->disable_count == 0);
}

ld_point pf_native_to_screen(const pf_native* n, ld_point client)
{
	POINT p;
	p.x = client.x;
	p.y = client.y;
	if (n->hwnd != NULL)
	{
		ClientToScreen(n->hwnd, &p);
	}
	ld_point out;
	out.x = p.x;
	out.y = p.y;
	return out;
}

ld_point pf_native_from_screen(const pf_native* n, ld_point screen)
{
	POINT p;
	p.x = screen.x;
	p.y = screen.y;
	if (n->hwnd != NULL)
	{
		ScreenToClient(n->hwnd, &p);
	}
	ld_point out;
	out.x = p.x;
	out.y = p.y;
	return out;
}

void* pf_native_handle(const pf_native* n)
{
	return n != NULL ? (void*)n->hwnd : NULL;
}

bool pf_native_gpu(const pf_native* n)
{
	return n->gpu_ready;
}

bool pf_native_accessibility_wanted(const pf_native* n)
{
	return n->accessibility_wanted;
}

/* A test seam: what the UI Automation provider does when a client first asks for the window, and when the last has
   gone. */
void win_access_wanted_set(pf_native* n, bool wanted);
void win_access_wanted_set(pf_native* n, bool wanted)
{
	n->accessibility_wanted = wanted;
}

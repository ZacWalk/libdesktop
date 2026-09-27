// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows backend's own suite, in the system's words: the messages a window's procedure is sent - the
// pointer, the keyboard and its characters, the wheel, the keyboard coming and going, the session, the screen's
// density, the least size - reach the window's ui as a person's input does; a drawn caption's hit test answers
// HTCAPTION, its edges and the snap layouts' HTMAXBUTTON; windows and the popups a ui opens are owned, styled, cloaked
// and placed as Windows has them; and the clipboard's formats - CF_HTML, CF_HDROP, the drop effect, DIB and DIBV5, PNG
// - are written and read as other programs write and read them. The file dialogs are opt-in with LD_TEST_FILE_DIALOGS,
// answered by a hook on the dialog's thread as a person would.

#define COBJMACROS

#include "platform_win.h"

#include "audio_win.h"
#include "clipboard_formats_win.h"
#include "pf_internal.h"
#include "win_internal.h"

#include <dwmapi.h>
#include <imm.h>
#include <math.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>
#include <wtsapi32.h>

static ld_size size_of(int32_t width, int32_t height)
{
	ld_size s;
	s.width = width;
	s.height = height;
	return s;
}

static ld_point point_of(int32_t x, int32_t y)
{
	ld_point p;
	p.x = x;
	p.y = y;
	return p;
}

static pf_window_info info_of(uint64_t key)
{
	pf_window_info info;
	memset(&info, 0, sizeof info);
	(void)pf_window_get(key, &info);
	return info;
}

static int32_t scaled(int32_t logical, double scale)
{
	return (int32_t)lround((double)logical * scale);
}

static LRESULT hit(uint64_t key, ld_point at)
{
	POINT p;
	p.x = at.x;
	p.y = at.y;
	(void)ClientToScreen(pt_hwnd_of(key), &p);
	return pt_send(key, WM_NCHITTEST, 0, MAKELPARAM((WORD)(short)p.x, (WORD)(short)p.y));
}

static bool begin(dd_test* t, pt_fixture* f)
{
	pt_init(f, t);
	return DD_EXPECT_OK(t, pt_begin(f, NULL));
}

/* ---- Windows ---------------------------------------------------------------------------------------------------- */

static void test_the_commands_are_the_systems(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	const HWND hwnd = pt_hwnd_of(PT_MAIN);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_MAXIMISE));
	pt_pump_for(&f, 30);
	DD_EXPECT(t, IsZoomed(hwnd) != FALSE);
	DD_EXPECT(t, info_of(PT_MAIN).maximised);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_RESTORE));
	pt_pump_for(&f, 30);
	DD_EXPECT(t, IsZoomed(hwnd) == FALSE);
	wchar_t title[64];
	DD_EXPECT_OK(t, pf_window_set_title(PT_MAIN, dd_string_cstr("A new title")));
	(void)GetWindowTextW(hwnd, title, 64);
	DD_EXPECT(t, wcscmp(title, L"A new title") == 0);
	DD_EXPECT_OK(t, pf_window_set_title(PT_MAIN, dd_string_cstr("T\xc3\xadtulo \xe6\x97\xa5\xe6\x9c\xac")));
	(void)GetWindowTextW(hwnd, title, 64);
	DD_EXPECT(t, wcscmp(title, L"T\u00edtulo \u65e5\u672c") == 0);
	DD_EXPECT_OK(t, pf_window_set_size(PT_MAIN, size_of(400, 250)));
	pt_pump_for(&f, 40);
	RECT client;
	(void)GetClientRect(hwnd, &client);
	DD_EXPECT_EQ_I64(t, client.right, info_of(PT_MAIN).size.width);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_dialog_is_owned_and_modal(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, 1, 0, size_of(480, 300)));
	pf_window_desc dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.title = dd_string_cstr("dialog");
	dialog.size = size_of(300, 200);
	dialog.min_size = size_of(64, 64);
	dialog.kind = PF_WINDOW_DIALOG;
	dialog.owner = 1;
	dialog.flags = PF_WINDOW_MODAL;
	DD_EXPECT_OK(t, pt_open_desc(&f, 3, &dialog));
	DD_EXPECT(t, pt_wait_frames(&f, 3, 1));
	DD_EXPECT(t, GetWindow(pt_hwnd_of(3), GW_OWNER) == pt_hwnd_of(1));
	DD_EXPECT(t, IsWindowEnabled(pt_hwnd_of(1)) == FALSE);
	DD_EXPECT(t, (GetWindowLongPtrW(pt_hwnd_of(3), GWL_EXSTYLE) & WS_EX_APPWINDOW) == 0);
	DD_EXPECT_OK(t, pf_window_close(3));
	pt_pump_for(&f, 20);
	DD_EXPECT(t, IsWindowEnabled(pt_hwnd_of(1)) != FALSE);
	dialog.owner = PF_NO_WINDOW;
	dialog.flags = 0;
	DD_EXPECT_OK(t, pt_open_desc(&f, 4, &dialog));
	DD_EXPECT(t, pt_wait_frames(&f, 4, 1));
	DD_EXPECT(t, GetWindow(pt_hwnd_of(4), GW_OWNER) == pt_hwnd_of(1));
	DD_EXPECT_OK(t, pf_window_close(1));
	pt_pump_for(&f, 30);
	(void)pt_end(&f);
}

static void test_a_presentation_has_no_caption(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, 1, 0, size_of(480, 300)));
	pf_window_desc desc;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("slides");
	desc.kind = PF_WINDOW_PRESENTATION;
	desc.owner = 1;
	desc.placement.valid = true;
	desc.placement.bounds.left = 200;
	desc.placement.bounds.top = 220;
	desc.placement.bounds.right = 520;
	desc.placement.bounds.bottom = 440;
	DD_EXPECT_OK(t, pt_open_desc(&f, 2, &desc));
	DD_EXPECT(t, pt_wait_frames(&f, 2, 1));
	const HWND hwnd = pt_hwnd_of(2);
	const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
	DD_EXPECT(t, (ex & WS_EX_NOACTIVATE) != 0 && (ex & WS_EX_TOOLWINDOW) != 0);
	const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
	DD_EXPECT(t, (style & WS_POPUP) != 0 && (style & WS_CAPTION) != WS_CAPTION);
	DD_EXPECT(t, GetWindow(hwnd, GW_OWNER) == pt_hwnd_of(1));
	const RECT r = pt_frame_of(hwnd);
	DD_EXPECT_EQ_I64(t, 320, r.right - r.left);
	DD_EXPECT_EQ_I64(t, 220, r.bottom - r.top);
	DD_EXPECT_OK(t, pf_window_close(1));
	pt_pump_for(&f, 20);
	(void)pt_end(&f);
}

static void test_offscreen_windows_are_cloaked(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	const HWND hwnd = pt_hwnd_of(PT_MAIN);
	DWORD cloaked = 0;
	(void)DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
	DD_EXPECT(t, (cloaked & DWM_CLOAKED_APP) != 0);
	const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
	DD_EXPECT(t, (ex & WS_EX_TOOLWINDOW) != 0 && (ex & WS_EX_NOACTIVATE) != 0 && (ex & WS_EX_APPWINDOW) == 0);
	DD_EXPECT(t, IsWindowVisible(hwnd) != FALSE);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_the_dark_caption_is_set_in_dwm(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	BOOL dark = FALSE;
	DD_EXPECT_OK(t, pf_window_set_dark_caption(PT_MAIN, true));
	(void)DwmGetWindowAttribute(pt_hwnd_of(PT_MAIN), 20, &dark, sizeof dark);
	DD_EXPECT(t, dark != FALSE);
	DD_EXPECT_OK(t, pf_window_set_dark_caption(PT_MAIN, false));
	(void)DwmGetWindowAttribute(pt_hwnd_of(PT_MAIN), 20, &dark, sizeof dark);
	DD_EXPECT(t, dark == FALSE);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_the_least_size_is_the_systems(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	pf_window_desc plain;
	memset(&plain, 0, sizeof plain);
	plain.size = size_of(500, 250);
	plain.flags = PF_WINDOW_OFFSCREEN | PF_WINDOW_DRAWN_CAPTION;
	DD_EXPECT_OK(t, pt_open_desc(&f, PT_MAIN, &plain));
	DD_EXPECT(t, pt_wait_frames(&f, PT_MAIN, 1));
	pf_window_desc desc = plain;
	desc.size = size_of(500, 400);
	desc.min_size = size_of(300, 200);
	DD_EXPECT_OK(t, pt_open_desc(&f, 2, &desc));
	DD_EXPECT(t, pt_wait_frames(&f, 2, 1));
	/* An application's window that names no least size has 640 by 320, and opens no smaller. */
	pf_window_info info = info_of(PT_MAIN);
	MINMAXINFO mmi;
	memset(&mmi, 0, sizeof mmi);
	(void)pt_send(PT_MAIN, WM_GETMINMAXINFO, 0, (LPARAM)&mmi);
	DD_EXPECT_EQ_I64(t, scaled(640, info.scale), mmi.ptMinTrackSize.x);
	DD_EXPECT_EQ_I64(t, scaled(320, info.scale), mmi.ptMinTrackSize.y);
	DD_EXPECT_EQ_I64(t, scaled(640, info.scale), info.size.width);
	/* One that names its own has that. */
	info = info_of(2);
	memset(&mmi, 0, sizeof mmi);
	(void)pt_send(2, WM_GETMINMAXINFO, 0, (LPARAM)&mmi);
	DD_EXPECT_EQ_I64(t, scaled(300, info.scale), mmi.ptMinTrackSize.x);
	DD_EXPECT_EQ_I64(t, scaled(200, info.scale), mmi.ptMinTrackSize.y);
	DD_EXPECT_EQ_I64(t, scaled(500, info.scale), info.size.width);
	DD_EXPECT_OK(t, pf_window_close(2));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	pt_pump_for(&f, 10);
	(void)pt_end(&f);
}

static void test_a_density_change_reaches_the_ui(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_caption(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_settle(&f);
	pt_forget(&f);
	const double old_scale = info_of(PT_MAIN).scale;
	const double scale = old_scale == 1.25 ? 1.75 : 1.25;
	const UINT dpi = (UINT)lround(96.0 * scale);
	RECT suggested = pt_frame_of(pt_hwnd_of(PT_MAIN));
	suggested.right = suggested.left + (LONG)lround(480 * scale);
	suggested.bottom = suggested.top + (LONG)lround(300 * scale);
	(void)pt_send(PT_MAIN, WM_DPICHANGED, MAKEWPARAM(dpi, dpi), (LPARAM)&suggested);
	pt_pump_for(&f, 60);
	pf_window_info info = info_of(PT_MAIN);
	DD_EXPECT_NEAR(t, scale, info.scale, 0.0001);
	DD_EXPECT_EQ_I64(t, scaled(480, scale), info.size.width);
	DD_EXPECT_EQ_I64(t, scaled(300, scale), info.size.height);
	const pt_heard* told = pt_last(&f, UI_EV_SCALE);
	if (DD_EXPECT(t, told != NULL))
	{
		DD_EXPECT_NEAR(t, scale, told->number, 0.0001);
	}
	DD_EXPECT_NEAR(t, scale, (double)pt_view_of(&f, PT_MAIN)->view.scale, 0.0001);
	/* At 125% or 175%, six DIPs end on a half pixel. The UI's last painted pixel stays in the client area. */
	const int32_t bottom = info.size.height - (int32_t)(6.0 * scale);
	DD_EXPECT_EQ_I64(t, HTCLIENT, hit(PT_MAIN, point_of(info.size.width / 2, bottom - 1)));
	DD_EXPECT_EQ_I64(t, HTBOTTOM, hit(PT_MAIN, point_of(info.size.width / 2, bottom)));
	RECT back = pt_frame_of(pt_hwnd_of(PT_MAIN));
	back.right = back.left + 480;
	back.bottom = back.top + 300;
	(void)pt_send(PT_MAIN, WM_DPICHANGED, MAKEWPARAM(96, 96), (LPARAM)&back);
	pt_pump_for(&f, 60);
	info = info_of(PT_MAIN);
	DD_EXPECT_NEAR(t, 1.0, info.scale, 0.0001);
	DD_EXPECT_EQ_I64(t, 480, info.size.width);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- The drawn caption ------------------------------------------------------------------------------------------ */

static void test_the_caption_answers_the_hit_test(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_caption(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_settle(&f);
	ld_point title;
	ld_point minimise;
	ld_point maximise;
	ld_point close_box;
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_TITLE, &title));
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_MINIMISE, &minimise));
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_MAXIMISE, &maximise));
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_CLOSE, &close_box));
	DD_EXPECT_EQ_I64(t, HTCAPTION, hit(PT_MAIN, title));
	DD_EXPECT_EQ_I64(t, HTCLIENT, hit(PT_MAIN, minimise));
	DD_EXPECT_EQ_I64(t, HTCLIENT, hit(PT_MAIN, close_box));
	DD_EXPECT_EQ_I64(t, win_is_windows_11() ? HTMAXBUTTON : HTCLIENT, hit(PT_MAIN, maximise));
	pf_window_info info = info_of(PT_MAIN);
	const int32_t w = info.size.width;
	const int32_t h = info.size.height;
	DD_EXPECT_EQ_I64(t, HTCLIENT, hit(PT_MAIN, point_of(w / 2, h - 60)));
	DD_EXPECT_EQ_I64(t, HTLEFT, hit(PT_MAIN, point_of(1, h / 2)));
	DD_EXPECT_EQ_I64(t, HTRIGHT, hit(PT_MAIN, point_of(w - 2, h / 2)));
	DD_EXPECT_EQ_I64(t, HTBOTTOM, hit(PT_MAIN, point_of(w / 2, h - 2)));
	DD_EXPECT_EQ_I64(t, HTBOTTOMRIGHT, hit(PT_MAIN, point_of(w - 2, h - 2)));
	DD_EXPECT_EQ_I64(t, HTTOPLEFT, hit(PT_MAIN, point_of(1, 1)));
	DD_EXPECT_EQ_U64(t, PF_HIT_RESIZE_LEFT, pf_window_hit(PT_MAIN, point_of(1, h / 2)));
	/* Maximised, there is nothing to resize, and the button is a plain control. */
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_MAXIMISE));
	pt_pump_for(&f, 60);
	info = info_of(PT_MAIN);
	DD_EXPECT(t, info.maximised);
	DD_EXPECT_EQ_I64(t, HTCLIENT, hit(PT_MAIN, point_of(1, info.size.height / 2)));
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_MAXIMISE, &maximise));
	DD_EXPECT_EQ_I64(t, HTCLIENT, hit(PT_MAIN, maximise));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_fixed_window_has_no_edges(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_caption(&f, PT_MAIN, PF_WINDOW_FIXED_SIZE, size_of(480, 300)));
	pt_settle(&f);
	const pf_window_info info = info_of(PT_MAIN);
	DD_EXPECT_EQ_I64(t, HTCLIENT, hit(PT_MAIN, point_of(1, info.size.height / 2)));
	DD_EXPECT_EQ_I64(t, HTCLIENT, hit(PT_MAIN, point_of(info.size.width - 2, info.size.height - 2)));
	DD_EXPECT(t, (GetWindowLongPtrW(pt_hwnd_of(PT_MAIN), GWL_STYLE) & WS_THICKFRAME) == 0);
	ld_point maximise;
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_MAXIMISE, &maximise));
	DD_EXPECT_EQ_I64(t, HTCLIENT, hit(PT_MAIN, maximise));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_the_maximise_button_takes_the_systems_messages(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_caption(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_settle(&f);
	ld_point maximise;
	DD_EXPECT(t, pt_caption_centre(&f, PT_CAPTION_MAXIMISE, &maximise));
	POINT p;
	p.x = maximise.x;
	p.y = maximise.y;
	(void)ClientToScreen(pt_hwnd_of(PT_MAIN), &p);
	const LPARAM screen = MAKELPARAM((WORD)(short)p.x, (WORD)(short)p.y);
	(void)pt_send(PT_MAIN, WM_NCMOUSEMOVE, HTMAXBUTTON, screen);
	(void)pt_send(PT_MAIN, WM_NCLBUTTONDOWN, HTMAXBUTTON, screen);
	(void)pt_send(PT_MAIN, WM_NCLBUTTONUP, HTMAXBUTTON, screen);
	pt_pump_for(&f, 60);
	DD_EXPECT(t, info_of(PT_MAIN).maximised);
	pf_pointer pointer;
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT_EQ_I64(t, maximise.x, pointer.at.x);
	DD_EXPECT_EQ_U64(t, 0, pointer.buttons);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* Within what a maximised drawn caption leaves for a taskbar that hides itself. */
static bool within_a_pixel(LONG a, LONG b)
{
	return a - b <= 2 && b - a <= 2;
}

static void test_a_drawn_captions_client_is_the_window(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open_caption(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_settle(&f);
	const HWND hwnd = pt_hwnd_of(PT_MAIN);
	RECT window;
	RECT client;
	(void)GetWindowRect(hwnd, &window);
	(void)GetClientRect(hwnd, &client);
	DD_EXPECT_EQ_I64(t, window.right - window.left, client.right);
	DD_EXPECT_EQ_I64(t, window.bottom - window.top, client.bottom);
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_MAXIMISE));
	pt_pump_for(&f, 80);
	MONITORINFO monitor;
	memset(&monitor, 0, sizeof monitor);
	monitor.cbSize = sizeof monitor;
	DD_EXPECT(t, GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE);
	(void)GetClientRect(hwnd, &client);
	POINT origin;
	origin.x = 0;
	origin.y = 0;
	(void)ClientToScreen(hwnd, &origin);
	DD_EXPECT(t, within_a_pixel(client.right, monitor.rcWork.right - monitor.rcWork.left));
	DD_EXPECT(t, within_a_pixel(client.bottom, monitor.rcWork.bottom - monitor.rcWork.top));
	DD_EXPECT(t, within_a_pixel(origin.x, monitor.rcWork.left) && within_a_pixel(origin.y, monitor.rcWork.top));
	DD_EXPECT_OK(t, pf_window_command(PT_MAIN, PF_CMD_RESTORE));
	pt_pump_for(&f, 80);
	(void)GetWindowRect(hwnd, &window);
	(void)GetClientRect(hwnd, &client);
	DD_EXPECT_EQ_I64(t, window.right - window.left, client.right);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- The popups a ui opens -------------------------------------------------------------------------------------- */

static pf_window* popup_of_main(void)
{
	pf_window* owner = pf_window_find(PT_MAIN);
	for (uint32_t i = 0; owner != NULL; ++i)
	{
		pf_window* p = pf_window_at(i);
		if (p == NULL)
		{
			break;
		}
		if (p->kind == PF_WINDOW_POPUP && p->owner == owner && !p->closing && p->framed && p->frames >= 1)
		{
			return p;
		}
	}
	return NULL;
}

static bool popup_framed(pt_fixture* f, void* ctx)
{
	(void)f;
	(void)ctx;
	return popup_of_main() != NULL;
}

static void test_a_ui_dialog_is_an_owned_window(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(640, 480)));
	pt_view* dialog = pt_show_dialog(&f, PT_MAIN, 0);
	DD_EXPECT(t, dialog != NULL && pt_pump_until(&f, popup_framed, NULL, PT_PATIENCE_MS));
	const pf_window* p = popup_of_main();
	if (DD_EXPECT(t, p != NULL && dialog != NULL))
	{
		const HWND popup = p->native->hwnd;
		DD_EXPECT(t, IsWindow(popup) != FALSE);
		DD_EXPECT(t, GetWindow(popup, GW_OWNER) == pt_hwnd_of(PT_MAIN));
		DD_EXPECT(t, (GetWindowLongPtrW(popup, GWL_EXSTYLE) & WS_EX_APPWINDOW) == 0);
		/* Its client area lies where the owner's ui put it. */
		POINT client;
		client.x = 0;
		client.y = 0;
		(void)ClientToScreen(popup, &client);
		POINT expected;
		expected.x = p->bounds_in_owner.left;
		expected.y = p->bounds_in_owner.top;
		(void)ClientToScreen(pt_hwnd_of(PT_MAIN), &expected);
		DD_EXPECT(t, within_a_pixel(client.x, expected.x) && within_a_pixel(client.y, expected.y));
		/* The pointer over it is the owner's ui's: the shape it asks for is the one the popup shows. */
		DD_EXPECT_OK(t, pf_window_set_cursor(PT_MAIN, PF_CURSOR_TEXT));
		(void)SendMessageW(popup, WM_SETCURSOR, (WPARAM)popup, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
		DD_EXPECT(t, GetCursor() == LoadCursorW(NULL, IDC_IBEAM));
		/* A press on the dialog's button, sent to its window, reaches the dialog's view. */
		const ui_control* c = (const ui_control*)ui_state(&dialog->view, PT_ID_BUTTON);
		if (DD_EXPECT(t, c != NULL))
		{
			const float scale = dialog->view.scale > 0.0f ? dialog->view.scale : 1.0f;
			ld_point at;
			at.x = (int32_t)((dialog->view.bounds.x + c->bounds.x + c->bounds.width * 0.5f) * scale);
			at.y = (int32_t)((dialog->view.bounds.y + c->bounds.y + c->bounds.height * 0.5f) * scale);
			pt_forget(&f);
			const LPARAM lparam = pt_point_lparam(at);
			(void)SendMessageW(popup, WM_MOUSEMOVE, 0, lparam);
			(void)SendMessageW(popup, WM_LBUTTONDOWN, MK_LBUTTON, lparam);
			(void)SendMessageW(popup, WM_LBUTTONUP, 0, lparam);
			pt_pump_for(&f, 10);
			const pt_heard* press = pt_last(&f, UI_EV_PRESS);
			DD_EXPECT(t, press != NULL && press->id == PT_ID_BUTTON);
		}
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	pt_pump_for(&f, 20);
	(void)pt_end(&f);
}

/* ---- Input ------------------------------------------------------------------------------------------------------ */

static uint32_t close_on_press(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)f;
	(void)view;
	(void)reply;
	if (e->type == UI_EV_PRESS && e->id == PT_ID_BUTTON)
	{
		(void)pf_window_close(window);
	}
	return UI_DEFAULT;
}

static void test_the_pointers_messages_press_a_button(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 320)));
	pt_settle(&f);
	pt_forget(&f);
	ld_point button;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &button));
	const LPARAM lparam = pt_point_lparam(button);
	(void)pt_send(PT_MAIN, WM_MOUSEMOVE, 0, lparam);
	(void)pt_send(PT_MAIN, WM_LBUTTONDOWN, MK_LBUTTON, lparam);
	/* A press holds the pointer until it is let go. */
	DD_EXPECT(t, GetCapture() == pt_hwnd_of(PT_MAIN));
	(void)pt_send(PT_MAIN, WM_LBUTTONUP, 0, lparam);
	DD_EXPECT(t, GetCapture() != pt_hwnd_of(PT_MAIN));
	const pt_heard* press = pt_last(&f, UI_EV_PRESS);
	DD_EXPECT(t, press != NULL && press->id == PT_ID_BUTTON && press->via == UI_VIA_POINTER);
	/* A double click on the canvas is its second press, of two clicks. */
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	pt_forget(&f);
	const LPARAM at = pt_point_lparam(canvas);
	(void)pt_send(PT_MAIN, WM_MOUSEMOVE, 0, at);
	(void)pt_send(PT_MAIN, WM_LBUTTONDOWN, MK_LBUTTON, at);
	(void)pt_send(PT_MAIN, WM_LBUTTONUP, 0, at);
	(void)pt_send(PT_MAIN, WM_LBUTTONDBLCLK, MK_LBUTTON, at);
	(void)pt_send(PT_MAIN, WM_LBUTTONUP, 0, at);
	uint32_t doubles = 0;
	for (uint32_t i = 0; i < f.heard_count; ++i)
	{
		const pt_heard* h = &f.heard[i];
		if (h->type == UI_EV_POINTER && h->value == UI_IN_POINTER_DOWN && ((h->item >> 40) & 0xFF) == 2)
		{
			++doubles;
		}
	}
	DD_EXPECT_EQ_U64(t, 1, doubles);
	/* The side buttons are the keyboard's browser keys, Back and Forward: held while the button is, and heard as the
	   key by the control that has the keyboard. */
	DD_EXPECT(t, ui_focus(&pt_view_of(&f, PT_MAIN)->view, PT_ID_CANVAS));
	pt_view_of(&f, PT_MAIN)->canvas.wants |= UI_CANVAS_KEYS;
	pt_forget(&f);
	(void)pt_send(PT_MAIN, WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON1), at);
	DD_EXPECT(t, pf_key_down(PF_KEY_BROWSER_BACK));
	(void)pt_send(PT_MAIN, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON1), at);
	DD_EXPECT(t, !pf_key_down(PF_KEY_BROWSER_BACK));
	(void)pt_send(PT_MAIN, WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON2), at);
	DD_EXPECT(t, pf_key_down(PF_KEY_BROWSER_FORWARD));
	(void)pt_send(PT_MAIN, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2), at);
	uint32_t back = 0;
	uint32_t forward = 0;
	for (uint32_t i = 0; i < f.heard_count; ++i)
	{
		const pt_heard* h = &f.heard[i];
		if (h->type == UI_EV_KEY && h->value == UI_IN_KEY_DOWN && (h->item & 0xFFFF) == PF_KEY_BROWSER_BACK)
		{
			++back;
		}
		if (h->type == UI_EV_KEY && h->value == UI_IN_KEY_DOWN && (h->item & 0xFFFF) == PF_KEY_BROWSER_FORWARD)
		{
			++forward;
		}
	}
	DD_EXPECT_EQ_U64(t, 1, back);
	DD_EXPECT_EQ_U64(t, 1, forward);
	/* A press whose view closes the window. */
	f.on_event = close_on_press;
	(void)pt_send(PT_MAIN, WM_MOUSEMOVE, 0, lparam);
	(void)pt_send(PT_MAIN, WM_LBUTTONDOWN, MK_LBUTTON, lparam);
	(void)pt_send(PT_MAIN, WM_LBUTTONUP, 0, lparam);
	pt_pump_for(&f, 30);
	DD_EXPECT(t, !pf_window_exists(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_lost_capture_cancels_the_press(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 320)));
	pt_settle(&f);
	pt_forget(&f);
	ld_point button;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_BUTTON, &button));
	const LPARAM lparam = pt_point_lparam(button);
	(void)pt_send(PT_MAIN, WM_MOUSEMOVE, 0, lparam);
	(void)pt_send(PT_MAIN, WM_LBUTTONDOWN, MK_LBUTTON, lparam);
	DD_EXPECT(t, GetCapture() == pt_hwnd_of(PT_MAIN));
	(void)ReleaseCapture();
	(void)pt_send(PT_MAIN, WM_LBUTTONUP, 0, lparam);
	pt_pump_for(&f, 10);
	DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_PRESS));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_the_pointer_is_polled(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	const LPARAM at = MAKELPARAM(33, 44);
	(void)pt_send(PT_MAIN, WM_MOUSEMOVE, 0, at);
	pf_pointer pointer;
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT_EQ_I64(t, 33, pointer.at.x);
	DD_EXPECT_EQ_I64(t, 44, pointer.at.y);
	DD_EXPECT(t, pointer.inside);
	(void)pt_send(PT_MAIN, WM_LBUTTONDOWN, MK_LBUTTON, at);
	(void)pt_send(PT_MAIN, WM_RBUTTONDOWN, MK_LBUTTON | MK_RBUTTON, at);
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT_EQ_U64(t, 5, pointer.buttons);
	(void)pt_send(PT_MAIN, WM_LBUTTONUP, MK_RBUTTON, at);
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT_EQ_U64(t, 4, pointer.buttons);
	(void)pt_send(PT_MAIN, WM_RBUTTONUP, 0, at);
	(void)pt_send(PT_MAIN, WM_MOUSELEAVE, 0, 0);
	DD_EXPECT_OK(t, pf_window_pointer(PT_MAIN, &pointer));
	DD_EXPECT_EQ_U64(t, 0, pointer.buttons);
	DD_EXPECT(t, !pointer.inside);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_the_uis_cursor_is_the_systems(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 320)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	v->canvas.wants |= UI_CANVAS_HOVER;
	v->canvas.cursor = UI_CURSOR_TEXT;
	ui_update(&v->view, PT_ID_CANVAS);
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	/* No pass between the move and the system's asking: the pointer is not really over the cloaked window, and the
	   leave Windows posts for it as the move is tracked would put the arrow back first. */
	(void)pt_send(PT_MAIN, WM_MOUSEMOVE, 0, pt_point_lparam(canvas));
	(void)pt_send(PT_MAIN, WM_SETCURSOR, (WPARAM)pt_hwnd_of(PT_MAIN), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
	DD_EXPECT(t, GetCursor() == LoadCursorW(NULL, IDC_IBEAM));
	v->canvas.cursor = UI_CURSOR_SIZE_H;
	ui_update(&v->view, PT_ID_CANVAS);
	(void)pt_send(PT_MAIN, WM_MOUSEMOVE, 0, pt_point_lparam(canvas));
	(void)pt_send(PT_MAIN, WM_SETCURSOR, (WPARAM)pt_hwnd_of(PT_MAIN), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
	DD_EXPECT(t, GetCursor() == LoadCursorW(NULL, IDC_SIZEWE));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void send_char(uint64_t key, WPARAM c)
{
	(void)pt_send(key, WM_CHAR, c, 1);
}

static void test_keys_and_characters_reach_the_edit(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 320)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	pt_os_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_EDIT));
	(void)pt_send(PT_MAIN, WM_KEYDOWN, VK_LEFT, 1);
	DD_EXPECT(t, pf_key_down(PF_KEY_LEFT));
	(void)pt_send(PT_MAIN, WM_KEYUP, VK_LEFT, (LPARAM)0xC0000001u);
	DD_EXPECT(t, !pf_key_down(PF_KEY_LEFT));
	send_char(PT_MAIN, 'a');
	send_char(PT_MAIN, 0xE9);
	send_char(PT_MAIN, 0x65E5);
	send_char(PT_MAIN, 0xD83D);
	send_char(PT_MAIN, 0xDE00);
	/* Half a pair, alone, and control characters, type nothing. */
	send_char(PT_MAIN, 0xDE00);
	send_char(PT_MAIN, 0x01);
	send_char(PT_MAIN, 0x1B);
	DD_EXPECT_STR(t, "a\xC3\xA9\xE6\x97\xA5\xF0\x9F\x98\x80", dd_string_cstr(v->edit_text));
	/* A key held down repeats, and says so. */
	v->canvas.wants |= UI_CANVAS_KEYS;
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_CANVAS));
	pt_forget(&f);
	(void)pt_send(PT_MAIN, WM_KEYDOWN, 'Q', 1);
	(void)pt_send(PT_MAIN, WM_KEYDOWN, 'Q', (LPARAM)(1u | (1u << 30)));
	(void)pt_send(PT_MAIN, WM_KEYUP, 'Q', (LPARAM)0xC0000001u);
	uint32_t first = 0;
	uint32_t repeated = 0;
	for (uint32_t i = 0; i < f.heard_count; ++i)
	{
		const pt_heard* h = &f.heard[i];
		if (h->type == UI_EV_KEY && h->value == UI_IN_KEY_DOWN && (h->item & 0xFFFF) == 'Q')
		{
			if (((h->item >> 16) & PF_MOD_REPEAT) != 0)
			{
				++repeated;
			}
			else
			{
				++first;
			}
		}
	}
	DD_EXPECT_EQ_U64(t, 1, first);
	DD_EXPECT_EQ_U64(t, 1, repeated);
	/* Alt and F10 are the system's keys, and reach the ui all the same. */
	(void)pt_send(PT_MAIN, WM_SYSKEYDOWN, VK_MENU, (LPARAM)(1u | (1u << 29)));
	DD_EXPECT(t, pf_key_down(PF_KEY_ALT));
	(void)pt_send(PT_MAIN, WM_SYSKEYUP, VK_MENU, (LPARAM)0xC0000001u);
	DD_EXPECT(t, !pf_key_down(PF_KEY_ALT));
	pt_forget(&f);
	(void)pt_send(PT_MAIN, WM_SYSKEYDOWN, VK_F10, 1);
	(void)pt_send(PT_MAIN, WM_SYSKEYUP, VK_F10, (LPARAM)0xC0000001u);
	uint32_t f10 = 0;
	for (uint32_t i = 0; i < f.heard_count; ++i)
	{
		if (f.heard[i].type == UI_EV_KEY && (f.heard[i].item & 0xFFFF) == PF_KEY_F10)
		{
			++f10;
		}
	}
	DD_EXPECT(t, f10 >= 1);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_the_wheel_message_scrolls(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 320)));
	pt_forget(&f);
	ld_point canvas;
	DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas));
	(void)pt_send(PT_MAIN, WM_MOUSEMOVE, 0, pt_point_lparam(canvas));
	POINT screen;
	screen.x = canvas.x;
	screen.y = canvas.y;
	(void)ClientToScreen(pt_hwnd_of(PT_MAIN), &screen);
	/* A notch towards the user scrolls the content up: 48 pixels at the window's scale. */
	(void)pt_send(PT_MAIN, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(short)-120),
	              MAKELPARAM((WORD)(short)screen.x, (WORD)(short)screen.y));
	const double scale = info_of(PT_MAIN).scale;
	const pt_heard* wheel = NULL;
	for (uint32_t i = 0; i < f.heard_count; ++i)
	{
		if (f.heard[i].type == UI_EV_POINTER && f.heard[i].value == UI_IN_WHEEL)
		{
			wheel = &f.heard[i];
		}
	}
	if (DD_EXPECT(t, wheel != NULL))
	{
		/* So many whole pixels, which the canvas hears in its dips. */
		DD_EXPECT_NEAR(t, (double)lround(48.0 * scale) / scale, wheel->number, 0.01);
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_the_keyboard_comes_and_goes(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_os_focus(PT_MAIN, true);
	pt_pump_for(&f, 10);
	DD_EXPECT(t, info_of(PT_MAIN).focused);
	(void)pt_send(PT_MAIN, WM_KEYDOWN, 'A', 1);
	DD_EXPECT(t, pf_key_down('A'));
	pt_os_focus(PT_MAIN, false);
	pt_pump_for(&f, 10);
	DD_EXPECT(t, !info_of(PT_MAIN).focused);
	DD_EXPECT(t, !pf_key_down('A'));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void heard_system(void* ctx, pf_system_event event)
{
	*(uint32_t*)ctx |= 1u << (uint32_t)event;
}

/* The session's messages come to the loop's hidden window, which tells the run's listener. */
static void test_the_session_is_heard(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	uint32_t seen = 0;
	DD_EXPECT_OK(t, pf_system_listen(heard_system, &seen));
	DD_EXPECT(t, win.sink != NULL);
	(void)SendMessageW(win.sink, WM_WTSSESSION_CHANGE, WTS_SESSION_LOCK, 0);
	pt_pump_for(&f, 20);
	DD_EXPECT(t, (seen & (1u << PF_SYS_SCREEN_LOCKED)) != 0);
	(void)SendMessageW(win.sink, WM_WTSSESSION_CHANGE, WTS_SESSION_UNLOCK, 0);
	/* A setting that is not the colours' is the system's options. */
	(void)SendMessageW(win.sink, WM_SETTINGCHANGE, SPI_SETWHEELSCROLLLINES, 0);
	pt_pump_for(&f, 20);
	DD_EXPECT(t, (seen & (1u << PF_SYS_SCREEN_UNLOCKED)) != 0);
	DD_EXPECT(t, (seen & (1u << PF_SYS_OPTIONS_CHANGED)) != 0);
	DD_EXPECT_OK(t, pf_system_listen(NULL, NULL));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* A client asking for the window's tree - WM_GETOBJECT for UI Automation's root - is answered with the provider, and
   handed the tree at the next pass, with no frame drawn for it. */
static bool access_told(pt_fixture* f, void* ctx)
{
	(void)f;
	(void)ctx;
	const pf_window* w = pf_window_find(PT_MAIN);
	return w != NULL && w->access_told;
}

enum
{
	PT_UIA_ROOT_OBJECT_ID = -25 /* UiaRootObjectId */
};

static void test_an_assistive_technology_is_told_the_tree(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_settle(&f);
	DD_EXPECT(t, !access_told(&f, NULL));
	const uint64_t frames = pt_frames(PT_MAIN);
	DD_EXPECT(t, pt_send(PT_MAIN, WM_GETOBJECT, 0, (LPARAM)PT_UIA_ROOT_OBJECT_ID) != 0);
	DD_EXPECT(t, pt_pump_until(&f, access_told, NULL, 1000));
	DD_EXPECT_EQ_U64(t, frames, pt_frames(PT_MAIN));
	/* Another object of the window's is not the provider's. */
	DD_EXPECT_EQ_I64(t, 0, win_access_get_object(pf_window_find(PT_MAIN)->native, 0, (LPARAM)OBJID_CLIENT));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- The clipboard's formats ------------------------------------------------------------------------------------ */

static const char clip_fragment[] = "Services \xC3\xA9 \xE2\x9C\x93\r\nsecond line\tend";

static void test_cf_html_is_written_and_read(dd_test* t)
{
	static uint8_t storage[4096];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_u8_make(storage, sizeof storage));
	dd_view_u8 html;
	DD_EXPECT_OK(t, win_encode_html(dd_string_cstr(clip_fragment), &arena, &html));
	const size_t fragment = strlen(clip_fragment);
	DD_EXPECT(t, html.len > 105 && memcmp(html.p, "Version:0.9", 11) == 0);
	DD_EXPECT(t, pt_bytes_hold(html, "StartHTML:0000000105"));
	DD_EXPECT(t, pt_bytes_hold(html, "StartFragment:0000000139"));
	char end[48];
	(void)snprintf(end, sizeof end, "EndFragment:%010u", (unsigned)(139 + fragment));
	DD_EXPECT(t, pt_bytes_hold(html, end));
	(void)snprintf(end, sizeof end, "EndHTML:%010u", (unsigned)(139 + fragment + 34));
	DD_EXPECT(t, pt_bytes_hold(html, end));
	dd_string back;
	DD_EXPECT_OK(t, win_decode_html(html, &back));
	DD_EXPECT_STR(t, clip_fragment, back);
	/* A header with no fragment's offsets is no HTML. */
	static const char no_offsets[] = "Version:0.9\r\nStartHTML:0000000000\r\n";
	dd_string none;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 win_decode_html(dd_view_u8_make((const uint8_t*)no_offsets, sizeof no_offsets - 1), &none));
}

static void test_cf_hdrop_is_written_and_read(dd_test* t)
{
	static uint8_t storage[4096];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_u8_make(storage, sizeof storage));
	static const dd_string files[] = {DD_STR("C:\\services\\first file.png"),
	                                  DD_STR("C:\\services\\\xC3\xA9t\xC3\xA9.txt")};
	dd_view_string list;
	list.p = files;
	list.len = 2;
	dd_view_u8 bytes;
	DD_EXPECT_OK(t, win_encode_hdrop(list, &arena, &bytes));
	DD_EXPECT(t, bytes.len > 20);
	const DROPFILES* header = (const DROPFILES*)(const void*)bytes.p;
	DD_EXPECT_EQ_U64(t, 20, header->pFiles);
	DD_EXPECT(t, header->fWide != FALSE);
	/* The names as UTF-16, each ended by a NUL, and the list by another. */
	DD_EXPECT(t, bytes.p[bytes.len - 1] == 0 && bytes.p[bytes.len - 2] == 0 && bytes.p[bytes.len - 3] == 0 &&
	                 bytes.p[bytes.len - 4] == 0);
	dd_view_string back;
	DD_EXPECT_OK(t, win_decode_hdrop(bytes, &arena, &back));
	DD_EXPECT_EQ_U64(t, 2, back.len);
	if (back.len == 2)
	{
		DD_EXPECT_STR(t, "C:\\services\\first file.png", back.p[0]);
		DD_EXPECT_STR(t, "C:\\services\\\xC3\xA9t\xC3\xA9.txt", back.p[1]);
	}
	/* A header cut short, and a list with no end, are refused. */
	dd_view_string none;
	DD_EXPECT_STATUS(t, DD_IO, win_decode_hdrop(dd_view_u8_make(bytes.p, 19), &arena, &none));
	DD_EXPECT_STATUS(t, DD_IO, win_decode_hdrop(dd_view_u8_make(bytes.p, bytes.len - 2), &arena, &none));
}

/* A list longer than 65,536 files, as the platform writes one, is read back whole: its arena is the only limit. */
static void test_a_long_cf_hdrop_is_read_whole(dd_test* t)
{
	enum
	{
		FILES = 70000
	};
	static uint8_t bytes[sizeof(DROPFILES) + (FILES * 2 + 1) * sizeof(wchar_t)];
	static uint8_t storage[4u << 20];
	DROPFILES header;
	memset(&header, 0, sizeof header);
	header.pFiles = sizeof header;
	header.fWide = TRUE;
	memcpy(bytes, &header, sizeof header);
	wchar_t* list = (wchar_t*)(void*)(bytes + sizeof header);
	for (size_t i = 0; i < FILES; ++i)
	{
		list[2 * i] = (wchar_t)(L'a' + i % 26);
		list[2 * i + 1] = 0;
	}
	list[2 * FILES] = 0;
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_u8_make(storage, sizeof storage));
	dd_view_string back;
	if (DD_EXPECT_OK(t, win_decode_hdrop(dd_view_u8_make(bytes, sizeof bytes), &arena, &back)) &&
	    DD_EXPECT_EQ_U64(t, FILES, back.len))
	{
		DD_EXPECT_STR(t, "a", back.p[0]);
		DD_EXPECT_STR(t, "h", back.p[FILES - 1]); /* 69,999 % 26 == 7 */
	}
}

static void test_the_drop_effect_is_written_and_read(dd_test* t)
{
	static uint8_t storage[256];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_u8_make(storage, sizeof storage));
	dd_view_u8 move;
	dd_view_u8 copy;
	DD_EXPECT_OK(t, win_encode_effect(true, &arena, &move));
	DD_EXPECT_OK(t, win_encode_effect(false, &arena, &copy));
	static const uint8_t two[4] = {2, 0, 0, 0};
	static const uint8_t one[4] = {1, 0, 0, 0};
	DD_EXPECT_BYTES(t, dd_view_u8_make(two, 4), move);
	DD_EXPECT_BYTES(t, dd_view_u8_make(one, 4), copy);
	DD_EXPECT(t, win_decode_effect_is_move(move));
	DD_EXPECT(t, !win_decode_effect_is_move(copy));
	DD_EXPECT(t, !win_decode_effect_is_move(dd_view_u8_make(move.p, 3)));
}

/* A 5 by 3 picture whose alpha varies, top-down BGRA8. */
static uint32_t clip_pixels[15];

static dd_image_view clip_picture(void)
{
	for (uint32_t i = 0; i < 15; ++i)
	{
		clip_pixels[i] = (255u - i * 16u) << 24 | (i * 17u) << 16 | (255u - i * 9u) << 8 | (i * 5u);
	}
	dd_image_view v;
	memset(&v, 0, sizeof v);
	v.pixels = (const uint8_t*)clip_pixels;
	v.stride = 20;
	v.width = 5;
	v.height = 3;
	v.format = DD_PIXEL_BGRA8;
	return v;
}

static uint32_t slice_pixel(const dd_image_slice* s, int32_t x, int32_t y)
{
	const uint8_t* p = s->pixels + (ptrdiff_t)y * s->stride + (ptrdiff_t)x * 4;
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | (uint32_t)p[0];
}

static void test_a_dib_is_written_and_read(dd_test* t)
{
	static uint8_t storage[8192];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_u8_make(storage, sizeof storage));
	const dd_image_view picture = clip_picture();
	dd_view_u8 v5;
	dd_view_u8 dib;
	DD_EXPECT_OK(t, win_encode_dib(&picture, true, &arena, &v5));
	DD_EXPECT_OK(t, win_encode_dib(&picture, false, &arena, &dib));
	DD_EXPECT_EQ_U64(t, 124 + 60, v5.len);
	DD_EXPECT_EQ_U64(t, 40 + 60, dib.len);
	const BITMAPV5HEADER* h5 = (const BITMAPV5HEADER*)(const void*)v5.p;
	DD_EXPECT_EQ_U64(t, 32, h5->bV5BitCount);
	DD_EXPECT_EQ_U64(t, 1, h5->bV5Planes);
	DD_EXPECT(t, h5->bV5Height > 0);
	DD_EXPECT_EQ_U64(t, 0x00FF0000u, h5->bV5RedMask);
	DD_EXPECT_EQ_U64(t, 0x0000FF00u, h5->bV5GreenMask);
	DD_EXPECT_EQ_U64(t, 0x000000FFu, h5->bV5BlueMask);
	DD_EXPECT_EQ_U64(t, 0xFF000000u, h5->bV5AlphaMask);
	dd_image_slice back;
	DD_EXPECT_OK(t, win_decode_dib(v5, &arena, &back));
	uint32_t wrong = 0;
	for (int32_t i = 0; i < 15 && back.width == 5; ++i)
	{
		if (slice_pixel(&back, i % 5, i / 5) != clip_pixels[i])
		{
			++wrong;
		}
	}
	DD_EXPECT_EQ_U64(t, 0, wrong);
	/* A plain DIB reads opaque. */
	dd_image_slice opaque;
	DD_EXPECT_OK(t, win_decode_dib(dib, &arena, &opaque));
	DD_EXPECT(t, opaque.width == 5 && (slice_pixel(&opaque, 0, 0) >> 24) == 0xFF);
	/* An 8-bit one is not taken, and a header cut short is no picture. */
	BITMAPINFOHEADER eight;
	memset(&eight, 0, sizeof eight);
	eight.biSize = sizeof eight;
	eight.biWidth = 2;
	eight.biHeight = 2;
	eight.biPlanes = 1;
	eight.biBitCount = 8;
	dd_image_slice none;
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
	                 win_decode_dib(dd_view_u8_make((const uint8_t*)&eight, sizeof eight), &arena, &none));
	DD_EXPECT_STATUS(t, DD_IO,
	                 win_decode_dib(dd_view_u8_make((const uint8_t*)&eight, sizeof eight - 1), &arena, &none));
	dd_image_view empty;
	memset(&empty, 0, sizeof empty);
	empty.format = DD_PIXEL_BGRA8;
	dd_view_u8 nothing;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, win_encode_dib(&empty, true, &arena, &nothing));
}

static void test_a_png_is_written_and_read(dd_test* t)
{
	/* WIC is COM's: the thread's apartment, balanced. */
	const HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	static uint8_t storage[16384];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_u8_make(storage, sizeof storage));
	const dd_image_view picture = clip_picture();
	dd_view_u8 png;
	DD_EXPECT_OK(t, win_encode_png(&picture, &arena, &png));
	static const uint8_t signature[8] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
	DD_EXPECT(t, png.len > 8 && memcmp(png.p, signature, 8) == 0);
	DD_EXPECT_EQ_U64(t, png.len, win_png_length(png));
	dd_image_slice back;
	DD_EXPECT_OK(t, win_decode_png(png, &arena, &back));
	uint32_t wrong = 0;
	for (int32_t i = 0; i < 15 && back.width == 5; ++i)
	{
		if (slice_pixel(&back, i % 5, i / 5) != clip_pixels[i])
		{
			++wrong;
		}
	}
	DD_EXPECT_EQ_U64(t, 0, wrong);
	static const uint8_t gif[] = {'G', 'I', 'F', '8', '9', 'a', 0, 0};
	DD_EXPECT_EQ_U64(t, 0, win_png_length(dd_view_u8_make(gif, sizeof gif)));
	if (SUCCEEDED(com))
	{
		CoUninitialize();
	}
}

static void test_the_formats_are_named(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, PF_CLIP_TEXT, win_clip_bits(CF_UNICODETEXT));
	DD_EXPECT_EQ_U64(t, PF_CLIP_FILES, win_clip_bits(CF_HDROP));
	DD_EXPECT_EQ_U64(t, PF_CLIP_IMAGE, win_clip_bits(CF_DIB));
	DD_EXPECT_EQ_U64(t, PF_CLIP_IMAGE, win_clip_bits(CF_DIBV5));
	DD_EXPECT_EQ_U64(t, PF_CLIP_PNG, win_clip_bits(RegisterClipboardFormatW(L"PNG")));
	DD_EXPECT_EQ_U64(t, PF_CLIP_HTML, win_clip_bits(RegisterClipboardFormatW(L"HTML Format")));
	DD_EXPECT_EQ_U64(t, 0, win_clip_bits(CF_BITMAP));
	DD_EXPECT_EQ_U64(t, 0, win_clip_bits(CF_OEMTEXT));
	DD_EXPECT_EQ_U64(t, 0, win_clip_bits(RegisterClipboardFormatW(L"Preferred DropEffect")));
	DD_EXPECT_EQ_U64(t, 0, win_clip_bits(0));
}

/* Pictures other programs put there - a DIBV5 with alpha, a 24-bit DIB - read as pixels. Opt-in, as the clipboard is
   the person's. */
static void test_the_clipboards_bitmaps_are_read(dd_test* t)
{
	if (!pt_opted_in("LD_TEST_CLIPBOARD_TAKEOVER"))
	{
		dd_test_skip(t, "the clipboard is the person's: set LD_TEST_CLIPBOARD_TAKEOVER=1 to borrow it");
		return;
	}
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	static uint8_t storage[8192];
	dd_arena arena;
	dd_arena_init(&arena, dd_slice_u8_make(storage, sizeof storage));
	const dd_image_view picture = clip_picture();
	dd_view_u8 v5;
	DD_EXPECT_OK(t, win_encode_dib(&picture, true, &arena, &v5));
	if (OpenClipboard(NULL))
	{
		(void)EmptyClipboard();
		HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, v5.len);
		void* p = memory != NULL ? GlobalLock(memory) : NULL;
		if (p != NULL)
		{
			memcpy(p, v5.p, v5.len);
			(void)GlobalUnlock(memory);
			(void)SetClipboardData(CF_DIBV5, memory);
		}
		(void)CloseClipboard();
	}
	ld_size size;
	DD_EXPECT_OK(t, pf_clipboard_image_size(&size));
	DD_EXPECT(t, size.width == 5 && size.height == 3);
	uint32_t pixels[15];
	dd_image_slice out;
	memset(&out, 0, sizeof out);
	out.pixels = (uint8_t*)pixels;
	out.stride = 20;
	out.width = 5;
	out.height = 3;
	out.format = DD_PIXEL_BGRA8;
	DD_EXPECT_OK(t, pf_clipboard_image(out));
	DD_EXPECT(t, pixels[0] == clip_pixels[0] && pixels[14] == clip_pixels[14]);
	/* A 24-bit DIB of 3 by 2, bottom-up: its top right as stored. */
	uint8_t dib[40 + 2 * 12];
	memset(dib, 0, sizeof dib);
	BITMAPINFOHEADER* h = (BITMAPINFOHEADER*)(void*)dib;
	h->biSize = 40;
	h->biWidth = 3;
	h->biHeight = 2;
	h->biPlanes = 1;
	h->biBitCount = 24;
	/* The second row stored is the top one; its third pixel is (12, 40, 92) as B, G, R. */
	dib[40 + 12 + 6] = 12;
	dib[40 + 12 + 7] = 40;
	dib[40 + 12 + 8] = 92;
	if (OpenClipboard(NULL))
	{
		(void)EmptyClipboard();
		HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, sizeof dib);
		void* p = memory != NULL ? GlobalLock(memory) : NULL;
		if (p != NULL)
		{
			memcpy(p, dib, sizeof dib);
			(void)GlobalUnlock(memory);
			(void)SetClipboardData(CF_DIB, memory);
		}
		(void)CloseClipboard();
	}
	DD_EXPECT_OK(t, pf_clipboard_image_size(&size));
	DD_EXPECT(t, size.width == 3 && size.height == 2);
	out.width = 3;
	out.height = 2;
	out.stride = 12;
	DD_EXPECT_OK(t, pf_clipboard_image(out));
	const uint8_t* top_right = (const uint8_t*)pixels + 8;
	DD_EXPECT(t, top_right[0] == 12 && top_right[1] == 40 && top_right[2] == 92 && top_right[3] == 255);
	(void)pf_clipboard_clear();
	(void)pt_end(&f);
}

/* ---- The file dialogs ------------------------------------------------------------------------------------------- */

typedef struct press_state
{
	const wchar_t* name;
	IFileDialog* dialog;
	WORD button;
	int looks;
} press_state;

static press_state press;

static BOOL CALLBACK find_dialog_window(HWND window, LPARAM found)
{
	wchar_t name[64];
	name[0] = 0;
	(void)GetClassNameW(window, name, 64);
	if (IsWindowVisible(window) && wcscmp(name, L"#32770") == 0)
	{
		*(HWND*)found = window;
		return FALSE;
	}
	return TRUE;
}

static void press_button(void);

static void CALLBACK press_again(HWND hwnd, UINT message, UINT_PTR id, DWORD time)
{
	(void)hwnd;
	(void)message;
	(void)time;
	(void)KillTimer(NULL, id);
	press_button();
}

/* The dialog's window is shown once its folder is read: a look that finds none is tried again shortly. */
static void press_button(void)
{
	HWND window = NULL;
	(void)EnumThreadWindows(GetCurrentThreadId(), find_dialog_window, (LPARAM)&window);
	if (window != NULL)
	{
		(void)PostMessageW(window, WM_COMMAND, press.button, 0);
		return;
	}
	if (++press.looks < 80)
	{
		(void)SetTimer(NULL, 0x5a5a, 100, press_again);
		return;
	}
	(void)IFileDialog_Close(press.dialog, HRESULT_FROM_WIN32(ERROR_CANCELLED));
}

static void choose_hook(void* context, void* dialog)
{
	press.name = (const wchar_t*)context;
	press.dialog = (IFileDialog*)dialog;
	press.button = IDOK;
	press.looks = 0;
	(void)IFileDialog_SetFileName(press.dialog, press.name);
	press_button();
}

static void cancel_hook(void* context, void* dialog)
{
	(void)context;
	press.name = NULL;
	press.dialog = (IFileDialog*)dialog;
	press.button = IDCANCEL;
	press.looks = 0;
	press_button();
}

static bool dialogs_allowed(dd_test* t)
{
	if (!pt_opted_in("LD_TEST_FILE_DIALOGS"))
	{
		dd_test_skip(t, "a file dialog is seen on the desktop: set LD_TEST_FILE_DIALOGS=1 to show one");
		return false;
	}
	return true;
}

typedef struct dialog_answer
{
	uint32_t heard;
	uint32_t count;
	uint32_t flags;
	char path[1024];
} dialog_answer;

static uint32_t read_the_answer(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)window;
	(void)view;
	(void)reply;
	dialog_answer* a = (dialog_answer*)f->user;
	if (e->type == UI_EV_POSTED && e->in.posted.token >= 4100 && e->in.posted.token < 4400)
	{
		const pf_paths_block* paths = pf_paths_check(e->in.posted.payload);
		++a->heard;
		if (paths != NULL)
		{
			a->count = (uint32_t)pf_paths_count(paths);
			a->flags = paths->flags;
			const dd_string first = pf_paths_at(paths, 0);
			(void)snprintf(a->path, sizeof a->path, "%.*s", (int)first.len, (const char*)first.p);
		}
	}
	return UI_DEFAULT;
}

static bool answered(pt_fixture* f, void* ctx)
{
	(void)ctx;
	return ((const dialog_answer*)f->user)->heard != 0;
}

static void test_a_file_dialog_answers_a_choice(dd_test* t)
{
	if (!dialogs_allowed(t))
	{
		return;
	}
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	dialog_answer answer;
	memset(&answer, 0, sizeof answer);
	f.user = &answer;
	f.on_event = read_the_answer;
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	win_dialogs_set_hook(choose_hook, (void*)L"services-test.png", 150);
	uint8_t folder_storage[1024];
	const dd_string folder = sys_test_temp_dir(t, "dialog", dd_slice_u8_make(folder_storage, sizeof folder_storage));
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = PF_DIALOG_SAVE;
	dialog.window = PT_MAIN;
	dialog.view = &v->view;
	dialog.token = 4100;
	dialog.generation = v->view.generation;
	dialog.title = dd_string_cstr("Save the picture");
	dialog.folder = folder;
	dialog.name = dd_string_cstr("services-test.png");
	DD_EXPECT_OK(t, pf_file_dialog_show(&dialog));
	const bool done = pt_pump_until(&f, answered, NULL, 20000);
	win_dialogs_set_hook(NULL, NULL, 0);
	DD_EXPECT(t, done);
	DD_EXPECT_EQ_U64(t, 1, answer.count);
	DD_EXPECT(t, pt_holds(dd_string_cstr(answer.path), "services-test.png"));
	DD_EXPECT(t, pf_window_exists(PT_MAIN));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static void test_a_cancelled_file_dialog_says_so(dd_test* t)
{
	if (!dialogs_allowed(t))
	{
		return;
	}
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	dialog_answer answer;
	memset(&answer, 0, sizeof answer);
	f.user = &answer;
	f.on_event = read_the_answer;
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	win_dialogs_set_hook(cancel_hook, NULL, 150);
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = PF_DIALOG_OPEN;
	dialog.flags = PF_DIALOG_MULTIPLE;
	dialog.window = PT_MAIN;
	dialog.view = &v->view;
	dialog.token = 4200;
	dialog.generation = v->view.generation;
	dialog.title = dd_string_cstr("Open a picture");
	DD_EXPECT_OK(t, pf_file_dialog_show(&dialog));
	/* One at a time. */
	pf_file_dialog second = dialog;
	second.token = 4201;
	DD_EXPECT_STATUS(t, DD_LIMIT, pf_file_dialog_show(&second));
	const bool done = pt_pump_until(&f, answered, NULL, 20000);
	win_dialogs_set_hook(NULL, NULL, 0);
	DD_EXPECT(t, done);
	DD_EXPECT_EQ_U64(t, 0, answer.count);
	DD_EXPECT(t, (answer.flags & PF_PATHS_CANCELLED) != 0);
	pt_pump_for(&f, 50);
	DD_EXPECT_EQ_U64(t, 1, answer.heard);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static bool answers_heard(pt_fixture* f, void* ctx)
{
	return ((const dialog_answer*)f->user)->heard >= *(const uint32_t*)ctx;
}

/* The run's end closes a dialog still showing rather than waiting on the user. */
static void test_the_end_closes_a_dialog_still_showing(dd_test* t)
{
	if (!dialogs_allowed(t))
	{
		return;
	}
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = PF_DIALOG_OPEN;
	dialog.window = PT_MAIN;
	dialog.view = &v->view;
	dialog.token = 4350;
	dialog.generation = v->view.generation;
	dialog.title = dd_string_cstr("Closed by the run's end");
	DD_EXPECT_OK(t, pf_file_dialog_show(&dialog));
	pt_pump_for(&f, 500);
	const uint64_t start = sys_monotonic_ns();
	(void)pt_end(&f);
	DD_EXPECT(t, sys_monotonic_ns() - start < 3000000000ull);
}

/* A dialog over one window does not keep another window from showing one; a second over the same window waits. */
static void test_each_window_shows_a_dialog_of_its_own(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	dialog_answer answer;
	memset(&answer, 0, sizeof answer);
	f.user = &answer;
	f.on_event = read_the_answer;
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(320, 200)));
	DD_EXPECT_OK(t, pt_open(&f, 2, 0, size_of(320, 200)));
	pt_view* v = pt_view_of(&f, PT_MAIN);
	const dd_string path = dd_string_cstr("C:\\pictures\\one.png");
	win_dialogs_set_stand_in(true, dd_view_string_make(&path, 1), 0);
	pf_file_dialog dialog;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = PF_DIALOG_OPEN;
	dialog.window = PT_MAIN;
	dialog.view = &v->view;
	dialog.token = 4300;
	dialog.generation = v->view.generation;
	DD_EXPECT_OK(t, pf_file_dialog_show(&dialog));
	pf_file_dialog again = dialog;
	again.token = 4301;
	DD_EXPECT_STATUS(t, DD_LIMIT, pf_file_dialog_show(&again));
	pf_file_dialog other = dialog;
	other.window = 2;
	other.token = 4302;
	DD_EXPECT_OK(t, pf_file_dialog_show(&other));
	uint32_t want = 2;
	DD_EXPECT(t, pt_pump_until(&f, answers_heard, &want, PT_PATIENCE_MS));
	DD_EXPECT_EQ_U64(t, 2, answer.heard);
	DD_EXPECT_EQ_U64(t, 1, answer.count);
	/* Its answer handed over, the window may show another. */
	DD_EXPECT_OK(t, pf_file_dialog_show(&again));
	want = 3;
	DD_EXPECT(t, pt_pump_until(&f, answers_heard, &want, PT_PATIENCE_MS));
	win_dialogs_set_stand_in(false, dd_view_string_make(NULL, 0), 0);
	DD_EXPECT_OK(t, pf_window_close(2));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* ---- Drops ------------------------------------------------------------------------------------------------------ */

/* A data object of the shell's holding words, as a program that drags text offers them. */
static IDataObject* words_to_drag(const wchar_t* words)
{
	IDataObject* data = NULL;
	if (FAILED(SHCreateDataObject(NULL, 0, NULL, NULL, &IID_IDataObject, (void**)&data)) || data == NULL)
	{
		return NULL;
	}
	const size_t bytes = (wcslen(words) + 1) * sizeof(wchar_t);
	HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
	void* p = memory != NULL ? GlobalLock(memory) : NULL;
	if (p == NULL)
	{
		if (memory != NULL)
		{
			(void)GlobalFree(memory);
		}
		IDataObject_Release(data);
		return NULL;
	}
	memcpy(p, words, bytes);
	(void)GlobalUnlock(memory);
	FORMATETC format = {CF_UNICODETEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
	STGMEDIUM medium;
	memset(&medium, 0, sizeof medium);
	medium.tymed = TYMED_HGLOBAL;
	medium.hGlobal = memory;
	if (FAILED(IDataObject_SetData(data, &format, &medium, TRUE)))
	{
		(void)GlobalFree(memory);
		IDataObject_Release(data);
		return NULL;
	}
	return data;
}

static uint32_t accept_picture(pt_fixture* f, uint64_t window, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)f;
	(void)window;
	(void)view;
	if ((e->type != UI_Q_DROP && e->type != UI_EV_DROP) || !e->in.drop.image) return UI_DEFAULT;
	const dd_image_view* image = e->in.drop.image;
	const bool valid = e->type == UI_Q_DROP
	                       ? image->pixels == NULL
	                       : image->width == 5 && image->height == 3 && image->format == DD_PIXEL_BGRA8 &&
	                             memcmp(image->pixels, clip_pixels, 5 * sizeof(uint32_t)) == 0;
	ui_reply_effect(reply, valid ? UI_EFFECT_COPY : UI_EFFECT_NONE);
	return UI_ANSWERED;
}

/* The drop target as OLE drives it: the effects the source allows, as the keys narrow them, reach the window's ui; what
   the pointer shows is what the ui says; the drop tells the source what the ui says it did; and a source that allows
   nothing is refused before the ui hears of it. */
static void test_oles_drags_are_answered_by_the_ui(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if ((pf_capabilities() & PF_CAP_DRAG_IN) == 0)
	{
		dd_test_skip(t, "OLE is not up, so no window takes drops");
		(void)pt_end(&f);
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, PF_WINDOW_ACCEPTS_DROPS | PF_WINDOW_DROP_IMAGES, size_of(480, 300)));
	const HWND hwnd = pt_hwnd_of(PT_MAIN);
	IDropTarget* target = (IDropTarget*)win_drag_test_target(hwnd);
	IDataObject* data = words_to_drag(L"dragged words");
	ld_point canvas;
	if (DD_EXPECT(t, target != NULL) && DD_EXPECT(t, data != NULL) &&
	    DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas)))
	{
		POINT screen = {canvas.x, canvas.y};
		(void)ClientToScreen(hwnd, &screen);
		const POINTL at = {screen.x, screen.y};
		DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
		DD_EXPECT(t, SUCCEEDED(IDropTarget_DragEnter(target, data, 0, at, &effect)));
		DD_EXPECT_EQ_U64(t, DROPEFFECT_COPY, effect);
		effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
		DD_EXPECT(t, SUCCEEDED(IDropTarget_DragOver(target, MK_SHIFT, at, &effect)));
		DD_EXPECT_EQ_U64(t, DROPEFFECT_MOVE, effect);
		effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
		DD_EXPECT(t, SUCCEEDED(IDropTarget_Drop(target, data, MK_SHIFT, at, &effect)));
		DD_EXPECT_EQ_U64(t, DROPEFFECT_MOVE, effect);
		const pt_heard* drop = pt_last(&f, UI_EV_DROP);
		if (DD_EXPECT(t, drop != NULL))
		{
			DD_EXPECT_STR(t, "dragged words", dd_string_cstr(drop->text));
			DD_EXPECT_NEAR(t, (double)PF_DROP_MOVE, drop->number, 0.0);
		}
		/* A source that allows no effect may not land, and the ui never hears of it. */
		effect = DROPEFFECT_NONE;
		DD_EXPECT(t, SUCCEEDED(IDropTarget_DragEnter(target, data, 0, at, &effect)));
		DD_EXPECT_EQ_U64(t, DROPEFFECT_NONE, effect);
		DD_EXPECT(t, SUCCEEDED(IDropTarget_DragLeave(target)));
		DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_DROP));
		pf_clip_data picture = {0};
		picture.image = clip_picture();
		IDataObject* bitmap = win_drag_test_object(&picture);
		if (DD_EXPECT(t, bitmap != NULL))
		{
			f.on_event = accept_picture;
			effect = DROPEFFECT_MOVE;
			DD_EXPECT(t, SUCCEEDED(IDropTarget_DragEnter(target, bitmap, 0, at, &effect)));
			DD_EXPECT_EQ_U64(t, DROPEFFECT_NONE, effect);
			effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
			DD_EXPECT(t, SUCCEEDED(IDropTarget_DragOver(target, 0, at, &effect)));
			DD_EXPECT_EQ_U64(t, DROPEFFECT_COPY, effect);
			DD_EXPECT(t, SUCCEEDED(IDropTarget_Drop(target, bitmap, 0, at, &effect)));
			DD_EXPECT_EQ_U64(t, DROPEFFECT_COPY, effect);
			DD_EXPECT_EQ_U64(t, 2, pt_count(&f, UI_EV_DROP));
			IDataObject_Release(bitmap);
		}
	}
	if (data != NULL)
	{
		IDataObject_Release(data);
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* A target asks for the media it takes as a mask: one that takes HGLOBAL among others is answered in HGLOBAL, and one
   that takes no HGLOBAL is refused. */
static void test_a_drag_answers_a_mask_of_media(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if ((pf_capabilities() & PF_CAP_DRAG_OUT) == 0)
	{
		dd_test_skip(t, "OLE is not up, so no window starts drags");
		(void)pt_end(&f);
		return;
	}
	pf_clip_data data = {0};
	data.text = dd_string_cstr("dragged words");
	IDataObject* object = (IDataObject*)win_drag_test_object(&data);
	if (DD_EXPECT(t, object != NULL))
	{
		FORMATETC format = {CF_UNICODETEXT, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL | TYMED_ISTREAM | TYMED_FILE};
		DD_EXPECT_EQ_U64(t, (uint64_t)S_OK, (uint64_t)IDataObject_QueryGetData(object, &format));
		STGMEDIUM medium;
		memset(&medium, 0, sizeof medium);
		if (DD_EXPECT(t, SUCCEEDED(IDataObject_GetData(object, &format, &medium))))
		{
			DD_EXPECT_EQ_U64(t, TYMED_HGLOBAL, medium.tymed);
			const wchar_t* words = (const wchar_t*)GlobalLock(medium.hGlobal);
			DD_EXPECT(t, words != NULL && wcscmp(words, L"dragged words") == 0);
			(void)GlobalUnlock(medium.hGlobal);
			ReleaseStgMedium(&medium);
		}
		format.tymed = TYMED_ISTREAM;
		DD_EXPECT(t, IDataObject_QueryGetData(object, &format) != S_OK);
		IDataObject_Release(object);
	}
	(void)pt_end(&f);
}

/* A picture set on the clipboard is rendered when asked, from the platform's own copy: the caller's pixels may change
   or go once the set returns, and what is rendered is still the picture that was set. */
static void test_a_clipboard_picture_is_rendered_from_its_own_copy(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	pf_clip_data data = {0};
	data.image = clip_picture();
	uint32_t saved[15];
	memcpy(saved, clip_pixels, sizeof saved);
	HGLOBAL memory = (HGLOBAL)win_clipboard_test_render(&data, WIN_CLIP_DIBV5);
	memset(clip_pixels, 0, sizeof clip_pixels);
	DD_EXPECT(t, win_clipboard_test_render(&data, WIN_CLIP_TEXT) == NULL);
	if (DD_EXPECT(t, memory != NULL))
	{
		static uint8_t storage[8192];
		dd_arena arena;
		dd_arena_init(&arena, dd_slice_u8_make(storage, sizeof storage));
		const uint8_t* bytes = (const uint8_t*)GlobalLock(memory);
		dd_image_slice back;
		if (DD_EXPECT_OK(t, win_decode_dib(dd_view_u8_make(bytes, GlobalSize(memory)), &arena, &back)) &&
		    DD_EXPECT_EQ_U64(t, 5, back.width))
		{
			uint32_t wrong = 0;
			for (int32_t i = 0; i < 15; ++i)
			{
				wrong += slice_pixel(&back, i % 5, i / 5) != saved[i] ? 1u : 0u;
			}
			DD_EXPECT_EQ_U64(t, 0, wrong);
		}
		(void)GlobalUnlock(memory);
		GlobalFree(memory);
	}
	(void)pt_end(&f);
}

/* A drag runs on the loop's thread from a posted message and completes in a later pass, with no window message of its
   own; while it is pending a second start is refused. */
static void test_drag_completion_needs_no_window_message(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if ((pf_capabilities() & PF_CAP_DRAG_OUT) == 0)
	{
		dd_test_skip(t, "OLE is not up, so no window starts drags");
		(void)pt_end(&f);
		return;
	}
	if (DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300))))
	{
		pf_clip_data data = {0};
		data.text = dd_string_cstr("dragged words");
		win_drag_test_stand_in(true);
		if (DD_EXPECT_OK(t, pf_drag_start(PT_MAIN, &data, PF_DROP_COPY)))
		{
			DD_EXPECT_STATUS(t, DD_EXISTS, pf_drag_start(PT_MAIN, &data, PF_DROP_COPY));
			pf_core_iterate();
			DD_EXPECT_OK(t, pf_drag_start(PT_MAIN, &data, PF_DROP_COPY));
			pf_core_iterate();
		}
		win_drag_test_stand_in(false);
	}
	(void)pt_end(&f);
}

static void test_an_open_the_system_keeps_waiting_times_out(dd_test* t)
{
	/* The render thread stays out longer than the open waits: the open answers at its wait, not the thread's. */
	win_audio_test_connect(1000, 20);
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	const uint64_t start = sys_monotonic_ns();
	const dd_status status = pf_audio_output_open(dd_string_make(NULL, 0), 0.0, t->alloc, &out);
	const double seconds = (double)(sys_monotonic_ns() - start) / 1e9;
	win_audio_test_connect(0, 0);
	DD_EXPECT_STATUS(t, DD_TIMEOUT, status);
	DD_EXPECT_EQ_U64(t, 0, out.native);
	DD_EXPECT(t, seconds < 0.5);
}

static void test_an_output_follows_the_default_device(dd_test* t)
{
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	if (pf_audio_output_open(dd_string_make(NULL, 0), 0.0, t->alloc, &out) != DD_OK)
	{
		dd_test_skip(t, "no playback endpoint opens here");
		return;
	}
	/* Named again as the default, the device the output plays on is kept. */
	pf_audio_device devices[8];
	pf_audio_device_slice slice = {devices, sizeof devices / sizeof devices[0]};
	size_t count = 0;
	const dd_status listed = pf_audio_devices(slice, &count);
	wchar_t id[128];
	if ((listed == DD_OK || listed == DD_TOO_SMALL) && count > 0 && devices[0].current &&
	    MultiByteToWideChar(CP_UTF8, 0, devices[0].id, -1, id, 128) > 0)
	{
		win_audio_default_changed(&out, id);
		Sleep(150);
		DD_EXPECT(t, !pf_audio_output_lost(&out));
	}
	/* Another device named the default: the output is lost, for its owner to open the default again. */
	win_audio_default_changed(&out, L"{0.0.0.00000000}.{not-a-device}");
	const uint64_t start = sys_monotonic_ns();
	while (!pf_audio_output_lost(&out) && sys_monotonic_ns() - start < 2000000000ull)
	{
		Sleep(5);
	}
	DD_EXPECT(t, pf_audio_output_lost(&out));
	pf_audio_output_close(&out);
}

/* A device that goes takes its clock with it; the output still says how much was played. */
static void test_the_clock_outlives_the_device(dd_test* t)
{
	pf_audio_output out;
	memset(&out, 0, sizeof out);
	if (pf_audio_output_open(dd_string_make(NULL, 0), 0.0, t->alloc, &out) != DD_OK)
	{
		dd_test_skip(t, "no playback endpoint opens here");
		return;
	}
	pf_audio_output_start(&out);
	const uint64_t start = sys_monotonic_ns();
	while (pf_audio_output_time(&out) <= 0.05 && sys_monotonic_ns() - start < 3000000000ull)
	{
		pf_audio_output_silence(&out);
		(void)pf_audio_output_wait(&out, 20);
	}
	const double played = pf_audio_output_time(&out);
	DD_EXPECT(t, played > 0.05);
	win_audio_lose_output(&out);
	DD_EXPECT(t, pf_audio_output_lost(&out));
	DD_EXPECT(t, pf_audio_output_time(&out) >= played);
	pf_audio_output_close(&out);
}

static bool engine_plays_within(bool playing, uint64_t ms)
{
	const uint64_t start = sys_monotonic_ns();
	while (win_audio_engine_playing() != playing)
	{
		if (sys_monotonic_ns() - start > ms * 1000000ull)
		{
			return false;
		}
		Sleep(5);
	}
	return true;
}

/* The default output's device runs while a stream has something to play, stops once it has not, and starts again. */
static void test_a_quiet_engine_stops_its_device(dd_test* t)
{
	pf_audio_stream stream;
	memset(&stream, 0, sizeof stream);
	if (pf_audio_stream_open(48000, 2, 4, t->alloc, &stream) != DD_OK)
	{
		dd_test_skip(t, "no playback endpoint opens here");
		return;
	}
	static uint8_t silence[4800 * 4];
	Sleep(100);
	DD_EXPECT(t, !win_audio_engine_playing());
	for (int i = 0; i < 2; ++i)
	{
		DD_EXPECT(t, pf_audio_stream_write(&stream, dd_view_u8_make(silence, sizeof silence)));
		DD_EXPECT(t, engine_plays_within(true, 2000));
		DD_EXPECT(t, engine_plays_within(false, 5000));
		DD_EXPECT_EQ_U64(t, 0, pf_audio_stream_queued(&stream));
	}
	pf_audio_stream_close(&stream);
}

/* ---- The IME, the tray and the shell's cloak --------------------------------------------------------------------- */

static bool has_ime(HWND hwnd)
{
	const HIMC context = ImmGetContext(hwnd);
	if (context != NULL)
	{
		ImmReleaseContext(hwnd, context);
	}
	return context != NULL;
}

/* A window has the IME while an edit has the focus, and only then: keys that are commands compose nothing. */
static void test_the_ime_is_the_edits(dd_test* t)
{
	const HWND plain = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 10, 10, NULL, NULL, NULL, NULL);
	const bool available = plain != NULL && has_ime(plain);
	if (plain != NULL)
	{
		DestroyWindow(plain);
	}
	if (!available)
	{
		dd_test_skip(t, "windows here have no input context");
		return;
	}
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	const HWND hwnd = pt_hwnd_of(PT_MAIN);
	pt_view* v = pt_view_of(&f, PT_MAIN);
	DD_EXPECT(t, !has_ime(hwnd));
	pt_os_focus(PT_MAIN, true);
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_EDIT));
	pt_pump_for(&f, 20);
	DD_EXPECT(t, has_ime(hwnd));
	DD_EXPECT(t, ui_focus(&v->view, PT_ID_BUTTON));
	pt_pump_for(&f, 20);
	DD_EXPECT(t, !has_ime(hwnd));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* The shell sends the mouse's own messages as well as the one they come to: a click on the tray's icon is told once,
   and its menu is asked for where the shell says. */
static void test_a_tray_click_is_told_once(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	win_shell_test_tray(&pt_view_of(&f, PT_MAIN)->view, 77, 0);
	pt_forget(&f);
	const WPARAM anchor = MAKEWPARAM((WORD)(short)-30, 40);
	(void)SendMessageW(win.sink, WIN_TRAY_MESSAGE, anchor, MAKELPARAM(WM_LBUTTONUP, 1));
	(void)SendMessageW(win.sink, WIN_TRAY_MESSAGE, anchor, MAKELPARAM(NIN_SELECT, 1));
	pt_settle(&f);
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_POSTED));
	const pt_heard* heard = pt_last(&f, UI_EV_POSTED);
	uint32_t kind = 0;
	if (DD_EXPECT(t, heard != NULL))
	{
		memcpy(&kind, heard->text, sizeof kind);
		DD_EXPECT_EQ_U64(t, 77, heard->token);
		DD_EXPECT_EQ_U64(t, PF_TRAY_ACTIVATE, kind);
	}
	pt_forget(&f);
	(void)SendMessageW(win.sink, WIN_TRAY_MESSAGE, anchor, MAKELPARAM(WM_RBUTTONUP, 1));
	(void)SendMessageW(win.sink, WIN_TRAY_MESSAGE, anchor, MAKELPARAM(WM_CONTEXTMENU, 1));
	pt_settle(&f);
	DD_EXPECT_EQ_U64(t, 1, pt_count(&f, UI_EV_POSTED));
	heard = pt_last(&f, UI_EV_POSTED);
	if (DD_EXPECT(t, heard != NULL) && DD_EXPECT_EQ_U64(t, 16, heard->text_len))
	{
		int32_t at[2];
		memcpy(&kind, heard->text, sizeof kind);
		memcpy(at, heard->text + 4, sizeof at);
		DD_EXPECT_EQ_U64(t, PF_TRAY_MENU, kind);
		DD_EXPECT_EQ_I64(t, -30, at[0]);
		DD_EXPECT_EQ_I64(t, 40, at[1]);
	}
	win_shell_test_tray(NULL, 0, 0);
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static bool drawn_since(pt_fixture* f, void* ctx)
{
	(void)f;
	return pt_frames(PT_MAIN) > *(const uint64_t*)ctx;
}

/* Another desktop's windows are cloaked and hear nothing when it is gone to; the shell's event draws them again. */
static void test_an_uncloaked_window_draws(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, 0, size_of(480, 300)));
	pt_settle(&f);
	uint64_t before = pt_frames(PT_MAIN);
	NotifyWinEvent(EVENT_OBJECT_UNCLOAKED, pt_hwnd_of(PT_MAIN), OBJID_WINDOW, CHILDID_SELF);
	DD_EXPECT(t, pt_pump_until(&f, drawn_since, &before, PT_PATIENCE_MS));
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

/* A picture that is offered and cannot be read lands nowhere, and the ui it was over is left with no drop to show. */
static void test_an_unreadable_picture_leaves(dd_test* t)
{
	pt_fixture f;
	if (!begin(t, &f))
	{
		return;
	}
	if ((pf_capabilities() & PF_CAP_DRAG_IN) == 0)
	{
		dd_test_skip(t, "OLE is not up, so no window takes drops");
		(void)pt_end(&f);
		return;
	}
	DD_EXPECT_OK(t, pt_open(&f, PT_MAIN, PF_WINDOW_ACCEPTS_DROPS | PF_WINDOW_DROP_IMAGES, size_of(480, 300)));
	const HWND hwnd = pt_hwnd_of(PT_MAIN);
	IDropTarget* target = (IDropTarget*)win_drag_test_target(hwnd);
	pf_clip_data picture = {0};
	picture.png = dd_view_u8_make((const uint8_t*)"not a picture", 13);
	IDataObject* data = (IDataObject*)win_drag_test_object(&picture);
	ld_point canvas;
	if (DD_EXPECT(t, target != NULL) && DD_EXPECT(t, data != NULL) &&
	    DD_EXPECT(t, pt_centre(&f, PT_MAIN, PT_ID_CANVAS, &canvas)))
	{
		f.on_event = accept_picture;
		const ui_window* u = pf_window_find(PT_MAIN)->ui;
		POINT screen = {canvas.x, canvas.y};
		(void)ClientToScreen(hwnd, &screen);
		const POINTL at = {screen.x, screen.y};
		DWORD effect = DROPEFFECT_COPY;
		DD_EXPECT(t, SUCCEEDED(IDropTarget_DragEnter(target, data, 0, at, &effect)));
		DD_EXPECT_EQ_U64(t, DROPEFFECT_COPY, effect);
		DD_EXPECT_EQ_U64(t, UI_EFFECT_COPY, ui_window_drop_effect(u));
		DD_EXPECT(t, SUCCEEDED(IDropTarget_Drop(target, data, 0, at, &effect)));
		DD_EXPECT_EQ_U64(t, DROPEFFECT_NONE, effect);
		DD_EXPECT_EQ_U64(t, 0, ui_window_drop_effect(u));
		DD_EXPECT_EQ_U64(t, 0, pt_count(&f, UI_EV_DROP));
	}
	if (data != NULL)
	{
		IDataObject_Release(data);
	}
	DD_EXPECT_OK(t, pf_window_close(PT_MAIN));
	(void)pt_end(&f);
}

static const dd_test_case cases[] = {
	{"commands", test_the_commands_are_the_systems},
	{"dialog_owned_and_modal", test_a_dialog_is_owned_and_modal},
	{"presentation", test_a_presentation_has_no_caption},
	{"cloaked", test_offscreen_windows_are_cloaked},
	{"dark_caption", test_the_dark_caption_is_set_in_dwm},
	{"least_size", test_the_least_size_is_the_systems},
	{"density", test_a_density_change_reaches_the_ui},
	{"caption_hit", test_the_caption_answers_the_hit_test},
	{"fixed_size", test_a_fixed_window_has_no_edges},
	{"maximise_button", test_the_maximise_button_takes_the_systems_messages},
	{"client_area", test_a_drawn_captions_client_is_the_window},
	{"ui_dialog", test_a_ui_dialog_is_an_owned_window},
	{"pointer", test_the_pointers_messages_press_a_button},
	{"capture_lost", test_a_lost_capture_cancels_the_press},
	{"pointer_polling", test_the_pointer_is_polled},
	{"cursor", test_the_uis_cursor_is_the_systems},
	{"keys_and_text", test_keys_and_characters_reach_the_edit},
	{"wheel", test_the_wheel_message_scrolls},
	{"focus", test_the_keyboard_comes_and_goes},
	{"session", test_the_session_is_heard},
	{"accessibility_first", test_an_assistive_technology_is_told_the_tree},
	{"clipboard_html_bytes", test_cf_html_is_written_and_read},
	{"clipboard_file_list_bytes", test_cf_hdrop_is_written_and_read},
	{"clipboard_long_file_list", test_a_long_cf_hdrop_is_read_whole},
	{"clipboard_drop_effect_bytes", test_the_drop_effect_is_written_and_read},
	{"clipboard_picture_bytes", test_a_dib_is_written_and_read},
	{"clipboard_png_bytes", test_a_png_is_written_and_read},
	{"clipboard_format_bits", test_the_formats_are_named},
	{"clipboard_dib", test_the_clipboards_bitmaps_are_read},
	{"dialog_chosen", test_a_file_dialog_answers_a_choice},
	{"dialog_cancelled", test_a_cancelled_file_dialog_says_so},
	{"dialog_each_window", test_each_window_shows_a_dialog_of_its_own},
	{"dialog_closed_at_end", test_the_end_closes_a_dialog_still_showing},
	{"ole_drop", test_oles_drags_are_answered_by_the_ui},
	{"drag_completion", test_drag_completion_needs_no_window_message},
	{"drag_tymed_mask", test_a_drag_answers_a_mask_of_media},
	{"clipboard_late_picture", test_a_clipboard_picture_is_rendered_from_its_own_copy},
	{"audio_open_times_out", test_an_open_the_system_keeps_waiting_times_out},
	{"audio_follows_default", test_an_output_follows_the_default_device},
	{"audio_clock_kept", test_the_clock_outlives_the_device},
	{"audio_quiet_stops", test_a_quiet_engine_stops_its_device},
	{"ime_context", test_the_ime_is_the_edits},
	{"tray_click_once", test_a_tray_click_is_told_once},
	{"uncloaked_draws", test_an_uncloaked_window_draws},
	{"ole_unreadable_picture", test_an_unreadable_picture_leaves},
};

const dd_test_suite pt_backend_suite = {"platform_win", cases, sizeof cases / sizeof cases[0]};

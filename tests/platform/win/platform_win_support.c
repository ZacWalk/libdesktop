// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows answers to what the shared suites ask of the system (platform_tests.h), and the helpers the
// Windows suites share (platform_win.h).

#include "platform_win.h"

#include "win_internal.h"

#include <dwmapi.h>
#include <string.h>

HWND pt_hwnd_of(uint64_t key)
{
	return (HWND)pf_window_native(key);
}

LRESULT pt_send(uint64_t key, UINT message, WPARAM wparam, LPARAM lparam)
{
	return SendMessageW(pt_hwnd_of(key), message, wparam, lparam);
}

LPARAM pt_point_lparam(ld_point at)
{
	return MAKELPARAM((WORD)(short)at.x, (WORD)(short)at.y);
}

RECT pt_frame_of(HWND hwnd)
{
	RECT r;
	memset(&r, 0, sizeof r);
	/* The frame as it is drawn, without the invisible borders Windows 10 and later add for resizing. */
	if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)))
	{
		(void)GetWindowRect(hwnd, &r);
	}
	return r;
}

void pt_os_focus(uint64_t key, bool gained)
{
	(void)pt_send(key, gained ? WM_SETFOCUS : WM_KILLFOCUS, 0, 0);
}

void pt_os_close_request(uint64_t key)
{
	(void)pt_send(key, WM_CLOSE, 0, 0);
}

bool pt_os_clipboard_holds_more_than_text(void)
{
	/* A person who opted in to the clipboard's being borrowed has said what it holds may be lost. */
	if (pt_opted_in("LD_TEST_CLIPBOARD_TAKEOVER"))
	{
		return false;
	}
	const int text_formats = (IsClipboardFormatAvailable(CF_UNICODETEXT) ? 1 : 0) +
	                         (IsClipboardFormatAvailable(CF_TEXT) ? 1 : 0) +
	                         (IsClipboardFormatAvailable(CF_OEMTEXT) ? 1 : 0) +
	                         (IsClipboardFormatAvailable(CF_LOCALE) ? 1 : 0);
	return CountClipboardFormats() > text_formats;
}

bool pt_os_clipboard_private(void)
{
	return false;
}

bool pt_os_caption_is_the_applications(void)
{
	return true;
}

static const dd_string sample_files[] = {DD_STR("C:\\services\\first file.png"),
                                         DD_STR("C:\\services\\\xC3\xA9t\xC3\xA9.txt")};

dd_view_string pt_os_sample_files(void)
{
	return dd_view_string_make(sample_files, sizeof sample_files / sizeof sample_files[0]);
}

void pt_os_dialog_stand_in(bool on, dd_view_string paths, uint32_t filter)
{
	win_dialogs_set_stand_in(on, paths, filter);
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the Windows files of the application services share: the Win32 header with the options sys needs, sys's
// own conversions and error mapping, and the text and error helpers the services use. Fenced: only Windows code includes it.

#ifndef SYS_APP_WIN_H
#define SYS_APP_WIN_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>

#include "../../win/sys_win.h"
#include "../app_internal.h"

// The status of a Win32 error, with its words written to an dd_error (which may be null).
static inline dd_status app_win_fail(DWORD code, dd_error* error)
{
	return sys_win_fail(error, (uint32_t)code);
}

// UTF-16 text as UTF-8 in storage, NUL-terminated. DD_TOO_SMALL when it does not fit.
static inline dd_status app_win_text(const wchar_t* wide, size_t units, dd_slice_u8 storage, dd_string* out)
{
	dd_string text = {NULL, 0};
	const dd_status status = sys_win_narrow(wide, units, storage, &text);
	if (status != DD_OK)
	{
		return DD_TOO_SMALL;
	}
	*out = text;
	return DD_OK;
}

// UTF-8 text as UTF-16 in a NUL-terminated buffer of cap units. False when it does not fit.
static inline bool app_win_wide(dd_string text, wchar_t* out, size_t cap)
{
	int n;
	if (cap == 0 || text.len > INT32_MAX || cap - 1 > INT32_MAX)
	{
		return false;
	}
	n = text.len != 0
	        ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)text.p, (int)text.len, out, (int)(cap - 1))
	        : 0;
	if (n <= 0 && text.len != 0)
	{
		return false;
	}
	out[n] = 0;
	return true;
}

#endif

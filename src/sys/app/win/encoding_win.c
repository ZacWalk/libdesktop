// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: text in a code page Windows has a converter for, made UTF-8 by MultiByteToWideChar, and text composed by
// NormalizeString (encoding.h).

#include "app_win.h"

#include "libdesktop/sys/encoding.h"

#include <limits.h>

dd_status sys_transcode_code_page(dd_view_u8 bytes, uint32_t codepage, dd_arena* arena, dd_string* text)
{
	if (bytes.len > INT_MAX)
	{
		return DD_TOO_SMALL;
	}
	const int count = (int)bytes.len;
	const int units = MultiByteToWideChar((UINT)codepage, 0, (LPCCH)bytes.p, count, NULL, 0);
	if (units <= 0)
	{
		// The system has no such converter, or the bytes are not in it: the text is kept as it is, as a copy.
		uint8_t* copy = dd_arena_alloc_uninit(arena, bytes.len != 0 ? bytes.len : 1, 1);
		if (copy == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (bytes.len != 0)
		{
			memcpy(copy, bytes.p, bytes.len);
		}
		*text = (dd_string){copy, bytes.len};
		return DD_OK;
	}

	wchar_t* wide = (wchar_t*)dd_arena_alloc_uninit(arena, (size_t)units * sizeof(wchar_t), 2);
	if (wide == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (MultiByteToWideChar((UINT)codepage, 0, (LPCCH)bytes.p, count, wide, units) != units)
	{
		return DD_IO;
	}

	dd_view_u16 utf16 = {(const uint16_t*)wide, (size_t)units};
	return sys_utf16_to_utf8(utf16, arena, text);
}

dd_status sys_normalize_system(dd_string text, dd_arena* arena, dd_string* normalized)
{
	dd_view_u16 wide;
	dd_status st = sys_utf8_to_utf16(text, arena, &wide);
	if (st != DD_OK)
	{
		return st;
	}
	if (wide.len == 0 || wide.len > INT_MAX)
	{
		return DD_UNSUPPORTED;
	}
	// The first call answers an upper bound of the units the composed text takes.
	const int estimate = NormalizeString(NormalizationC, (LPCWSTR)wide.p, (int)wide.len, NULL, 0);
	if (estimate <= 0)
	{
		return DD_UNSUPPORTED;
	}
	wchar_t* out = (wchar_t*)dd_arena_alloc_uninit(arena, (size_t)estimate * sizeof(wchar_t), 2);
	if (out == NULL)
	{
		return DD_NO_MEMORY;
	}
	const int length = NormalizeString(NormalizationC, (LPCWSTR)wide.p, (int)wide.len, out, estimate);
	if (length <= 0)
	{
		return DD_UNSUPPORTED;
	}
	return sys_utf16_to_utf8((dd_view_u16){(const uint16_t*)out, (size_t)length}, arena, normalized);
}

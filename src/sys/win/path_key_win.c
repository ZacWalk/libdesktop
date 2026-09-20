// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a path's identity key on Windows (path.h): its '/' made '\' and its case folded by the system's lower-case mapping,
// so spellings that name one file have one key.

#include "sys_win.h"

#include "libdesktop/sys/path.h"

dd_status sys_path_key(const dd_string path, dd_arena* arena, dd_string* key)
{
	*key = (dd_string){NULL, 0};
	if (path.len == 0)
	{
		return DD_OK;
	}
	if (path.len > INT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}

	// Invalid UTF-8 is refused rather than replaced: a replacement could name a different file.
	const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)path.p, (int)path.len, NULL, 0);
	if (units <= 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	wchar_t* wide = (wchar_t*)dd_arena_array(arena, (size_t)units, sizeof(wchar_t), 2);
	wchar_t* folded = (wchar_t*)dd_arena_array(arena, (size_t)units, sizeof(wchar_t), 2);
	if (wide == NULL || folded == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)path.p, (int)path.len, wide, units) != units)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (int i = 0; i < units; ++i)
	{
		if (wide[i] == L'/')
		{
			wide[i] = L'\\';
		}
	}

	if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide, units, folded, units, NULL, NULL, 0) != units)
	{
		return DD_IO;
	}

	const int bytes = WideCharToMultiByte(CP_UTF8, 0, folded, units, NULL, 0, NULL, NULL);
	if (bytes <= 0)
	{
		return DD_IO;
	}
	uint8_t* text = dd_arena_alloc_uninit(arena, (size_t)bytes, 1);
	if (text == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (WideCharToMultiByte(CP_UTF8, 0, folded, units, (LPSTR)text, bytes, NULL, NULL) != bytes)
	{
		return DD_IO;
	}
	*key = (dd_string){text, (size_t)bytes};
	return DD_OK;
}

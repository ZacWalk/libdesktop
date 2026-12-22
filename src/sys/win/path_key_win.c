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

	// Text that is not WTF-8 is refused rather than replaced: a replacement could name a different file.
	size_t counted = 0;
	if (sys_win_wtf8_widen(path.p, path.len, NULL, &counted) != DD_OK || counted == 0 || counted > INT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	const int units = (int)counted;
	wchar_t* wide = (wchar_t*)dd_arena_array(arena, (size_t)units, sizeof(wchar_t), 2);
	wchar_t* folded = (wchar_t*)dd_arena_array(arena, (size_t)units, sizeof(wchar_t), 2);
	if (wide == NULL || folded == NULL)
	{
		return DD_NO_MEMORY;
	}
	(void)sys_win_wtf8_widen(path.p, path.len, wide, &counted);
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

	const size_t bytes = sys_win_wtf8_size(folded, (size_t)units);
	uint8_t* text = dd_arena_alloc_uninit(arena, bytes, 1);
	if (text == NULL)
	{
		return DD_NO_MEMORY;
	}
	sys_win_wtf8_write(folded, (size_t)units, text);
	*key = (dd_string){text, bytes};
	return DD_OK;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a path's identity key on POSIX systems (path.h). Linux keeps the spelling, since its file systems are case-sensitive.
// macOS's default file system is not, so its key folds ASCII case; folding the rest of Unicode needs the text layer, which sys
// does not link.

#include "libdesktop/sys/path.h"

#include <string.h>

dd_status sys_path_key(const dd_string path, dd_arena* arena, dd_string* key)
{
	*key = (dd_string){NULL, 0};
	if (path.len == 0)
	{
		return DD_OK;
	}
	uint8_t* text = dd_arena_alloc_uninit(arena, path.len, 1);
	if (text == NULL)
	{
		return DD_NO_MEMORY;
	}
	memcpy(text, path.p, path.len);
#if defined(__APPLE__)
	for (size_t i = 0; i < path.len; ++i)
	{
		if (text[i] >= 'A' && text[i] <= 'Z')
		{
			text[i] = (uint8_t)(text[i] - 'A' + 'a');
		}
	}
#endif
	*key = (dd_string){text, path.len};
	return DD_OK;
}

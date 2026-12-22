// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: where the web tests expect an application's caches on Linux, as the XDG Base Directory specification puts
// them: $XDG_CACHE_HOME when it is set and not empty, else $HOME/.cache, then the application's stem.

#include "web_tests.h"

#include <stdio.h>

dd_string web_t_cache_root(const dd_string name, const dd_string stem, const dd_slice_u8 storage)
{
	(void)name;
	uint8_t value_storage[1024];
	dd_string base = web_t_env("XDG_CACHE_HOME", dd_slice_u8_make(value_storage, sizeof value_storage));
	const char* suffix = "";
	if (base.len == 0 || base.p[0] != '/')
	{
		base = web_t_env("HOME", dd_slice_u8_make(value_storage, sizeof value_storage));
		suffix = "/.cache";
	}
	const int32_t n = base.len == 0 || stem.len == 0 || storage.len == 0
	                      ? -1
	                      : snprintf((char*)storage.p, storage.len, "%.*s%s/%.*s", (int32_t)base.len,
	                                 (const char*)base.p, suffix, (int32_t)stem.len, (const char*)stem.p);
	if (n < 0 || (size_t)n >= storage.len)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(storage.p, (size_t)n);
}

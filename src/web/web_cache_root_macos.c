// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folder macOS keeps an application's caches in, ~/Library/Caches, for its updates folder. CMake builds
// this file on macOS alone.

#include "web_internal.h"

#include "libdesktop/sys/known.h"

#include <string.h>

// The room the home folder's path is written into.
enum
{
	DOWNLOAD_STORAGE_BYTES = 4096
};

dd_status web_cache_root(dd_arena* arena, dd_string* root, dd_error* error)
{
	uint8_t* const home_storage = (uint8_t*)dd_arena_alloc_uninit(arena, DOWNLOAD_STORAGE_BYTES, 1);
	if (home_storage == NULL)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the folder");
	}
	dd_string home = ld_string_make(NULL, 0);
	const dd_status status = sys_known_folder_path(SYS_KNOWN_HOME,
	                                               ld_slice_u8_make(home_storage, DOWNLOAD_STORAGE_BYTES), &home,
	                                               error);
	if (status != DD_OK)
	{
		return status;
	}
	web_buf b;
	web_buf_init(&b, arena);
	dd_status put = web_buf_put_string(&b, home);
	if (put == DD_OK)
	{
		put = web_buf_put_string(&b, dd_string_cstr("/Library/Caches"));
	}
	if (put == DD_OK)
	{
		put = web_buf_finish(&b, root);
	}
	if (put != DD_OK)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the folder");
	}
	return DD_OK;
}

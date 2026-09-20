// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the POSIX part of a verified download. No Authenticode signature exists here, so a file is held to the
// SHA-256 its publisher serves beside it, and the updates folder lies in the system's cache folder for the application,
// which web_cache_root_linux.c and web_cache_root_macos.c find.

#include "web_internal.h"

#include <string.h>

bool web_download_needs_digest(void)
{
	return true;
}

char web_path_separator(void)
{
	return '/';
}

dd_status web_download_check_signature(const dd_string path, const sys_file* file, const dd_string expected_signer,
                                       dd_arena* arena, dd_error* error)
{
	(void)path;
	(void)file;
	(void)expected_signer;
	(void)arena;
	return web_fail(error, DD_UNSUPPORTED, "this system has no Authenticode signature to check");
}

dd_status web_platform_updates_folder(const sys_app* app, dd_arena* arena, dd_string* folder, dd_error* error)
{
	if (app == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no application to name the folder for");
	}
	if (app->stem.len == 0)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "the application has no stem to name its folder");
	}
	dd_string root = ld_string_make(NULL, 0);
	const dd_status status = web_cache_root(arena, &root, error);
	if (status != DD_OK)
	{
		return status;
	}

	web_buf b;
	web_buf_init(&b, arena);
	dd_status put = web_buf_put_string(&b, root);
	if (put == DD_OK)
	{
		put = web_buf_put_string(&b, dd_string_cstr("/"));
	}
	if (put == DD_OK)
	{
		put = web_buf_put_string(&b, app->stem);
	}
	if (put == DD_OK)
	{
		put = web_buf_put_string(&b, dd_string_cstr("/updates"));
	}
	if (put == DD_OK)
	{
		put = web_buf_finish(&b, folder);
	}
	if (put != DD_OK)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the folder");
	}
	return DD_OK;
}

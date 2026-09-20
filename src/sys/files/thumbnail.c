// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: thumbnails - their options checked, their description cleared, and then the system's own maker. The makers are
// the natives in each system's fenced files.

#include "files_internal.h"

// Checks the options and clears the description, so a refusal leaves no stale fields behind.
static dd_status sys_thumbnail_prepare(const sys_thumbnail_options* options, sys_thumbnail_info* info, dd_error* error)
{
	if (info != NULL)
	{
		memset(info, 0, sizeof *info);
	}
	if (options == NULL || info == NULL || options->max_width == 0 || options->max_height == 0)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT,
		               dd_string_cstr("A thumbnail needs a box at least one pixel each way."));
	}
	return DD_OK;
}

dd_status sys_thumbnail_file(dd_string path, const sys_thumbnail_options* options, const sys_cancel* cancel,
                             dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error)
{
	dd_status status = sys_thumbnail_prepare(options, info, error);
	if (status == DD_OK)
	{
		status = sys_files_check_path(path, error);
	}
	if (status != DD_OK)
	{
		return status;
	}
	return sys_native_thumbnail_file(path, options, cancel, pixels, info, error);
}

dd_status sys_thumbnail_compound(dd_view_u8 data, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                 dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error)
{
	dd_status status = sys_thumbnail_prepare(options, info, error);
	if (status == DD_OK && data.len != 0 && data.p == NULL)
	{
		status = dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("The compound document's bytes are missing."));
	}
	if (status != DD_OK)
	{
		return status;
	}
	return sys_native_thumbnail_compound(data, options, cancel, pixels, info, error);
}

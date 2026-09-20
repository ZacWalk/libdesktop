// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Trash, moved item by item. A path is checked here, so no system sees an empty path or one with a NUL, and
// each item's scratch is given back before the next.

#include "files_internal.h"

dd_string sys_trash_name(void)
{
	return sys_native_trash_name();
}

bool sys_trash_can(dd_view_string paths, dd_arena* scratch)
{
	if (paths.len == 0 || scratch == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < paths.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(scratch);
		const bool can = sys_files_check_path(paths.p[i], NULL) == DD_OK && sys_native_trash_can(paths.p[i], scratch);
		dd_arena_restore(scratch, mark);
		if (!can)
		{
			return false;
		}
	}
	return true;
}

dd_status sys_trash_move(dd_view_string paths, dd_arena* scratch, dd_error* error)
{
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	for (size_t i = 0; i < paths.len; ++i)
	{
		const dd_arena_mark mark = dd_arena_save(scratch);
		dd_status status = sys_files_check_path(paths.p[i], error);
		if (status == DD_OK)
		{
			status = sys_native_trash_move(paths.p[i], scratch, error);
		}
		dd_arena_restore(scratch, mark);
		if (status != DD_OK)
		{
			return status;
		}
	}
	return DD_OK;
}

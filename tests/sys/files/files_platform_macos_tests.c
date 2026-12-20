// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Trash as the tests find it on macOS: the home folder's .Trash on the boot volume, where the run's folder is,
// holds an item by its name. macOS has no file rules of its own to test apart from the system, so its platform suite is
// empty. Fenced: CMake builds it on macOS alone.

#include "files_tests.h"

bool files_trash_prepare(dd_test* t)
{
	(void)t;
	return true;
}

bool files_trash_take(dd_test* t, dd_string item, const char* leaf)
{
	uint8_t home_text[1024];
	char name[160];
	st_path trash_path;
	st_path kept_path;
	dd_string home = {NULL, 0};
	dd_string kept;
	(void)item;
	if (!DD_EXPECT_OK(t, sys_folder_path(SYS_FOLDER_HOME, dd_slice_u8_make(home_text, sizeof home_text), &home, NULL)))
	{
		return false;
	}
	(void)snprintf(name, sizeof name, "%s", leaf);
	kept = st_join(t, &kept_path, st_join(t, &trash_path, home, ".Trash"), name);
	if (!DD_EXPECT(t, files_exists(kept)))
	{
		return false;
	}
	(void)sys_path_delete(kept, NULL);
	return true;
}

const dd_test_suite files_platform_suite = {"platform", NULL, 0};

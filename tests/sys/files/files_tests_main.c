// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the files program - its suites, run in a folder of the run's own - and the helpers they share.

#include "files_tests.h"

bool files_exists(dd_string path)
{
	sys_path_state state;
	return sys_path_state_get(path, &state, NULL) == DD_OK && state.presence == SYS_PRESENCE_FOUND;
}

bool files_is_directory(dd_string path)
{
	sys_path_state state;
	return sys_path_state_get(path, &state, NULL) == DD_OK && state.presence == SYS_PRESENCE_FOUND &&
	       (state.flags & SYS_STATE_DIRECTORY) != 0;
}

bool files_on_windows(void)
{
	return sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
}

dd_string files_make_folder(dd_test* t, st_path* out, dd_string folder, const char* name)
{
	dd_error error;
	const dd_string path = st_join(t, out, folder, name);
	memset(&error, 0, sizeof error);
	if (path.len == 0 || !DD_EXPECT_OK(t, sys_dir_create(path, &error)))
	{
		return dd_string_make(NULL, 0);
	}
	return path;
}

dd_string files_make_tree(dd_test* t, st_path* root, const char* name)
{
	st_path p;
	const dd_string folder = st_dir(t, root, name);
	if (folder.len == 0 || files_make_folder(t, &p, folder, "sub").len == 0 ||
	    files_make_folder(t, &p, folder, "sub/deeper").len == 0 ||
	    !sys_test_temp_write(t, st_join(t, &p, folder, "a.txt"), st_bytes("abc")) ||
	    !sys_test_temp_write(t, st_join(t, &p, folder, "sub/b.TXT"), st_bytes("bbbbb")) ||
	    !sys_test_temp_write(t, st_join(t, &p, folder, "sub/deeper/c.txt"), st_bytes("ccccccc")) ||
	    !sys_test_temp_write(t, st_join(t, &p, folder, "d.log"), st_bytes("dd")))
	{
		return dd_string_make(NULL, 0);
	}
	return folder;
}

// Whether a sorts before b by their bytes, as a sorted set of strings orders them.
static bool files_before(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int c = n == 0 ? 0 : memcmp(a.p, b.p, n);
	return c != 0 ? c < 0 : a.len < b.len;
}

dd_string files_names(const dd_block* listing, dd_slice_u8 storage)
{
	enum
	{
		MAX_NAMES = 64
	};
	dd_string names[MAX_NAMES];
	size_t count = 0;
	size_t at = 0;
	const sys_entry* entries = sys_listing_entries(listing, &count);
	if (count > MAX_NAMES)
	{
		count = MAX_NAMES;
	}
	for (size_t i = 0; i < count; ++i)
	{
		names[i] = sys_listing_name(listing, &entries[i]);
	}
	// An insertion sort: a test's listing holds a handful of names.
	for (size_t i = 1; i < count; ++i)
	{
		for (size_t j = i; j > 0 && files_before(names[j], names[j - 1]); --j)
		{
			const dd_string swap = names[j];
			names[j] = names[j - 1];
			names[j - 1] = swap;
		}
	}
	for (size_t i = 0; i < count; ++i)
	{
		const size_t need = names[i].len + (i != 0 ? 1 : 0);
		if (at + need + 1 > storage.len)
		{
			break;
		}
		if (i != 0)
		{
			storage.p[at++] = ',';
		}
		if (names[i].len != 0)
		{
			memcpy(storage.p + at, names[i].p, names[i].len);
		}
		at += names[i].len;
	}
	if (storage.len != 0)
	{
		storage.p[at] = 0;
	}
	return dd_string_make(storage.p, at);
}

const sys_entry* files_find(const dd_block* listing, const char* name)
{
	size_t count = 0;
	const sys_entry* entries = sys_listing_entries(listing, &count);
	for (size_t i = 0; i < count; ++i)
	{
		if (dd_string_eq(sys_listing_name(listing, &entries[i]), dd_string_cstr(name)))
		{
			return &entries[i];
		}
	}
	return NULL;
}

// The child the transfer suite starts: "copy <source> <target>" copies with sys_copy_file, so a relative target is read
// from the folder the child starts in. Its scratch is static, so its frame stays small.
static int files_child_main(int argc, char** argv)
{
	static uint8_t space[256 * 1024];
	dd_arena scratch;
	sys_transfer_result result;
	if (argc < 5 || strcmp(argv[2], "copy") != 0)
	{
		return 2;
	}
	dd_arena_init(&scratch, dd_slice_u8_make(space, sizeof space));
	return sys_copy_file(dd_string_cstr(argv[3]), dd_string_cstr(argv[4]), NULL, &scratch, &result, NULL) == DD_OK ? 0
	                                                                                                               : 1;
}

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {
		&files_listing_suite, &files_transfer_suite, &files_watch_trash_suite,
		&files_system_suite,  &files_platform_suite,
	};
	if (argc > 1 && strcmp(argv[1], "--files-child") == 0)
	{
		return files_child_main(argc, argv);
	}
	return sys_test_temp_main(argc, argv, suites, sizeof suites / sizeof suites[0], "libdesktop-sys-files");
}

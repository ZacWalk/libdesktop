// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the parts of a path's name that need no system call - the file name, the folder, the extension, and whether one
// folder contains another - and the temporary file beside a target that a save writes before it moves onto the target. The
// identity key the containment test compares by is the system's (path_key_win.c, path_key_posix.c).

#include "sys_internal.h"

#include <string.h>

// '/' and '\' are separators on every system, so a path written for either is taken apart alike.
static bool is_separator(const uint8_t c)
{
	return c == '/' || c == '\\';
}

dd_string sys_path_file_name(const dd_string path)
{
	size_t i = path.len;
	while (i != 0 && !is_separator(path.p[i - 1]))
	{
		--i;
	}
	return dd_string_make(path.len != 0 ? path.p + i : NULL, path.len - i);
}

dd_string sys_path_folder(const dd_string path)
{
	size_t i = path.len;
	size_t end;
	while (i != 0 && !is_separator(path.p[i - 1]))
	{
		--i;
	}
	if (i == 0)
	{
		return dd_string_make(NULL, 0);
	}
	// The separator sits at i - 1. A root keeps its separator: "/" and "C:\" stay whole.
	end = i - 1;
	if (end == 0 || (end == 2 && path.p[1] == ':'))
	{
		end = i;
	}
	return dd_string_make(path.p, end);
}

dd_string sys_path_extension(const dd_string path)
{
	size_t i = path.len;
	while (i != 0)
	{
		const uint8_t c = path.p[i - 1];
		if (c == '.')
		{
			return dd_string_make(path.p + i - 1, path.len - (i - 1));
		}
		if (is_separator(c))
		{
			break;
		}
		--i;
	}
	return dd_string_make(NULL, 0);
}

// Containment on identity keys: the folder's key is a prefix of the path's, and the prefix ends at a separator, or at the
// end of the path.
static bool keys_contain(const dd_string folder, const dd_string path)
{
	size_t boundary;
	if (folder.len >= path.len)
	{
		return folder.len == path.len && (folder.len == 0 || memcmp(folder.p, path.p, folder.len) == 0);
	}
	if (folder.len != 0 && memcmp(path.p, folder.p, folder.len) != 0)
	{
		return false;
	}
	// A root keeps its separator, so the boundary is the text without it.
	boundary = folder.len == 0 ? 0 : folder.len - (is_separator(folder.p[folder.len - 1]) ? 1 : 0);
	return path.len == boundary || is_separator(path.p[boundary]);
}

dd_status sys_path_contains(const dd_string folder, const dd_string path, dd_arena* scratch, bool* contains)
{
	dd_string key_folder = {NULL, 0};
	dd_string key_path = {NULL, 0};
	dd_arena_mark mark;
	dd_status status;
	*contains = false;
	if (scratch == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	mark = dd_arena_save(scratch);
	status = sys_path_key(folder, scratch, &key_folder);
	if (status == DD_OK)
	{
		status = sys_path_key(path, scratch, &key_path);
	}
	if (status == DD_OK)
	{
		*contains = keys_contain(key_folder, key_path);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// A failure of one of the calls a stage is made with, its words given to the caller's error only now that the call fails.
static dd_status temp_failure(dd_error* error, const dd_error* words, dd_status status)
{
	if (error != NULL)
	{
		*error = *words;
		error->status = status;
	}
	return status;
}

static bool has_separator(const dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		if (is_separator(text.p[i]))
		{
			return true;
		}
	}
	return false;
}

dd_status sys_temp_file_beside(const dd_string target, const dd_string suffix, const dd_slice_u8 storage,
                               dd_string* temp, sys_file* file, dd_error* error)
{
	static const char digits[] = "0123456789abcdef";
	size_t need;
	bool collide;
	if (target.len == 0 || suffix.len == 0 || is_separator(target.p[target.len - 1]) || has_separator(suffix))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!dd_add_size(target.len, suffix.len, &need) || !dd_add_size(need, 16, &need) || need >= storage.len)
	{
		return DD_TOO_SMALL;
	}
	if (sys_test_atomic_forced(SYS_ATOMIC_TEST_OPEN))
	{
		return sys_test_fail(error, "the test set the atomic publish's open to fail");
	}

	collide = sys_test_atomic_forced(SYS_ATOMIC_TEST_STAGE_COLLISION);
	for (uint32_t attempt = 0; attempt < 32; ++attempt)
	{
		uint8_t random[8];
		dd_error words;
		dd_status status = sys_random_bytes(dd_slice_of(random, sizeof random), &words);
		sys_open_mode mode;
		if (status != DD_OK)
		{
			return temp_failure(error, &words, status);
		}
		memmove(storage.p, target.p, target.len);
		memmove(storage.p + target.len, suffix.p, suffix.len);
		for (size_t i = 0; i < sizeof random; ++i)
		{
			storage.p[target.len + suffix.len + 2 * i] = (uint8_t)digits[random[i] >> 4];
			storage.p[target.len + suffix.len + 2 * i + 1] = (uint8_t)digits[random[i] & 15];
		}
		storage.p[need] = 0;

		// A test's collision takes this name as if another file held it, so the next attempt draws another.
		if (collide)
		{
			collide = false;
			continue;
		}

		mode.access = SYS_ACCESS_WRITE;
		mode.disposition = SYS_CREATE_NEW;
		mode.share = SYS_SHARE_READ;
		mode.attributes = 0;
		mode.sequential = false;
		status = sys_file_open(dd_string_make(storage.p, need), mode, file, &words);
		if (status == DD_OK)
		{
			*temp = dd_string_make(storage.p, need);
			return DD_OK;
		}
		if (status != DD_EXISTS)
		{
			return temp_failure(error, &words, status);
		}
	}
	return dd_fail(error, DD_EXISTS, dd_string_cstr("no unused name was found beside the target"));
}

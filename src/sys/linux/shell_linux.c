// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a file's type on Linux, named by its MIME type from the shared MIME database (globs2, in the system's and the
// user's folders). Linux keeps no property store, so the title, keywords and rating are empty.

#define _GNU_SOURCE 1

#include "sys_posix.h"

#include "../files/files_internal.h"

#include "libdesktop/sys/path.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum
{
	SYS_MIME_MAX_FILE = 8 * 1024 * 1024
};

// Reads a whole file into the arena. False when it is absent or too large.
static bool sys_mime_read(dd_arena* arena, const char* path, dd_string* out)
{
	struct stat st;
	uint8_t* buffer;
	size_t done = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
	{
		return false;
	}
	if (fstat(fd, &st) != 0 || st.st_size < 0 || (size_t)st.st_size > SYS_MIME_MAX_FILE)
	{
		close(fd);
		return false;
	}
	buffer = (uint8_t*)dd_arena_alloc_uninit(arena, (size_t)st.st_size + 1, 1);
	if (buffer == NULL)
	{
		close(fd);
		return false;
	}
	while (done < (size_t)st.st_size)
	{
		const ssize_t got = read(fd, buffer + done, (size_t)st.st_size - done);
		if (got < 0 && errno == EINTR)
		{
			continue;
		}
		if (got <= 0)
		{
			break;
		}
		done += (size_t)got;
	}
	close(fd);
	buffer[done] = 0;
	*out = ld_string_make(buffer, done);
	return true;
}

// ASCII case-insensitive equality of two strings.
static bool sys_mime_same(dd_string a, dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		uint8_t x = a.p[i], y = b.p[i];
		if (x >= 'A' && x <= 'Z')
		{
			x = (uint8_t)(x + 32);
		}
		if (y >= 'A' && y <= 'Z')
		{
			y = (uint8_t)(y + 32);
		}
		if (x != y)
		{
			return false;
		}
	}
	return true;
}

// Finds the MIME type a glob of the form "*.ext" names in one globs2 file: "weight:type:glob" per line.
static bool sys_mime_find(dd_string database, dd_string extension, dd_string* type)
{
	size_t at = 0;
	while (at < database.len)
	{
		size_t end = at, first = at, second = at;
		while (end < database.len && database.p[end] != '\n')
		{
			++end;
		}
		while (first < end && database.p[first] != ':')
		{
			++first;
		}
		second = first + 1;
		while (second < end && database.p[second] != ':')
		{
			++second;
		}
		if (first < end && second < end && database.p[at] != '#')
		{
			const dd_string glob = ld_string_make(database.p + second + 1, end - second - 1);
			if (glob.len == extension.len + 2 && glob.p[0] == '*' && glob.p[1] == '.' &&
			    sys_mime_same(ld_string_make(glob.p + 1, glob.len - 1), extension))
			{
				*type = ld_string_make(database.p + first + 1, second - first - 1);
				return true;
			}
		}
		at = end + 1;
	}
	return false;
}

dd_status sys_native_shell(dd_string path, dd_arena* arena, sys_native_props* out, dd_error* error)
{
	char name[SYS_POSIX_MAX_PATH];
	struct stat st;
	dd_string type = {NULL, 0};
	dd_string extension = {NULL, 0};
	const char* home = getenv("HOME");
	(void)error;
	memset(out, 0, sizeof *out);
	out->title = ld_string_make(NULL, 0);
	out->keywords = ld_string_make(NULL, 0);
	if (path.len >= sizeof name)
	{
		return DD_INVALID_ARGUMENT;
	}
	memcpy(name, path.p, path.len);
	name[path.len] = 0;
	if (stat(name, &st) != 0)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The file is not there."));
		return DD_NOT_FOUND;
	}
	if (S_ISDIR(st.st_mode))
	{
		out->type_name = dd_arena_string(arena, dd_string_cstr("inode/directory"));
		return arena->failed ? DD_NO_MEMORY : DD_OK;
	}
	{
		const dd_string leaf = sys_path_file_name(path);
		const uint8_t* dot = NULL;
		for (size_t i = leaf.len; i-- > 0;)
		{
			if (leaf.p[i] == '.')
			{
				dot = leaf.p + i;
				break;
			}
		}
		if (dot != NULL && dot != leaf.p)
		{
			extension = ld_string_make(dot + 1, leaf.len - (size_t)(dot + 1 - leaf.p));
		}
	}
	out->type_name = dd_string_cstr("application/octet-stream");
	if (extension.len != 0 && extension.len < SYS_POSIX_MAX_PATH - 2)
	{
		// The system's database, then the user's, which is read only when the system's has no answer.
		char pattern[SYS_POSIX_MAX_PATH];
		dd_string database = {NULL, 0};
		bool found = sys_mime_read(arena, "/usr/share/mime/globs2", &database) &&
		             sys_mime_find(database, extension, &type);
		if (!found && home != NULL && home[0] == '/')
		{
			const int n = snprintf(pattern, sizeof pattern, "%s/.local/share/mime/globs2", home);
			found = n >= 0 && (size_t)n < sizeof pattern && sys_mime_read(arena, pattern, &database) &&
			        sys_mime_find(database, extension, &type);
		}
		if (found && type.len != 0)
		{
			out->type_name = type;
		}
	}
	out->type_name = dd_arena_string(arena, out->type_name);
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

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
	SYS_MIME_MAX_FILE = 8 * 1024 * 1024,
	SYS_MIME_LINE_BUFFER = 4096,
	SYS_MIME_TYPE_MAX = 256
};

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

// Matches one globs2 line ("weight:type:glob[:flags]") against extension (without leading dot).
static bool sys_mime_match_line(dd_string line, dd_string extension, dd_string* type)
{
	size_t end = line.len;
	while (end > 0 && line.p[end - 1] == '\r')
	{
		--end;
	}
	if (end == 0 || line.p[0] == '#')
	{
		return false;
	}
	size_t first = 0;
	while (first < end && line.p[first] != ':')
	{
		++first;
	}
	if (first >= end)
	{
		return false;
	}
	size_t second = first + 1;
	while (second < end && line.p[second] != ':')
	{
		++second;
	}
	if (second >= end)
	{
		return false;
	}
	size_t glob_end = second + 1;
	while (glob_end < end && line.p[glob_end] != ':')
	{
		++glob_end;
	}
	const dd_string glob = ld_string_make(line.p + second + 1, glob_end - second - 1);
	if (glob.len == extension.len + 2 && glob.p[0] == '*' && glob.p[1] == '.' &&
	    sys_mime_same(ld_string_make(glob.p + 2, glob.len - 2), extension))
	{
		*type = ld_string_make(line.p + first + 1, second - first - 1);
		return true;
	}
	return false;
}

// Streams a globs2 file through a fixed stack buffer so the caller's output arena only receives the short MIME type.
static bool sys_mime_search_file(const char* path, dd_string extension, uint8_t* out, size_t out_cap, size_t* out_len)
{
	const int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
	{
		return false;
	}
	uint8_t buffer[SYS_MIME_LINE_BUFFER];
	size_t used = 0;
	size_t total = 0;
	bool skip_long = false;
	for (;;)
	{
		const ssize_t got = read(fd, buffer + used, sizeof buffer - used);
		if (got < 0 && errno == EINTR)
		{
			continue;
		}
		if (got < 0)
		{
			close(fd);
			return false;
		}
		if (got == 0)
		{
			break;
		}
		total += (size_t)got;
		if (total > SYS_MIME_MAX_FILE)
		{
			close(fd);
			return false;
		}
		used += (size_t)got;

		size_t line_start = 0;
		for (size_t i = 0; i < used; ++i)
		{
			if (buffer[i] != '\n')
			{
				continue;
			}
			if (!skip_long)
			{
				dd_string matched = {NULL, 0};
				if (sys_mime_match_line(ld_string_make(buffer + line_start, i - line_start), extension, &matched) &&
				    matched.len != 0 && matched.len <= out_cap)
				{
					memcpy(out, matched.p, matched.len);
					*out_len = matched.len;
					close(fd);
					return true;
				}
			}
			skip_long = false;
			line_start = i + 1;
		}
		if (line_start > 0)
		{
			used -= line_start;
			if (used > 0)
			{
				memmove(buffer, buffer + line_start, used);
			}
		}
		else if (used == sizeof buffer)
		{
			skip_long = true;
			used = 0;
		}
	}
	close(fd);
	if (!skip_long && used > 0)
	{
		dd_string matched = {NULL, 0};
		if (sys_mime_match_line(ld_string_make(buffer, used), extension, &matched) && matched.len != 0 &&
		    matched.len <= out_cap)
		{
			memcpy(out, matched.p, matched.len);
			*out_len = matched.len;
			return true;
		}
	}
	return false;
}

dd_status sys_native_shell(dd_string path, dd_arena* arena, sys_native_props* out, dd_error* error)
{
	char name[SYS_POSIX_MAX_PATH];
	struct stat st;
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
	uint8_t found_type[SYS_MIME_TYPE_MAX];
	size_t found_len = 0;
	out->type_name = dd_string_cstr("application/octet-stream");
	if (extension.len != 0 && extension.len < SYS_POSIX_MAX_PATH - 2)
	{
		// The system's database, then the user's, which is read only when the system's has no answer.
		char pattern[SYS_POSIX_MAX_PATH];
		bool found = sys_mime_search_file("/usr/share/mime/globs2", extension, found_type, sizeof found_type,
		                                  &found_len);
		if (!found && home != NULL && home[0] == '/')
		{
			const int n = snprintf(pattern, sizeof pattern, "%s/.local/share/mime/globs2", home);
			found = n >= 0 && (size_t)n < sizeof pattern &&
			        sys_mime_search_file(pattern, extension, found_type, sizeof found_type, &found_len);
		}
		if (found && found_len != 0)
		{
			out->type_name = ld_string_make(found_type, found_len);
		}
	}
	out->type_name = dd_arena_string(arena, out->type_name);
	return arena->failed ? DD_NO_MEMORY : DD_OK;
}

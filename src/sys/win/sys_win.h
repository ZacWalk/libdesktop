// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the Windows backend's files share - the Win32 header with the options sys needs, the conversions between
// UTF-8 and UTF-16, the mapping of a Win32 error to a status, and the paths the system takes. Fenced: only the Windows
// backend includes it.

#ifndef SYS_WIN_H
#define SYS_WIN_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>

#include "sys_internal.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

// The longest path the backend takes, in UTF-16 units, its terminator included: the budget POSIX's backend keeps in
// bytes, so that a path frame stays a small part of the 16 KB a function's frame may hold. Windows itself takes up to
// 32,767 units; a longer path than the budget is refused, never cut short.
enum
{
	SYS_WIN_MAX_PATH = 4096
};

// A path as the system takes it: NUL-terminated UTF-16 at text[0], with room in front of the path for the \\?\ prefix a
// long path needs.
typedef struct sys_win_path
{
	wchar_t text[SYS_WIN_MAX_PATH + 8];
} sys_win_path;

// The status a Win32 error code stands for.
dd_status sys_win_status(uint32_t code);

// Records a Win32 error code, with the system's own words for it, in error (which may be null). Returns its status.
dd_status sys_win_fail(dd_error* error, uint32_t code);

// Converts a UTF-8 path into out, as the system takes it. An absolute path of 240 units or more gets the \\?\ prefix, so
// it can exceed MAX_PATH; slashes in a prefixed path become backslashes, which the prefix requires.
dd_status sys_win_path_make(dd_string path, sys_win_path* out, dd_error* error);

// Converts a UTF-8 name that the system takes as it is, such as an environment variable's, into out, NUL-terminated. Nothing
// is resolved or prefixed.
dd_status sys_win_text_make(dd_string text, sys_win_path* out, dd_error* error);

// Converts UTF-16 text to UTF-8 into storage, NUL-terminated after the text. DD_TOO_SMALL, and nothing written, when the
// storage cannot hold it.
dd_status sys_win_narrow(const wchar_t* wide, size_t units, dd_slice_u8 storage, dd_string* out);

// Converts UTF-16 text to UTF-8 in scratch memory, as a copy with a terminator kept past its end.
dd_status sys_win_arena_text(dd_arena* scratch, const wchar_t* wide, size_t units, dd_string* out);

// Keeps 32 KB of the calling thread's stack for its stack overflow's handler, so the crash reporter can hand the crash on
// from a thread whose own stack is spent. A larger guarantee already kept is left as it is. Every thread sys starts keeps
// it, as does the thread that installs the crash reporter.
void sys_win_keep_crash_stack(void);

// A FILETIME as sys's time unit, which is the same count of 100-nanosecond intervals since 1601. A zero creation time is
// absent: sys_win_time answers SYS_TIME_UNSET for both zero fields.
static inline int64_t sys_win_time(FILETIME ft)
{
	if (ft.dwLowDateTime == 0 && ft.dwHighDateTime == 0)
	{
		return INT64_MIN;
	}
	return (int64_t)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
}

static inline FILETIME sys_win_filetime(int64_t ticks)
{
	FILETIME ft;
	ft.dwLowDateTime = (uint32_t)((uint64_t)ticks & 0xffffffffu);
	ft.dwHighDateTime = (uint32_t)((uint64_t)ticks >> 32);
	return ft;
}

// The four attribute bits sys exposes, from Windows' attributes and back. Other bits are not sys's.
static inline uint32_t sys_win_attributes(uint32_t attributes)
{
	uint32_t result = 0;
	if (attributes & FILE_ATTRIBUTE_READONLY)
	{
		result |= 0x01;
	}
	if (attributes & FILE_ATTRIBUTE_HIDDEN)
	{
		result |= 0x02;
	}
	if (attributes & FILE_ATTRIBUTE_SYSTEM)
	{
		result |= 0x04;
	}
	if (attributes & FILE_ATTRIBUTE_ARCHIVE)
	{
		result |= 0x20;
	}
	return result;
}

static inline uint32_t sys_win_attribute_bits(uint32_t attributes)
{
	uint32_t result = 0;
	if (attributes & 0x01)
	{
		result |= FILE_ATTRIBUTE_READONLY;
	}
	if (attributes & 0x02)
	{
		result |= FILE_ATTRIBUTE_HIDDEN;
	}
	if (attributes & 0x04)
	{
		result |= FILE_ATTRIBUTE_SYSTEM;
	}
	if (attributes & 0x20)
	{
		result |= FILE_ATTRIBUTE_ARCHIVE;
	}
	return result;
}

#endif

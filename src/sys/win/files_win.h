// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the Windows backend's window-less file services share - the Win32 header with the options they need, the
// conversions between UTF-8 and UTF-16 with long-path prefixes, and the Win32 error as a status. Fenced: only the Windows
// backend includes it.

#ifndef SYS_FILES_WIN_H
#define SYS_FILES_WIN_H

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

#include "../files/files_internal.h"
#include "sys_win.h"

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

// Records a Win32 error code, with the system's words for it, and returns the status it stands for.
dd_status sys_files_win_fail(dd_error* error, DWORD code);

// A UTF-8 path as the system takes it, in the arena: UTF-16, NUL-terminated, resolved first (a relative name made absolute,
// "." and ".." taken out, '/' made '\') and given the \\?\ prefix from 240 units, so it may exceed MAX_PATH; a share's path
// takes \\?\UNC\ instead. The conversion is sys_win_path_make's (sys_win.h). *units is the length without the terminator.
dd_status sys_files_win_path(dd_arena* arena, dd_string path, wchar_t** out, size_t* units, dd_error* error);

// A path sys_win_path_make made, without its \\?\ prefix, for the shell's own calls, which do not take long paths: a
// pointer into path, whose text it may change.
wchar_t* sys_files_win_plain_of(sys_win_path* path);

// UTF-16 text as UTF-8 in the arena, NUL-terminated. Empty text gives an empty string.
dd_string sys_files_win_text(dd_arena* arena, const wchar_t* text, size_t units);

// Whether a Win32 error means the path is not there, as opposed to being there and refused.
bool sys_files_win_missing(DWORD code);

// Whether a path names a file or folder the system can describe: attributes, times and size. Identity is the file's
// volume serial and index, and is valid only where the system gives it.
bool sys_files_win_identity(const wchar_t* path, bool link, uint64_t* volume, uint64_t* index);

#endif

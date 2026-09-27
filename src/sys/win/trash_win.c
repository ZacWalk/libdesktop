// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Recycle Bin, through SHFileOperation's delete with its undo flag, and whether a path's volume takes one
// (a fixed volume does; a network share or a removable drive does not).

#include "files_win.h"

#include <shellapi.h>

#include <inttypes.h>
#include <stdio.h>

// SHFileOperation's answer for a source it refuses to read.
enum
{
	SYS_FILES_WIN_DE_ACCESS_DENIED = 0x78
};

dd_string sys_native_trash_name(void)
{
	return dd_string_cstr("Recycle Bin");
}

bool sys_native_trash_can(dd_string path, dd_arena* scratch)
{
	sys_win_path converted;
	wchar_t volume[MAX_PATH + 1];
	(void)scratch;
	return sys_win_path_make(path, &converted, NULL) == DD_OK &&
	       GetFileAttributesW(converted.text) != INVALID_FILE_ATTRIBUTES &&
	       GetVolumePathNameW(converted.text, volume, MAX_PATH + 1) && GetDriveTypeW(volume) == DRIVE_FIXED;
}

dd_status sys_native_trash_move(dd_string path, dd_arena* scratch, dd_error* error)
{
	sys_win_path converted;
	wchar_t* plain;
	SHFILEOPSTRUCTW op;
	int result;
	const dd_status status = sys_win_path_make(path, &converted, error);
	(void)scratch;
	if (status != DD_OK)
	{
		return status;
	}
	plain = sys_files_win_plain_of(&converted);
	if (GetFileAttributesW(plain) == INVALID_FILE_ATTRIBUTES)
	{
		return dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The item to send to the Recycle Bin is not there."));
	}
	// SHFileOperation reads a list of paths, each NUL-terminated, the list ended by a second NUL, which the path's buffer
	// has room for past its terminator.
	plain[wcslen(plain) + 1] = L'\0';
	memset(&op, 0, sizeof op);
	op.wFunc = FO_DELETE;
	op.pFrom = plain;
	// The system asks before it deletes for good an item the bin cannot keep (too large for it, or on a drive with none):
	// without FOF_WANTNUKEWARNING it would delete it unasked. A refusal comes back as an aborted operation.
	op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING;
	result = SHFileOperationW(&op);
	if (result != 0)
	{
		char words[96];
		const dd_status refused = result == SYS_FILES_WIN_DE_ACCESS_DENIED ? DD_ACCESS_DENIED : DD_IO;
		const int written = snprintf(words, sizeof words,
		                             "The Recycle Bin refused the item (shell error 0x%" PRIX32 ").", (uint32_t)result);
		const size_t len = written <= 0 ? 0 : (size_t)written < sizeof words ? (size_t)written : sizeof words - 1;
		return dd_fail(error, refused, dd_string_make((const uint8_t*)words, len));
	}
	if (op.fAnyOperationsAborted)
	{
		return dd_fail(error, DD_IO, dd_string_cstr("The Recycle Bin did not take the item."));
	}
	return DD_OK;
}

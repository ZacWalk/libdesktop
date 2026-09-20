// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows backend's shared helpers - Win32 errors as statuses with the system's words, and the conversions
// between UTF-8 and UTF-16 that every path and name passes through.

#include "sys_win.h"

#include <string.h>

dd_status sys_win_status(const uint32_t code)
{
	switch (code)
	{
	case ERROR_FILE_NOT_FOUND:
	case ERROR_PATH_NOT_FOUND:
	case ERROR_INVALID_DRIVE:
	case ERROR_ENVVAR_NOT_FOUND: return DD_NOT_FOUND;
	case ERROR_ACCESS_DENIED:
	case ERROR_SHARING_VIOLATION:
	case ERROR_LOCK_VIOLATION:
	case ERROR_WRITE_PROTECT: return DD_ACCESS_DENIED;
	case ERROR_ALREADY_EXISTS:
	case ERROR_FILE_EXISTS: return DD_EXISTS;
	case ERROR_DIR_NOT_EMPTY: return DD_NOT_EMPTY;
	case ERROR_DIRECTORY: return DD_NOT_DIRECTORY;
	case ERROR_NOT_ENOUGH_MEMORY:
	case ERROR_OUTOFMEMORY: return DD_NO_MEMORY;
	case ERROR_INVALID_NAME:
	case ERROR_BAD_PATHNAME:
	case ERROR_INVALID_PARAMETER:
	case ERROR_BAD_ARGUMENTS:
	case ERROR_FILENAME_EXCED_RANGE:
	case ERROR_INVALID_ADDRESS: return DD_INVALID_ARGUMENT;
	case ERROR_NOT_SUPPORTED:
	case ERROR_CALL_NOT_IMPLEMENTED: return DD_UNSUPPORTED;
	case WAIT_TIMEOUT:
	case ERROR_TIMEOUT: return DD_TIMEOUT;
	default: return DD_IO;
	}
}

dd_status sys_win_fail(dd_error* error, const uint32_t code)
{
	const dd_status status = sys_win_status(code);
	wchar_t wide[512];
	uint8_t text[1024] = {0};
	size_t units = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (uint32_t)code, 0,
	                              wide, (uint32_t)(sizeof wide / sizeof wide[0]), NULL);
	while (units > 0 &&
	       (wide[units - 1] == L'\r' || wide[units - 1] == L'\n' || wide[units - 1] == L' ' || wide[units - 1] == L'.'))
	{
		--units;
	}

	size_t len = 0;
	if (units > 0)
	{
		const int written = WideCharToMultiByte(CP_UTF8, 0, wide, (int)units, (LPSTR)text, sizeof text, NULL, NULL);
		if (written > 0)
		{
			len = (size_t)written;
		}
	}
	return dd_fail(error, status, dd_string_make(text, len));
}

dd_status sys_win_narrow(const wchar_t* wide, const size_t units, dd_slice_u8 storage, dd_string* out)
{
	if (units > INT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t needed = 0;
	if (units > 0)
	{
		const int count = WideCharToMultiByte(CP_UTF8, 0, wide, (int)units, NULL, 0, NULL, NULL);
		if (count < 0)
		{
			return DD_IO;
		}
		needed = (size_t)count;
	}
	if (needed >= storage.len)
	{
		return DD_TOO_SMALL;
	}
	if (needed > 0)
	{
		if (WideCharToMultiByte(CP_UTF8, 0, wide, (int)units, (LPSTR)storage.p, (int)needed, NULL, NULL) != (int)needed)
		{
			return DD_IO;
		}
	}
	storage.p[needed] = 0;
	out->p = storage.p;
	out->len = needed;
	return DD_OK;
}

dd_status sys_win_arena_text(dd_arena* scratch, const wchar_t* wide, const size_t units, dd_string* out)
{
	size_t needed = 0;
	if (units > 0)
	{
		if (units > INT32_MAX)
		{
			return DD_INVALID_ARGUMENT;
		}
		const int count = WideCharToMultiByte(CP_UTF8, 0, wide, (int)units, NULL, 0, NULL, NULL);
		if (count < 0)
		{
			return DD_IO;
		}
		needed = (size_t)count;
	}
	uint8_t* bytes = dd_arena_alloc_uninit(scratch, needed + 1, 1);
	if (bytes == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (needed > 0 &&
	    WideCharToMultiByte(CP_UTF8, 0, wide, (int)units, (LPSTR)bytes, (int)needed, NULL, NULL) != (int)needed)
	{
		return DD_IO;
	}
	bytes[needed] = 0;
	out->p = bytes;
	out->len = needed;
	return DD_OK;
}

// The shape of a UTF-16 path: a drive letter and a separator (C:\), or two separators at its start (a UNC share).
static void sys_win_path_shape(const wchar_t* text, size_t units, bool* drive, bool* unc)
{
	*drive = units >= 3 && ((text[0] >= L'A' && text[0] <= L'Z') || (text[0] >= L'a' && text[0] <= L'z')) &&
	         text[1] == L':' && (text[2] == L'\\' || text[2] == L'/');
	*unc = units >= 3 && (text[0] == L'\\' || text[0] == L'/') && (text[1] == L'\\' || text[1] == L'/');
}

// Converts UTF-8 text to UTF-16 at dest, which holds SYS_WIN_MAX_PATH units. Text that is empty, holds a NUL, is not valid UTF-8, or
// converts to SYS_WIN_MAX_PATH units or more is DD_INVALID_ARGUMENT, and nothing is written then.
static dd_status sys_win_convert(const dd_string text, wchar_t* dest, size_t* units, dd_error* error)
{
	if (text.len == 0 || text.len > INT32_MAX || memchr(text.p, 0, text.len) != NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}

	const int counted = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)text.p, (int)text.len, NULL, 0);
	if (counted <= 0 || counted >= SYS_WIN_MAX_PATH)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)text.p, (int)text.len, dest, counted) != counted)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	*units = (size_t)counted;
	return DD_OK;
}

// A name that the system takes as it is, such as an environment variable's: converted and terminated, but neither resolved
// nor prefixed, since "PATH" is not a path.
dd_status sys_win_text_make(const dd_string text, sys_win_path* out, dd_error* error)
{
	size_t units = 0;
	const dd_status converted = sys_win_convert(text, out->text, &units, error);
	if (converted != DD_OK)
	{
		return converted;
	}
	out->text[units] = 0;
	return DD_OK;
}

dd_status sys_win_path_make(const dd_string path, sys_win_path* out, dd_error* error)
{
	// The text is converted after room for the longest prefix, so a path that needs one moves no further than it must.
	const size_t room = 8;
	wchar_t* text = out->text + room;
	size_t units = 0;
	const dd_status converted = sys_win_convert(path, text, &units, error);
	if (converted != DD_OK)
	{
		return converted;
	}

	const bool prefixed = units >= 4 && text[0] == L'\\' && text[1] == L'\\' && (text[2] == L'?' || text[2] == L'.') &&
	                      text[3] == L'\\';
	bool drive = false;
	bool unc = false;
	sys_win_path_shape(text, units, &drive, &unc);

	// Every path that is not already prefixed is resolved first. The \\?\ form turns off the system's own resolution, so "." and
	// ".." must be gone, and a relative name made absolute, before the prefix is decided from the resolved length.
	if (!prefixed)
	{
		wchar_t full[SYS_WIN_MAX_PATH + 8];
		text[units] = 0;
		const DWORD resolved = GetFullPathNameW(text, SYS_WIN_MAX_PATH + 8, full, NULL);
		if (resolved == 0)
		{
			return sys_win_fail(error, GetLastError());
		}
		if (resolved >= SYS_WIN_MAX_PATH)
		{
			(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
			return DD_INVALID_ARGUMENT;
		}
		units = resolved;
		memcpy(text, full, (units + 1) * sizeof(wchar_t));
		sys_win_path_shape(text, units, &drive, &unc);
	}
	size_t total = units;

	if (!prefixed && units >= 240 && (drive || unc))
	{
		if (drive)
		{
			memmove(out->text + 4, text, units * sizeof(wchar_t));
			out->text[0] = L'\\';
			out->text[1] = L'\\';
			out->text[2] = L'?';
			out->text[3] = L'\\';
			total = units + 4;
		}
		else
		{
			// \\server\share becomes \\?\UNC\server\share: the two leading backslashes are replaced by the prefix.
			memmove(out->text + 8, text + 2, (units - 2) * sizeof(wchar_t));
			const wchar_t prefix[] = L"\\\\?\\UNC\\";
			memcpy(out->text, prefix, 8 * sizeof(wchar_t));
			total = units - 2 + 8;
		}
		for (size_t i = 0; i < total; ++i)
		{
			if (out->text[i] == L'/')
			{
				out->text[i] = L'\\';
			}
		}
	}
	else
	{
		memmove(out->text, text, units * sizeof(wchar_t));
	}

	out->text[total] = 0;
	return DD_OK;
}

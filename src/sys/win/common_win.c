// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows backend's shared helpers - Win32 errors as statuses with the system's words, and the conversions
// between UTF-8 and UTF-16 that every path and name passes through, as WTF-8 so a name holding a lone surrogate comes
// back to the same name.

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

static bool sys_win_is_high(const uint32_t unit)
{
	return unit >= 0xD800u && unit <= 0xDBFFu;
}

static bool sys_win_is_low(const uint32_t unit)
{
	return unit >= 0xDC00u && unit <= 0xDFFFu;
}

size_t sys_win_wtf8_size(const wchar_t* wide, const size_t units)
{
	size_t bytes = 0;
	for (size_t i = 0; i < units; ++i)
	{
		const uint32_t unit = (uint16_t)wide[i];
		if (unit < 0x80u)
		{
			bytes += 1;
		}
		else if (unit < 0x800u)
		{
			bytes += 2;
		}
		else if (sys_win_is_high(unit) && i + 1 < units && sys_win_is_low((uint16_t)wide[i + 1]))
		{
			bytes += 4;
			++i;
		}
		else
		{
			bytes += 3;
		}
	}
	return bytes;
}

void sys_win_wtf8_write(const wchar_t* wide, const size_t units, uint8_t* out)
{
	size_t at = 0;
	for (size_t i = 0; i < units; ++i)
	{
		uint32_t point = (uint16_t)wide[i];
		if (sys_win_is_high(point) && i + 1 < units && sys_win_is_low((uint16_t)wide[i + 1]))
		{
			point = 0x10000u + ((point - 0xD800u) << 10) + ((uint16_t)wide[i + 1] - 0xDC00u);
			++i;
		}
		if (point < 0x80u)
		{
			out[at++] = (uint8_t)point;
		}
		else if (point < 0x800u)
		{
			out[at++] = (uint8_t)(0xC0u | (point >> 6));
			out[at++] = (uint8_t)(0x80u | (point & 0x3Fu));
		}
		else if (point < 0x10000u)
		{
			out[at++] = (uint8_t)(0xE0u | (point >> 12));
			out[at++] = (uint8_t)(0x80u | ((point >> 6) & 0x3Fu));
			out[at++] = (uint8_t)(0x80u | (point & 0x3Fu));
		}
		else
		{
			out[at++] = (uint8_t)(0xF0u | (point >> 18));
			out[at++] = (uint8_t)(0x80u | ((point >> 12) & 0x3Fu));
			out[at++] = (uint8_t)(0x80u | ((point >> 6) & 0x3Fu));
			out[at++] = (uint8_t)(0x80u | (point & 0x3Fu));
		}
	}
}

dd_status sys_win_wtf8_widen(const uint8_t* text, const size_t len, wchar_t* out, size_t* units)
{
	size_t count = 0;
	bool after_high = false;
	size_t i = 0;
	while (i < len)
	{
		const uint32_t lead = text[i];
		size_t extra = 0;
		uint32_t point = 0;
		uint32_t least = 0;
		if (lead < 0x80u)
		{
			point = lead;
		}
		else if (lead >= 0xC2u && lead <= 0xDFu)
		{
			extra = 1;
			point = lead & 0x1Fu;
			least = 0x80u;
		}
		else if (lead >= 0xE0u && lead <= 0xEFu)
		{
			extra = 2;
			point = lead & 0x0Fu;
			least = 0x800u;
		}
		else if (lead >= 0xF0u && lead <= 0xF4u)
		{
			extra = 3;
			point = lead & 0x07u;
			least = 0x10000u;
		}
		else
		{
			return DD_INVALID_ARGUMENT;
		}
		if (extra > len - i - 1)
		{
			return DD_INVALID_ARGUMENT;
		}
		for (size_t k = 1; k <= extra; ++k)
		{
			const uint32_t next = text[i + k];
			if ((next & 0xC0u) != 0x80u)
			{
				return DD_INVALID_ARGUMENT;
			}
			point = (point << 6) | (next & 0x3Fu);
		}
		if (point < least || point > 0x10FFFFu)
		{
			return DD_INVALID_ARGUMENT;
		}
		// A high surrogate then a low one, each on its own, is a pair UTF-8 writes as four bytes: two spellings of one
		// name are not allowed.
		if (after_high && sys_win_is_low(point))
		{
			return DD_INVALID_ARGUMENT;
		}
		after_high = sys_win_is_high(point);
		if (point >= 0x10000u)
		{
			if (out != NULL)
			{
				out[count] = (wchar_t)(0xD800u + ((point - 0x10000u) >> 10));
				out[count + 1] = (wchar_t)(0xDC00u + ((point - 0x10000u) & 0x3FFu));
			}
			count += 2;
		}
		else
		{
			if (out != NULL)
			{
				out[count] = (wchar_t)point;
			}
			count += 1;
		}
		i += extra + 1;
	}
	*units = count;
	return DD_OK;
}

dd_status sys_win_narrow(const wchar_t* wide, const size_t units, dd_slice_u8 storage, dd_string* out)
{
	const size_t needed = sys_win_wtf8_size(wide, units);
	if (needed >= storage.len)
	{
		return DD_TOO_SMALL;
	}
	sys_win_wtf8_write(wide, units, storage.p);
	storage.p[needed] = 0;
	out->p = storage.p;
	out->len = needed;
	return DD_OK;
}

dd_status sys_win_arena_text(dd_arena* scratch, const wchar_t* wide, const size_t units, dd_string* out)
{
	const size_t needed = sys_win_wtf8_size(wide, units);
	uint8_t* bytes = dd_arena_alloc_uninit(scratch, needed + 1, 1);
	if (bytes == NULL)
	{
		return DD_NO_MEMORY;
	}
	sys_win_wtf8_write(wide, units, bytes);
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

// Converts WTF-8 text to UTF-16 at dest, which holds SYS_WIN_MAX_PATH units. Text that is empty, holds a NUL, is not WTF-8, or
// converts to SYS_WIN_MAX_PATH units or more is DD_INVALID_ARGUMENT, and nothing is written then.
static dd_status sys_win_convert(const dd_string text, wchar_t* dest, size_t* units, dd_error* error)
{
	if (text.len == 0 || text.len > INT32_MAX || memchr(text.p, 0, text.len) != NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}

	size_t counted = 0;
	if (sys_win_wtf8_widen(text.p, text.len, NULL, &counted) != DD_OK || counted == 0 || counted >= SYS_WIN_MAX_PATH)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	(void)sys_win_wtf8_widen(text.p, text.len, dest, &counted);
	*units = counted;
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

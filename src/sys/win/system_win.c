// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows' environment, its random bytes from the system's preferred generator, and clearing memory.

#include "sys_win.h"

#include "libdesktop/sys/system.h"

#include <bcrypt.h>
#include <inttypes.h>
#include <stdio.h>

// The UTF-8 bytes of the UTF-16 text, with its terminator: what a value takes in the caller's storage.
static size_t sys_win_narrow_size(const wchar_t* wide, size_t units)
{
	int count;
	if (units == 0 || units > INT32_MAX)
	{
		return 1;
	}
	count = WideCharToMultiByte(CP_UTF8, 0, wide, (int)units, NULL, 0, NULL, NULL);
	return count > 0 ? (size_t)count + 1 : 1;
}

// The value of the variable named name in the environment block, compared as the system compares names: ordinally,
// ignoring case. A name begins with its first unit, so the system's "=C:" entries are found by their own names. Null
// when there is none.
static const wchar_t* sys_win_env_find(const wchar_t* block, const wchar_t* name, const size_t name_units)
{
	for (const wchar_t* entry = block; *entry != L'\0'; entry += wcslen(entry) + 1)
	{
		const wchar_t* equals = entry[0] != L'\0' ? wcschr(entry + 1, L'=') : NULL;
		if (equals == NULL)
		{
			continue;
		}
		const size_t units = (size_t)(equals - entry);
		if (units == name_units && CompareStringOrdinal(entry, (int)units, name, (int)name_units, TRUE) == CSTR_EQUAL)
		{
			return equals + 1;
		}
	}
	return NULL;
}

// The value is read from a copy of the environment block the system makes, rather than into a buffer of the largest
// size a value can have, which is far more than a frame may hold.
dd_status sys_env_get(const dd_string name, dd_slice_u8 storage, dd_string* value, size_t* needed, dd_error* error)
{
	sys_win_path wide_name;
	const dd_status made = sys_win_text_make(name, &wide_name, error);
	if (made != DD_OK)
	{
		return made;
	}
	const size_t name_units = wcslen(wide_name.text);
	wchar_t* block = GetEnvironmentStringsW();
	if (block == NULL)
	{
		return sys_win_fail(error, GetLastError());
	}
	const wchar_t* found = sys_win_env_find(block, wide_name.text, name_units);
	dd_status status = DD_OK;
	if (found == NULL)
	{
		status = sys_win_fail(error, ERROR_ENVVAR_NOT_FOUND);
	}
	else
	{
		const size_t units = wcslen(found);
		if (needed != NULL)
		{
			*needed = sys_win_narrow_size(found, units);
		}
		status = sys_win_narrow(found, units, storage, value);
	}
	FreeEnvironmentStringsW(block);
	return status;
}

dd_status sys_random_bytes(const dd_slice_u8 out, dd_error* error)
{
	size_t done = 0;
	while (done < out.len)
	{
		const size_t left = out.len - done;
		const uint32_t chunk = left > 0x40000000u ? 0x40000000u : (uint32_t)left;
		const NTSTATUS status = BCryptGenRandom(NULL, out.p + done, (uint32_t)chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
		if (!BCRYPT_SUCCESS(status))
		{
			char text[96];
			const int written = snprintf(text, sizeof text, "BCryptGenRandom failed with status 0x%08" PRIx32,
			                             (uint32_t)status);
			const size_t len = written <= 0 ? 0 : (size_t)written < sizeof text ? (size_t)written : sizeof text - 1;
			sys_secure_zero(out);
			return dd_fail(error, DD_IO, dd_string_make((const uint8_t*)text, len));
		}
		done += chunk;
	}
	return DD_OK;
}

void sys_secure_zero(const dd_slice_u8 memory)
{
	if (memory.p != NULL && memory.len != 0)
	{
		SecureZeroMemory(memory.p, memory.len);
	}
}

dd_status sys_os_environment(dd_arena* scratch, sys_draft_vars* out, dd_error* error)
{
	out->p = NULL;
	out->len = 0;

	wchar_t* block = GetEnvironmentStringsW();
	if (block == NULL)
	{
		return sys_win_fail(error, GetLastError());
	}

	// The block holds NAME=VALUE entries, each NUL-terminated, and an empty entry at its end. Entries that begin with '='
	// are the system's own drive working folders, which are not variables.
	size_t count = 0;
	for (const wchar_t* entry = block; *entry != L'\0'; entry += wcslen(entry) + 1)
	{
		if (entry[0] != L'=' && wcschr(entry, L'=') != NULL)
		{
			++count;
		}
	}

	sys_draft_var* vars = dd_arena_array(scratch, count, sizeof *vars, _Alignof(sys_draft_var));
	if (vars == NULL && count != 0)
	{
		FreeEnvironmentStringsW(block);
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_make(NULL, 0));
		return DD_NO_MEMORY;
	}

	dd_status status = DD_OK;
	size_t next = 0;
	// The second walk meets the entries the first counted, the block being the same; next < count keeps it to them.
	for (const wchar_t* entry = block; status == DD_OK && next < count && *entry != L'\0'; entry += wcslen(entry) + 1)
	{
		if (entry[0] == L'=')
		{
			continue;
		}
		const wchar_t* equals = wcschr(entry, L'=');
		if (equals == NULL)
		{
			continue;
		}

		const size_t name_units = (size_t)(equals - entry);
		const size_t value_units = wcslen(equals + 1);
		dd_string name = {NULL, 0};
		dd_string value = {NULL, 0};
		status = sys_win_arena_text(scratch, entry, name_units, &name);
		if (status == DD_OK)
		{
			status = sys_win_arena_text(scratch, equals + 1, value_units, &value);
		}
		if (status != DD_OK)
		{
			break;
		}
		vars[next].name = name;
		vars[next].value = value;
		++next;
	}

	FreeEnvironmentStringsW(block);
	if (status != DD_OK)
	{
		(void)dd_fail(error, status, dd_string_make(NULL, 0));
		return status;
	}
	out->p = vars;
	out->len = next;
	return DD_OK;
}

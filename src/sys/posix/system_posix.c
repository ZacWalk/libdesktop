// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the POSIX environment, random bytes from the system's generator, and clearing memory the compiler must keep.

#include "sys_posix.h"

#include "libdesktop/sys/system.h"

#include <stdlib.h>
#include <sys/random.h>

dd_status sys_env_get(const dd_string name, const dd_slice_u8 storage, dd_string* value, size_t* needed,
                      dd_error* error)
{
	if (name.len == 0 || name.len >= SYS_POSIX_MAX_PATH || memchr(name.p, 0, name.len) != NULL ||
	    memchr(name.p, '=', name.len) != NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	char key[SYS_POSIX_MAX_PATH];
	memcpy(key, name.p, name.len);
	key[name.len] = 0;
	const char* text = getenv(key);
	if (text == NULL)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_make(NULL, 0));
		return DD_NOT_FOUND;
	}
	if (needed != NULL)
	{
		*needed = strlen(text) + 1;
	}
	return sys_posix_text_result(storage, text, value);
}

dd_status sys_random_bytes(const dd_slice_u8 out, dd_error* error)
{
	// getentropy takes at most 256 bytes a call.
	size_t done = 0;
	while (done < out.len)
	{
		const size_t chunk = (out.len - done) > 256 ? 256 : out.len - done;
		if (getentropy(out.p + done, chunk) != 0)
		{
			const int code = errno;
			sys_secure_zero(out);
			return sys_posix_fail(error, code);
		}
		done += chunk;
	}
	return DD_OK;
}

void sys_secure_zero(const dd_slice_u8 memory)
{
	// Through a volatile pointer, so the stores are not removed as dead.
	volatile uint8_t* bytes = memory.p;
	for (size_t i = 0; i < memory.len; ++i)
	{
		bytes[i] = 0;
	}
}

dd_status sys_os_environment(dd_arena* scratch, sys_draft_vars* out, dd_error* error)
{
	out->p = NULL;
	out->len = 0;

	// Entries that begin with '=' are not variables, and an entry without '=' is not one either.
	size_t count = 0;
	for (char** entry = sys_posix_environ(); *entry != NULL; ++entry)
	{
		if ((*entry)[0] != '=' && strchr(*entry, '=') != NULL)
		{
			++count;
		}
	}

	sys_draft_var* vars = dd_arena_array(scratch, count, sizeof *vars, _Alignof(sys_draft_var));
	if (vars == NULL && count != 0)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_make(NULL, 0));
		return DD_NO_MEMORY;
	}

	size_t next = 0;
	// The second walk meets the entries the first counted; next < count keeps it to them should another grow environ.
	for (char** entry = sys_posix_environ(); next < count && *entry != NULL; ++entry)
	{
		const char* text = *entry;
		const char* equals = strchr(text, '=');
		if (text[0] == '=' || equals == NULL)
		{
			continue;
		}
		const dd_string name = dd_arena_string(scratch, ld_string_make((const uint8_t*)text, (size_t)(equals - text)));
		const dd_string value = dd_arena_string(scratch,
		                                        ld_string_make((const uint8_t*)(equals + 1), strlen(equals + 1)));
		if (scratch->failed)
		{
			(void)dd_fail(error, DD_NO_MEMORY, dd_string_make(NULL, 0));
			return DD_NO_MEMORY;
		}
		vars[next].name = name;
		vars[next].value = value;
		++next;
	}
	out->p = vars;
	out->len = next;
	return DD_OK;
}

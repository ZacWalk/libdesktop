// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the helpers the window-less file services share - path checks, arrays and path text in a call's scratch -
// and the cancel token, with the dd_progress over it. Portable: no system call.

#include "files_internal.h"

void sys_cancel_request(sys_cancel* cancel)
{
	if (cancel != NULL)
	{
		sys_atomic_store_u32(&cancel->requested, 1);
	}
}

bool sys_cancel_requested(const sys_cancel* cancel)
{
	return cancel != NULL && sys_atomic_load_u32(&cancel->requested) != 0;
}

static bool sys_cancel_progress_report(void* ctx, uint64_t done, uint64_t total)
{
	(void)done;
	(void)total;
	return !sys_cancel_requested((const sys_cancel*)ctx);
}

dd_progress sys_cancel_progress(sys_cancel* cancel)
{
	dd_progress p;
	p.report = sys_cancel_progress_report;
	p.ctx = cancel;
	return p;
}

bool sys_files_has_nul(dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == 0)
		{
			return true;
		}
	}
	return false;
}

dd_status sys_files_check_path(dd_string path, dd_error* error)
{
	if (path.len == 0)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("A path is empty."));
	}
	if (sys_files_has_nul(path))
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("A path contains a NUL byte."));
	}
	return DD_OK;
}

void* sys_files_push(dd_arena* arena, void* items, size_t* count, size_t* cap, size_t size, const void* item)
{
	size_t at;
	if (*count == *cap)
	{
		size_t new_cap = 16;
		size_t old_bytes;
		size_t new_bytes;
		if (*cap != 0 && !dd_mul_size(*cap, 2, &new_cap))
		{
			return NULL;
		}
		if (!dd_mul_size(*cap, size, &old_bytes) || !dd_mul_size(new_cap, size, &new_bytes))
		{
			return NULL;
		}
		items = dd_arena_grow(arena, items, old_bytes, new_bytes, 8);
		if (items == NULL)
		{
			return NULL;
		}
		*cap = new_cap;
	}
	at = *count * size;
	memcpy((uint8_t*)items + at, item, size);
	++*count;
	return items;
}

dd_string sys_files_join(dd_arena* arena, dd_string folder, dd_string name)
{
	const bool separator = folder.len != 0 && folder.p[folder.len - 1] != '/' && folder.p[folder.len - 1] != '\\';
	size_t len;
	size_t total;
	uint8_t* p;
	if (!dd_add_size(folder.len, separator ? 1 : 0, &len) || !dd_add_size(len, name.len, &len) ||
	    !dd_add_size(len, 1, &total))
	{
		arena->failed = true;
		return dd_string_make(NULL, 0);
	}
	p = (uint8_t*)dd_arena_alloc_uninit(arena, total, 1);
	if (p == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	if (folder.len != 0)
	{
		memcpy(p, folder.p, folder.len);
	}
	if (separator)
	{
		p[folder.len] = '/';
	}
	if (name.len != 0)
	{
		memcpy(p + folder.len + (separator ? 1 : 0), name.p, name.len);
	}
	p[len] = 0;
	return dd_string_make(p, len);
}

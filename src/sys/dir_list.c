// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a folder's listing - read in pieces into the caller's arrays (sys_dir_next), or kept whole as one packed block
// (sys_dir_list). Both read the folder through the backends' one step, sys_dir_next_one, the one place the system's
// listing is read.

#include "sys_internal.h"

#include <stddef.h>
#include <string.h>

// A name the system can hold is at most 255 UTF-16 units or 255 bytes: 765 bytes of UTF-8 at the most.
enum
{
	SYS_DIR_NAME_STORAGE = 1024
};

dd_status sys_dir_next(sys_dir_iter* it, sys_dir_entries out, dd_slice_u8 names, size_t* count, dd_error* error)
{
	size_t used = 0;
	size_t n = 0;
	*count = 0;
	while (n < out.len)
	{
		sys_dir_entry entry;
		bool found = false;
		const dd_status status = sys_dir_next_one(it, ld_slice_u8_sub(names, used, names.len - used), &entry, &found,
		                                          error);
		if (status == DD_TOO_SMALL && n != 0)
		{
			break;
		}
		if (status != DD_OK)
		{
			return status;
		}
		if (!found)
		{
			break;
		}
		out.p[n] = entry;
		++n;
		used += entry.name.len + 1;
	}
	*count = n;
	return DD_OK;
}

typedef struct sys_entry_list
{
	sys_draft_entry* p;
	size_t len;
	size_t cap;
} sys_entry_list;

// Appends one entry to the list in scratch, growing it in place when the arena allows and by doubling otherwise.
static dd_status sys_entry_list_add(dd_arena* scratch, sys_entry_list* list, const sys_draft_entry* entry)
{
	if (list->len == list->cap)
	{
		const size_t cap = list->cap != 0 ? list->cap * 2 : 64;
		size_t old_bytes;
		size_t new_bytes;
		sys_draft_entry* grown;
		if (!dd_mul_size(list->len, sizeof *list->p, &old_bytes) || !dd_mul_size(cap, sizeof *list->p, &new_bytes))
		{
			return DD_NO_MEMORY;
		}
		grown = (sys_draft_entry*)dd_arena_grow(scratch, list->p, old_bytes, new_bytes, _Alignof(sys_draft_entry));
		if (grown == NULL)
		{
			return DD_NO_MEMORY;
		}
		list->p = grown;
		list->cap = cap;
	}
	list->p[list->len] = *entry;
	++list->len;
	return DD_OK;
}

// Reads the folder's entries into the list, each name copied into scratch.
static dd_status sys_dir_read_all(dd_string path, dd_arena* scratch, sys_entry_list* list, dd_error* error)
{
	sys_dir_iter it;
	dd_status status;
	memset(&it, 0, sizeof it);
	status = sys_dir_open(path, &it, error);
	while (status == DD_OK)
	{
		uint8_t storage_bytes[SYS_DIR_NAME_STORAGE];
		sys_dir_entry entry;
		sys_draft_entry draft;
		bool found = false;
		status = sys_dir_next_one(&it, dd_slice_of(storage_bytes, sizeof storage_bytes), &entry, &found, error);
		if (status != DD_OK || !found)
		{
			break;
		}
		draft.name = dd_arena_string(scratch, entry.name);
		draft.info = entry.info;
		if (draft.name.p == NULL && entry.name.len != 0)
		{
			status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("the listing's scratch was refused"));
			break;
		}
		status = sys_entry_list_add(scratch, list, &draft);
		if (status != DD_OK)
		{
			(void)dd_fail(error, status, dd_string_cstr("the listing's scratch was refused"));
		}
	}
	sys_dir_close(&it);
	return status;
}

dd_status sys_dir_list(dd_string path, dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error)
{
	sys_entry_list list = {NULL, 0, 0};
	dd_arena_mark mark;
	dd_status status;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	status = sys_dir_read_all(path, scratch, &list, error);
	if (status == DD_OK)
	{
		sys_draft_entries entries;
		entries.p = list.p;
		entries.len = list.len;
		status = sys_pack_listing(entries, pack, out, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

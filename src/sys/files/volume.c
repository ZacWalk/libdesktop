// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: drives and storage - the drives' list packed through the caller's dd_pack, and a path's volume described by
// value. The system's part is the natives in the fenced files of each system.

#include "files_internal.h"

typedef struct sys_drives_head
{
	dd_block block;
	dd_span drives; // sys_drive
} sys_drives_head;

_Static_assert(sizeof(sys_drive) == 56, "a drive record is 56 bytes");
_Static_assert(sizeof(sys_drives_head) == 24, "the drives' head is 24 bytes");

static void sys_drives_pack_layout(dd_packer* p, const void* draft_v)
{
	const sys_native_drives* draft = (const sys_native_drives*)draft_v;
	const dd_ref head_ref = dd_pack_space(p, sizeof(sys_drives_head), _Alignof(sys_drives_head));
	const dd_span records_span = dd_pack_array(p, draft->len, sizeof(sys_drive), _Alignof(sys_drive));
	sys_drive* records = (sys_drive*)dd_packer_records(p, records_span);
	sys_drives_head* head;
	for (size_t i = 0; i < draft->len; ++i)
	{
		const sys_native_drive* in = &draft->p[i];
		const dd_ref name = dd_pack_string(p, in->name);
		const dd_ref vol_name = dd_pack_string(p, in->vol_name);
		const dd_ref file_system = dd_pack_string(p, in->file_system);
		if (records == NULL)
		{
			continue;
		}
		records[i].used = in->used;
		records[i].available = in->available;
		records[i].capacity = in->capacity;
		records[i].type = in->type;
		records[i].zero = 0;
		records[i].name = name;
		records[i].vol_name = vol_name;
		records[i].file_system = file_system;
	}
	head = (sys_drives_head*)dd_packer_at(p, head_ref);
	if (head != NULL)
	{
		head->drives = records_span;
	}
}

dd_status sys_drives_scan(dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error)
{
	sys_native_drives drives = {NULL, 0};
	dd_arena_mark mark;
	dd_status status;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	status = sys_native_drive_list(scratch, &drives, error);
	if (status == DD_OK)
	{
		status = sys_pack_result(sys_drives_pack_layout, &drives, SYS_DRIVES_MAGIC, SYS_DRIVES_VERSION, pack, out,
		                         error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

const sys_drive* sys_drives_entries(const dd_block* drives, size_t* count)
{
	const sys_drives_head* head = (const sys_drives_head*)sys_block_root(drives, SYS_DRIVES_MAGIC, SYS_DRIVES_VERSION,
	                                                                     sizeof(sys_drives_head));
	*count = 0;
	if (head == NULL)
	{
		return NULL;
	}
	return (const sys_drive*)dd_block_array(drives, head->drives, sizeof(sys_drive), _Alignof(sys_drive), count);
}

dd_status sys_storage_of(dd_string path, dd_arena* scratch, sys_storage* out, dd_error* error)
{
	dd_arena_mark mark;
	dd_status status = sys_files_check_path(path, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	status = sys_native_storage(path, scratch, out, error);
	dd_arena_restore(scratch, mark);
	return status;
}

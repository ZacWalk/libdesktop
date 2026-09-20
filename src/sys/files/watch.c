// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folders a watch reports as changed, packed through the caller's dd_pack. The watch itself is each system's,
// in its fenced file; this file is what they all hand their changes to.

#include "files_internal.h"

typedef struct sys_changes_head
{
	dd_block block;
	dd_span folders; // dd_ref, one for each folder's name
} sys_changes_head;

_Static_assert(sizeof(sys_changes_head) == 24, "the changes' head is 24 bytes");

static void sys_changes_layout(dd_packer* p, const void* draft_v)
{
	const dd_view_string* names = (const dd_view_string*)draft_v;
	const dd_ref head_ref = dd_pack_space(p, sizeof(sys_changes_head), _Alignof(sys_changes_head));
	const dd_span refs_span = dd_pack_array(p, names->len, sizeof(dd_ref), _Alignof(dd_ref));
	dd_ref* refs = (dd_ref*)dd_packer_records(p, refs_span);
	sys_changes_head* head;
	for (size_t i = 0; i < names->len; ++i)
	{
		const dd_ref name = dd_pack_string(p, names->p[i]);
		if (refs != NULL)
		{
			refs[i] = name;
		}
	}
	head = (sys_changes_head*)dd_packer_at(p, head_ref);
	if (head != NULL)
	{
		head->folders = refs_span;
	}
}

dd_status sys_files_pack_changes(dd_view_string names, dd_pack* pack, const dd_block** out, dd_error* error)
{
	return sys_pack_result(sys_changes_layout, &names, SYS_CHANGES_MAGIC, SYS_CHANGES_VERSION, pack, out, error);
}

const dd_ref* sys_watch_changed(const dd_block* changes, size_t* count)
{
	const sys_changes_head* head = (const sys_changes_head*)sys_block_root(changes, SYS_CHANGES_MAGIC,
	                                                                       SYS_CHANGES_VERSION,
	                                                                       sizeof(sys_changes_head));
	*count = 0;
	if (head == NULL)
	{
		return NULL;
	}
	return (const dd_ref*)dd_block_array(changes, head->folders, sizeof(dd_ref), _Alignof(dd_ref), count);
}

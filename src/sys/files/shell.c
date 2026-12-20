// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a file's shell description, packed through the caller's dd_pack, with accessors that read it.

#include "files_internal.h"

// The packed description: its header is the result's first struct, at the start of its block.
typedef struct sys_shell_head
{
	dd_block block;
	dd_ref type_name;
	dd_ref title;
	dd_ref keywords;
	uint32_t rating;
	uint32_t zero; // padding: zero
} sys_shell_head;

_Static_assert(sizeof(sys_shell_head) == 48, "the shell description header is 48 bytes");

static void sys_shell_layout(dd_packer* p, const void* draft_v)
{
	const sys_native_props* in = (const sys_native_props*)draft_v;
	const dd_ref head_ref = dd_pack_space(p, sizeof(sys_shell_head), _Alignof(sys_shell_head));
	const dd_ref type_name = dd_pack_string(p, in->type_name);
	const dd_ref title = dd_pack_string(p, in->title);
	const dd_ref keywords = dd_pack_string(p, in->keywords);
	sys_shell_head* head = (sys_shell_head*)dd_packer_at(p, head_ref);
	if (head != NULL)
	{
		head->type_name = type_name;
		head->title = title;
		head->keywords = keywords;
		head->rating = in->rating;
		head->zero = 0;
	}
}

dd_status sys_shell_properties(dd_string path, dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error)
{
	sys_native_props shell = {{NULL, 0}, {NULL, 0}, {NULL, 0}, 0};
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
	status = sys_native_shell(path, scratch, &shell, error);
	if (status == DD_OK)
	{
		status = sys_pack_result(sys_shell_layout, &shell, SYS_SHELL_MAGIC, SYS_SHELL_VERSION, pack, out, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

static const sys_shell_head* sys_shell_head_of(const dd_block* properties)
{
	return (const sys_shell_head*)sys_block_root(properties, SYS_SHELL_MAGIC, SYS_SHELL_VERSION,
	                                             sizeof(sys_shell_head));
}

dd_string sys_shell_type_name(const dd_block* properties)
{
	const sys_shell_head* head = sys_shell_head_of(properties);
	return head != NULL ? dd_block_string(properties, head->type_name) : dd_string_make(NULL, 0);
}

dd_string sys_shell_title(const dd_block* properties)
{
	const sys_shell_head* head = sys_shell_head_of(properties);
	return head != NULL ? dd_block_string(properties, head->title) : dd_string_make(NULL, 0);
}

dd_string sys_shell_keywords(const dd_block* properties)
{
	const sys_shell_head* head = sys_shell_head_of(properties);
	return head != NULL ? dd_block_string(properties, head->keywords) : dd_string_make(NULL, 0);
}

uint32_t sys_shell_rating(const dd_block* properties)
{
	const sys_shell_head* head = sys_shell_head_of(properties);
	return head != NULL ? head->rating : 0;
}

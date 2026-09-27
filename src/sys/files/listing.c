// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a path's state, a folder's listing with that state, the files of a tree a wildcard selects, a folder's size,
// and the rules for names - packed through the caller's dd_pack, their walks in the caller's scratch. The system's part is
// the natives in the fenced files of each system; the walks here are explicit stacks, never recursion.

#include "files_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The packed listing: its header is the result's first struct, at the start of its block.
typedef struct sys_listing_head
{
	dd_block block;
	dd_span entries; // sys_entry
} sys_listing_head;

_Static_assert(sizeof(sys_entry) == 56, "a listing record is 56 bytes");
_Static_assert(sizeof(sys_listing_head) == 24, "a listing's head is 24 bytes");

dd_status sys_path_state_get(dd_string path, sys_path_state* out, dd_error* error)
{
	const dd_status status = sys_files_check_path(path, error);
	if (status != DD_OK)
	{
		return status;
	}
	return sys_native_state(path, out, error);
}

const sys_entry* sys_listing_entries(const dd_block* listing, size_t* count)
{
	const sys_listing_head* head = (const sys_listing_head*)sys_block_root(listing, SYS_LISTING_MAGIC,
	                                                                       SYS_LISTING_VERSION,
	                                                                       sizeof(sys_listing_head));
	*count = 0;
	if (head == NULL)
	{
		return NULL;
	}
	return (const sys_entry*)dd_block_array(listing, head->entries, sizeof(sys_entry), _Alignof(sys_entry), count);
}

dd_string sys_listing_name(const dd_block* listing, const sys_entry* entry)
{
	return dd_block_string(listing, entry->name);
}

static void sys_listing_layout(dd_packer* p, const void* draft_v)
{
	const sys_native_entries* draft = (const sys_native_entries*)draft_v;
	const dd_ref head_ref = dd_pack_space(p, sizeof(sys_listing_head), _Alignof(sys_listing_head));
	const dd_span records_span = dd_pack_array(p, draft->len, sizeof(sys_entry), _Alignof(sys_entry));
	sys_entry* records = (sys_entry*)dd_packer_records(p, records_span);
	sys_listing_head* head;
	for (size_t i = 0; i < draft->len; ++i)
	{
		const sys_native_entry* in = &draft->p[i];
		const dd_ref name = dd_pack_string(p, in->name);
		const bool identity = (in->flags & SYS_STATE_IDENTITY) != 0;
		if (records == NULL)
		{
			continue;
		}
		records[i].size = in->size;
		records[i].created = in->created;
		records[i].modified = in->modified;
		records[i].volume = identity ? in->volume : 0;
		records[i].index = identity ? in->index : 0;
		records[i].name = name;
		records[i].flags = in->flags;
		records[i].zero = 0;
	}
	head = (sys_listing_head*)dd_packer_at(p, head_ref);
	if (head != NULL)
	{
		head->entries = records_span;
	}
}

dd_status sys_files_pack_listing(sys_native_entries entries, dd_pack* pack, const dd_block** out, dd_error* error)
{
	return sys_pack_result(sys_listing_layout, &entries, SYS_LISTING_MAGIC, SYS_LISTING_VERSION, pack, out, error);
}

// Keeps an entry the caller asked for: a hidden one only when show_hidden.
static bool sys_listing_keeps(const sys_native_entry* entry, bool show_hidden)
{
	return show_hidden || (entry->flags & SYS_STATE_HIDDEN) == 0;
}

dd_status sys_listing_list(dd_string folder, bool show_hidden, dd_arena* scratch, dd_pack* pack, const dd_block** out,
                           dd_error* error)
{
	sys_native_entries entries = {NULL, 0};
	dd_arena_mark mark;
	dd_status status = sys_files_check_path(folder, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	status = sys_native_list(folder, scratch, &entries, error);
	if (status == DD_OK)
	{
		// Hidden entries are dropped where they lie, in the scratch the listing was made in, so a large folder is not
		// copied a second time to leave them out.
		if (!show_hidden)
		{
			sys_native_entry* const items = entries.p;
			size_t kept = 0;
			for (size_t i = 0; i < entries.len; ++i)
			{
				if (sys_listing_keeps(&items[i], false))
				{
					items[kept++] = items[i];
				}
			}
			entries.len = kept;
		}
		status = sys_files_pack_listing(entries, pack, out, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// Matches a name against a wildcard: '*' any run of characters, '?' one character, ASCII letters folded. It keeps one
// saved star, which is enough for these patterns, and it steps over whole UTF-8 characters.
static uint8_t sys_listing_fold(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + 32) : c;
}

static size_t sys_listing_step(dd_string text, size_t at)
{
	size_t next = at + 1;
	while (next < text.len && (text.p[next] & 0xC0) == 0x80)
	{
		++next;
	}
	return next;
}

static bool sys_listing_wild(dd_string pattern, dd_string name)
{
	size_t pi = 0;
	size_t si = 0;
	size_t star = 0;
	size_t mark = 0;
	bool has_star = false;
	while (si < name.len)
	{
		if (pi < pattern.len && pattern.p[pi] == '*')
		{
			star = pi++;
			mark = si;
			has_star = true;
		}
		else if (pi < pattern.len && pattern.p[pi] == '?')
		{
			si = sys_listing_step(name, si);
			++pi;
		}
		else if (pi < pattern.len && sys_listing_fold(pattern.p[pi]) == sys_listing_fold(name.p[si]))
		{
			++pi;
			++si;
		}
		else if (has_star)
		{
			pi = star + 1;
			mark = sys_listing_step(name, mark);
			si = mark;
		}
		else
		{
			return false;
		}
	}
	while (pi < pattern.len && pattern.p[pi] == '*')
	{
		++pi;
	}
	return pi == pattern.len;
}

// A folder waiting to be listed: its path, and its name relative to the selection's folder.
typedef struct sys_listing_pending
{
	dd_string path;
	dd_string relative;
} sys_listing_pending;

// The name of an entry from the selection's folder: the entry's name below the root, joined with '/'.
static dd_string sys_listing_relative(dd_arena* arena, dd_string relative, dd_string name)
{
	return relative.len == 0 ? dd_arena_string(arena, name) : sys_files_join(arena, relative, name);
}

// One folder of a selection: its matching files added to found, and its folders to pending when the walk recurses. A
// subfolder that cannot be listed adds nothing; the selection's own folder must list.
static dd_status sys_listing_select_folder(sys_listing_pending item, dd_string wildcard, bool recursive,
                                           bool show_hidden, dd_arena* scratch, sys_listing_pending** pending,
                                           size_t* pending_count, size_t* pending_cap, sys_native_entry** found,
                                           size_t* found_count, size_t* found_cap, dd_error* error)
{
	sys_native_entries entries = {NULL, 0};
	dd_error words = {DD_OK, {0}};
	dd_status status = sys_native_list(item.path, scratch, &entries, &words);
	if (status != DD_OK)
	{
		if (status != DD_NO_MEMORY && item.relative.len != 0)
		{
			return DD_OK;
		}
		sys_error_copy(error, &words);
	}
	for (size_t i = 0; status == DD_OK && i < entries.len; ++i)
	{
		const sys_native_entry* entry = &entries.p[i];
		if (!sys_listing_keeps(entry, show_hidden))
		{
			continue;
		}
		if ((entry->flags & SYS_STATE_DIRECTORY) != 0)
		{
			if (recursive && (entry->flags & SYS_STATE_CAN_RECURSE) != 0)
			{
				sys_listing_pending child;
				child.path = sys_files_join(scratch, item.path, entry->name);
				child.relative = sys_listing_relative(scratch, item.relative, entry->name);
				*pending = child.path.p == NULL || child.relative.p == NULL
				               ? NULL
				               : (sys_listing_pending*)sys_files_push(scratch, *pending, pending_count, pending_cap,
				                                                      sizeof child, &child);
				if (*pending == NULL)
				{
					status = sys_files_no_memory(error);
				}
			}
			continue;
		}
		if (sys_listing_wild(wildcard, entry->name))
		{
			sys_native_entry named = *entry;
			named.name = sys_listing_relative(scratch, item.relative, entry->name);
			*found = named.name.p == NULL ? NULL
			                              : (sys_native_entry*)sys_files_push(scratch, *found, found_count, found_cap,
			                                                                  sizeof named, &named);
			if (*found == NULL)
			{
				status = sys_files_no_memory(error);
			}
		}
	}
	return status;
}

dd_status sys_listing_select(dd_string folder, dd_string wildcard, bool recursive, bool show_hidden,
                             const sys_cancel* cancel, dd_arena* scratch, dd_pack* pack, const dd_block** out,
                             dd_error* error)
{
	sys_listing_pending* pending = NULL;
	size_t pending_count = 0;
	size_t pending_cap = 0;
	sys_native_entry* found = NULL;
	size_t found_count = 0;
	size_t found_cap = 0;
	sys_listing_pending root;
	dd_arena_mark mark;
	dd_status status = sys_files_check_path(folder, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	if (wildcard.len == 0)
	{
		wildcard = dd_string_cstr("*");
	}
	root.path = folder;
	root.relative = dd_string_make(NULL, 0);
	mark = dd_arena_save(scratch);
	pending = (sys_listing_pending*)sys_files_push(scratch, pending, &pending_count, &pending_cap, sizeof root, &root);
	if (pending == NULL)
	{
		dd_arena_restore(scratch, mark);
		return sys_files_no_memory(error);
	}
	while (status == DD_OK && pending_count != 0)
	{
		if (sys_cancel_requested(cancel))
		{
			status = dd_fail(error, DD_CANCELLED, dd_string_cstr("The selection was cancelled."));
			break;
		}
		--pending_count;
		status = sys_listing_select_folder(pending[pending_count], wildcard, recursive, show_hidden, scratch, &pending,
		                                   &pending_count, &pending_cap, &found, &found_count, &found_cap, error);
	}
	if (status == DD_OK && sys_cancel_requested(cancel))
	{
		status = dd_fail(error, DD_CANCELLED, dd_string_cstr("The selection was cancelled."));
	}
	if (status == DD_OK)
	{
		sys_native_entries entries;
		entries.p = found;
		entries.len = found_count;
		status = sys_files_pack_listing(entries, pack, out, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// One folder level in a depth-first summary walk: its listing lives above mark and is restored when the folder ends.
typedef struct sys_summary_level
{
	sys_native_entries entries;
	size_t index;
	dd_string path;
	dd_arena_mark mark;
	struct sys_summary_level* up;
} sys_summary_level;

static sys_summary_level* sys_summary_push(dd_arena* scratch, sys_summary_level* up, dd_string parent, dd_string name,
                                           dd_status* status, dd_error* error)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	sys_summary_level* level = (sys_summary_level*)dd_arena_alloc(scratch, sizeof *level, _Alignof(sys_summary_level));
	const dd_string path = parent.len == 0 ? name : sys_files_join(scratch, parent, name);
	if (level == NULL || path.p == NULL)
	{
		*status = sys_files_no_memory(error);
		dd_arena_restore(scratch, mark);
		return NULL;
	}
	level->entries.p = NULL;
	level->entries.len = 0;
	level->index = 0;
	level->path = path;
	level->mark = mark;
	level->up = up;
	*status = sys_native_list(path, scratch, &level->entries, error);
	if (*status != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		return NULL;
	}
	return level;
}

dd_status sys_folder_summary(dd_string folder, bool show_hidden, const sys_cancel* cancel, dd_arena* scratch,
                             sys_summary* out, dd_error* error)
{
	sys_summary summary = {0, 0, false};
	dd_arena_mark mark;
	sys_summary_level* top = NULL;
	dd_status status = sys_files_check_path(folder, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	if (sys_cancel_requested(cancel))
	{
		summary.cancelled = true;
	}
	else
	{
		top = sys_summary_push(scratch, NULL, dd_string_make(NULL, 0), folder, &status, error);
	}
	while (status == DD_OK && top != NULL)
	{
		if (sys_cancel_requested(cancel))
		{
			summary.cancelled = true;
			break;
		}
		if (top->index >= top->entries.len)
		{
			const dd_arena_mark level_mark = top->mark;
			top = top->up;
			dd_arena_restore(scratch, level_mark);
			continue;
		}
		const sys_native_entry* entry = &top->entries.p[top->index++];
		if (!sys_listing_keeps(entry, show_hidden))
		{
			continue;
		}
		if ((entry->flags & SYS_STATE_DIRECTORY) == 0)
		{
			summary.files += 1;
			summary.bytes += entry->size;
		}
		else if ((entry->flags & SYS_STATE_CAN_RECURSE) != 0)
		{
			dd_error words = {DD_OK, {0}};
			sys_summary_level* child = sys_summary_push(scratch, top, top->path, entry->name, &status, &words);
			if (child != NULL)
			{
				top = child;
			}
			else if (status != DD_NO_MEMORY)
			{
				status = DD_OK; // a subfolder that cannot be listed counts for nothing
			}
			else
			{
				sys_error_copy(error, &words);
			}
		}
	}
	dd_arena_restore(scratch, mark);
	if (status == DD_OK)
	{
		*out = summary;
	}
	return status;
}

bool sys_name_is_valid(dd_string name)
{
	return name.len != 0 && !sys_files_has_nul(name) && sys_native_name_valid(name);
}

dd_status sys_path_canonical(dd_string path, dd_slice_u8 storage, dd_string* out, dd_error* error)
{
	const dd_status status = sys_files_check_path(path, error);
	if (status != DD_OK)
	{
		return status;
	}
	return sys_native_canonical(path, storage, out, error);
}

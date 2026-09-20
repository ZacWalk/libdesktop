// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folder watch, over overlapped ReadDirectoryChangesW - one read outstanding per root, waited on together by
// the caller's take, with no thread of sys's own. The buffers and the roots' paths live in the watch's one block.

#include "files_win.h"

#include "libdesktop/sys/watch.h"

#include <string.h>

enum
{
	// The buffer the system fills for each root: 64 KiB.
	SYS_WATCH_BUFFER = 64 * 1024,
	// The most roots one wait can hold: the system's limit on objects in one wait.
	SYS_WATCH_MAX_ROOTS = MAXIMUM_WAIT_OBJECTS
};

// The filters: attributes, last write, file and folder names.
static const DWORD SYS_WATCH_FILTER = FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_LAST_WRITE |
                                      FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME;

typedef struct sys_watch_slot
{
	HANDLE dir;
	HANDLE event;
	OVERLAPPED overlapped;
	bool pending;
	bool subfolders;
	bool lost; // a take could not report what this root held: the root is reported at the next
	uint8_t* buffer;
	dd_string path;
} sys_watch_slot;

struct sys_watch
{
	size_t size; // the block's, for close
	size_t count;
	sys_watch_slot* slots;
};

// Issues a read for the slot's folder. False when the system refused it, so the slot is no longer watched.
static bool sys_watch_issue(sys_watch_slot* slot)
{
	DWORD unused = 0;
	BOOL ok;
	memset(&slot->overlapped, 0, sizeof slot->overlapped);
	slot->overlapped.hEvent = slot->event;
	ResetEvent(slot->event);
	ok = ReadDirectoryChangesW(slot->dir, slot->buffer, (DWORD)SYS_WATCH_BUFFER, slot->subfolders ? TRUE : FALSE,
	                           SYS_WATCH_FILTER, &unused, &slot->overlapped, NULL);
	slot->pending = ok != FALSE || GetLastError() == ERROR_IO_PENDING;
	return slot->pending;
}

static void sys_watch_release(sys_watch_slot* slot)
{
	if (slot->dir == INVALID_HANDLE_VALUE || slot->dir == NULL)
	{
		return;
	}
	if (slot->pending)
	{
		DWORD ignored = 0;
		CancelIoEx(slot->dir, &slot->overlapped);
		GetOverlappedResult(slot->dir, &slot->overlapped, &ignored, TRUE);
		slot->pending = false;
	}
	CloseHandle(slot->dir);
	if (slot->event != NULL)
	{
		CloseHandle(slot->event);
	}
	slot->dir = NULL;
	slot->event = NULL;
}

// The bytes a watch's block needs: its header and slots, a buffer for each root, and each root's path.
static dd_status sys_watch_block_size(sys_watch_roots roots, size_t* out, dd_error* error)
{
	size_t total = sizeof(sys_watch);
	for (size_t i = 0; i < roots.len; ++i)
	{
		if (!dd_add_size(total, sizeof(sys_watch_slot) + SYS_WATCH_BUFFER + 8 + roots.p[i].path.len + 1, &total))
		{
			(void)dd_fail(error, DD_LIMIT, dd_string_cstr("The watch is too large."));
			return DD_LIMIT;
		}
	}
	*out = total;
	return DD_OK;
}

// Opens the root's folder, and holds it for the watch with its event and first read.
static dd_status sys_watch_open_slot(sys_watch_slot* slot, dd_string path, bool subfolders, dd_error* error)
{
	sys_win_path converted;
	dd_status status = sys_win_path_make(path, &converted, error);
	if (status == DD_OK)
	{
		slot->dir = CreateFileW(converted.text, FILE_LIST_DIRECTORY,
		                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
		                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
		if (slot->dir == INVALID_HANDLE_VALUE)
		{
			const DWORD code = GetLastError();
			slot->dir = NULL;
			status = sys_files_win_missing(code) ? DD_NOT_FOUND : sys_files_win_fail(error, code);
		}
	}
	if (status != DD_OK)
	{
		return status;
	}
	slot->event = CreateEventW(NULL, TRUE, FALSE, NULL);
	slot->subfolders = subfolders;
	if (slot->event == NULL || !sys_watch_issue(slot))
	{
		const DWORD code = GetLastError();
		sys_watch_release(slot);
		return sys_files_win_fail(error, code);
	}
	return DD_OK;
}

dd_status sys_watch_open(sys_watch_roots roots, const dd_allocator* alloc, sys_watch** out, dd_error* error)
{
	sys_watch* watch;
	size_t bytes = 0, at;
	dd_status status = DD_OK;
	if (alloc == NULL)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("A watch needs an allocator."));
	}
	if (roots.len == 0 || roots.len > SYS_WATCH_MAX_ROOTS)
	{
		(void)dd_fail(error, roots.len == 0 ? DD_INVALID_ARGUMENT : DD_LIMIT,
		              dd_string_cstr("A watch needs one to 64 roots."));
		return roots.len == 0 ? DD_INVALID_ARGUMENT : DD_LIMIT;
	}
	for (size_t i = 0; status == DD_OK && i < roots.len; ++i)
	{
		sys_path_state state = {0};
		status = sys_files_check_path(roots.p[i].path, error);
		if (status == DD_OK)
		{
			status = sys_native_state(roots.p[i].path, &state, error);
		}
		if (status == DD_OK && state.presence != SYS_PRESENCE_FOUND)
		{
			(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("A folder to watch is not there."));
			status = DD_NOT_FOUND;
		}
		else if (status == DD_OK && (state.flags & SYS_STATE_DIRECTORY) == 0)
		{
			(void)dd_fail(error, DD_NOT_DIRECTORY, dd_string_cstr("A root to watch is not a folder."));
			status = DD_NOT_DIRECTORY;
		}
	}
	if (status != DD_OK)
	{
		return status;
	}
	status = sys_watch_block_size(roots, &bytes, error);
	if (status != DD_OK)
	{
		return status;
	}
	watch = (sys_watch*)dd_alloc(alloc, bytes);
	if (watch == NULL)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The watch could not be made: memory is short."));
		return DD_NO_MEMORY;
	}
	watch->size = bytes;
	watch->count = roots.len;
	watch->slots = (sys_watch_slot*)(void*)(watch + 1);
	at = sizeof(sys_watch) + roots.len * sizeof(sys_watch_slot);
	for (size_t i = 0; i < roots.len; ++i)
	{
		sys_watch_slot* slot = &watch->slots[i];
		memset(slot, 0, sizeof *slot);
		slot->dir = NULL;
		slot->event = NULL;
		uint8_t* path_text;
		// The buffer starts at a boundary of 8, as ReadDirectoryChangesW needs one of 4.
		at = (at + 7) & ~(size_t)7;
		slot->buffer = (uint8_t*)watch + at;
		at += SYS_WATCH_BUFFER;
		path_text = (uint8_t*)watch + at;
		if (roots.p[i].path.len != 0)
		{
			memcpy(path_text, roots.p[i].path.p, roots.p[i].path.len);
		}
		path_text[roots.p[i].path.len] = 0;
		slot->path = ld_string_make(path_text, roots.p[i].path.len);
		at += roots.p[i].path.len + 1;
	}
	for (size_t i = 0; status == DD_OK && i < roots.len; ++i)
	{
		status = sys_watch_open_slot(&watch->slots[i], watch->slots[i].path, roots.p[i].subfolders, error);
	}
	if (status != DD_OK)
	{
		for (size_t i = 0; i < roots.len; ++i)
		{
			sys_watch_release(&watch->slots[i]);
		}
		dd_free(alloc, watch, bytes);
		return status;
	}
	*out = watch;
	return DD_OK;
}

void sys_watch_close(sys_watch* watch, const dd_allocator* alloc)
{
	if (watch == NULL)
	{
		return;
	}
	for (size_t i = 0; i < watch->count; ++i)
	{
		sys_watch_release(&watch->slots[i]);
	}
	dd_free(alloc, watch, watch->size);
}

// A folder name: the root, a backslash, and the part of a changed entry's name that holds its folder, in the arena.
static dd_string sys_watch_folder(dd_arena* arena, const sys_watch_slot* slot, const wchar_t* name, size_t units)
{
	size_t cut = units;
	dd_string folder;
	dd_string relative;
	uint8_t* p;
	size_t len;
	while (cut > 0 && name[cut - 1] != L'\\')
	{
		--cut;
	}
	/* The part before the last separator is the folder that holds the change; no separator means the root itself. */
	relative = sys_files_win_text(arena, name, cut > 0 ? cut - 1 : 0);
	folder = slot->path;
	if (cut == 0 || relative.len == 0)
	{
		return dd_arena_string(arena, folder);
	}
	len = folder.len + 1 + relative.len;
	p = (uint8_t*)dd_arena_alloc_uninit(arena, len + 1, 1);
	if (p == NULL)
	{
		return ld_string_make(NULL, 0);
	}
	memcpy(p, folder.p, folder.len);
	p[folder.len] = '\\';
	memcpy(p + folder.len + 1, relative.p, relative.len);
	p[len] = 0;
	return ld_string_make(p, len);
}

// The folders one take reports, each once: the names, and an open-addressed table of their indices plus one, so that a
// buffer of a thousand changes across many folders is not a scan of every earlier name per change.
typedef struct sys_watch_names
{
	dd_string* names;
	size_t count;
	size_t cap;
	uint32_t* table;
	size_t slots;
} sys_watch_names;

static uint32_t sys_watch_hash(const dd_string text)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < text.len; ++i)
	{
		h = (h ^ (uint8_t)text.p[i]) * 16777619u;
	}
	return h;
}

static bool sys_watch_known(const sys_watch_names* set, const dd_string name)
{
	if (set->slots == 0)
	{
		return false;
	}
	for (size_t at = sys_watch_hash(name) & (set->slots - 1);; at = (at + 1) & (set->slots - 1))
	{
		const uint32_t entry = set->table[at];
		if (entry == 0)
		{
			return false;
		}
		if (dd_string_eq(set->names[entry - 1], name))
		{
			return true;
		}
	}
}

static void sys_watch_place(sys_watch_names* set, const size_t index)
{
	size_t at = sys_watch_hash(set->names[index]) & (set->slots - 1);
	while (set->table[at] != 0)
	{
		at = (at + 1) & (set->slots - 1);
	}
	set->table[at] = (uint32_t)index + 1;
}

// Adds name, already in the arena, to the set: the caller has seen it is not there.
static dd_status sys_watch_push(sys_watch_names* set, dd_arena* arena, const dd_string name, dd_error* error)
{
	if (arena->failed || name.p == NULL)
	{
		return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The changes could not be reported: memory is short."));
	}
	if ((set->count + 1) * 2 > set->slots)
	{
		const size_t slots = set->slots == 0 ? 64 : set->slots * 2;
		uint32_t* table = (uint32_t*)dd_arena_array(arena, slots, sizeof *table, sizeof *table);
		if (table == NULL)
		{
			return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The changes could not be reported: memory is short."));
		}
		set->table = table;
		set->slots = slots;
		for (size_t i = 0; i < set->count; ++i)
		{
			sys_watch_place(set, i);
		}
	}
	set->names = (dd_string*)sys_files_push(arena, set->names, &set->count, &set->cap, sizeof name, &name);
	if (set->names == NULL)
	{
		return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The changes could not be reported: memory is short."));
	}
	sys_watch_place(set, set->count - 1);
	return DD_OK;
}

// The length of the folder part of a changed entry's name: up to its last separator, or 0 for the root itself.
static size_t sys_watch_folder_units(const wchar_t* name, size_t units)
{
	while (units > 0 && name[units - 1] != L'\\')
	{
		--units;
	}
	return units;
}

// Collects the folders one slot reports, and reads its next change.
static dd_status sys_watch_collect(sys_watch_slot* slot, dd_arena* arena, sys_watch_names* set, dd_error* error)
{
	DWORD bytes = 0;
	const BOOL ok = GetOverlappedResult(slot->dir, &slot->overlapped, &bytes, FALSE);
	const wchar_t* previous = NULL;
	size_t previous_units = 0;
	slot->pending = false;
	if (!ok || bytes == 0)
	{
		/* Overflow, or a failure: the root is reported, as the change cannot be described more closely. */
		if (sys_watch_known(set, slot->path))
		{
			return DD_OK;
		}
		return sys_watch_push(set, arena, dd_arena_string(arena, slot->path), error);
	}
	for (const uint8_t* at = slot->buffer;;)
	{
		const FILE_NOTIFY_INFORMATION* info = (const FILE_NOTIFY_INFORMATION*)at;
		const size_t units = info->FileNameLength / sizeof(wchar_t);
		const size_t folder_units = sys_watch_folder_units(info->FileName, units);
		// A run of changes in one folder is the common case: it is matched on the system's text, with nothing made.
		if (previous == NULL || folder_units != previous_units ||
		    memcmp(previous, info->FileName, folder_units * sizeof(wchar_t)) != 0)
		{
			const dd_arena_mark mark = dd_arena_save(arena);
			const dd_string folder = sys_watch_folder(arena, slot, info->FileName, units);
			if (arena->failed || folder.p == NULL)
			{
				return dd_fail(error, DD_NO_MEMORY,
				               dd_string_cstr("The changes could not be reported: memory is short."));
			}
			if (sys_watch_known(set, folder))
			{
				dd_arena_restore(arena, mark);
			}
			else
			{
				const dd_status status = sys_watch_push(set, arena, folder, error);
				if (status != DD_OK)
				{
					return status;
				}
			}
			previous = info->FileName;
			previous_units = folder_units;
		}
		if (info->NextEntryOffset == 0)
		{
			break;
		}
		at += info->NextEntryOffset;
	}
	return DD_OK;
}

// Adds the slot's root to the names, once.
static dd_status sys_watch_add_root(const sys_watch_slot* slot, dd_arena* arena, sys_watch_names* set, dd_error* error)
{
	if (sys_watch_known(set, slot->path))
	{
		return DD_OK;
	}
	return sys_watch_push(set, arena, dd_arena_string(arena, slot->path), error);
}

dd_status sys_watch_take(sys_watch* watch, uint32_t timeout_ms, dd_arena* scratch, dd_pack* pack, const dd_block** out,
                         dd_error* error)
{
	HANDLE events[SYS_WATCH_MAX_ROOTS];
	bool reported[SYS_WATCH_MAX_ROOTS];
	size_t waiting = 0;
	sys_watch_names set = {0};
	dd_status status = DD_OK;
	dd_arena_mark mark;
	DWORD signaled;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	memset(reported, 0, sizeof reported);
	// A root whose changes a take could not report is reported now, as an overflow is.
	for (size_t i = 0; status == DD_OK && i < watch->count; ++i)
	{
		if (watch->slots[i].lost)
		{
			reported[i] = true;
			status = sys_watch_add_root(&watch->slots[i], scratch, &set, error);
		}
	}
	for (size_t i = 0; i < watch->count; ++i)
	{
		if (watch->slots[i].pending)
		{
			events[waiting++] = watch->slots[i].event;
		}
	}
	if (status == DD_OK && waiting != 0)
	{
		signaled = WaitForMultipleObjects((DWORD)waiting, events, FALSE,
		                                  set.count != 0                    ? 0
		                                  : timeout_ms == SYS_WAIT_INFINITE ? INFINITE
		                                                                    : timeout_ms);
		if (signaled == WAIT_FAILED)
		{
			status = sys_files_win_fail(error, GetLastError());
		}
		else
		{
			for (size_t i = 0; i < watch->count; ++i)
			{
				sys_watch_slot* slot = &watch->slots[i];
				if (!slot->pending || WaitForSingleObject(slot->event, 0) != WAIT_OBJECT_0)
				{
					continue;
				}
				reported[i] = true;
				if (status == DD_OK)
				{
					status = sys_watch_collect(slot, scratch, &set, error);
				}
				else
				{
					// Already failed (e.g. OOM): consume the completed read so the slot can still be re-armed and marked lost.
					DWORD ignored = 0;
					(void)GetOverlappedResult(slot->dir, &slot->overlapped, &ignored, FALSE);
					slot->pending = false;
				}
				// Always re-arm the read even on OOM so the folder does not stop reporting future changes.
				if (!sys_watch_issue(slot) && status == DD_OK)
				{
					// The system refused the next read: the root is reported once more, and no longer watched.
					status = sys_watch_add_root(slot, scratch, &set, error);
				}
			}
		}
	}
	if (status == DD_OK)
	{
		const dd_view_string changed = {set.names, set.count};
		status = sys_files_pack_changes(changed, pack, out, error);
	}
	for (size_t i = 0; i < watch->count; ++i)
	{
		if (reported[i])
		{
			watch->slots[i].lost = status != DD_OK;
		}
	}
	dd_arena_restore(scratch, mark);
	return status;
}

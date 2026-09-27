// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the window-less file services share inside sys - the seams each system answers in its own fenced file
// (the natives below), the arrays and path text a call builds in its scratch, and the packing of their results. The
// portable sources in this folder make no system call; every call is in a file named for the system it calls.

#ifndef SYS_FILES_INTERNAL_H
#define SYS_FILES_INTERNAL_H

#include "../sys_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// ---- Paths and arrays ----------------------------------------------------------------------------------------------

// Whether text has a NUL byte, which no system call may be given.
bool sys_files_has_nul(dd_string text);

// A path given to a system call: not empty and with no NUL byte. Writes the words of a refusal to error, which may be null.
dd_status sys_files_check_path(dd_string path, dd_error* error);

// Appends one element of size bytes to an array of *count elements with *cap of room, in arena, growing it. Returns the
// array, which may have moved, or null when memory is refused.
void* sys_files_push(dd_arena* arena, void* items, size_t* count, size_t* cap, size_t size, const void* item);

// Joins two names with '/', NUL-terminated in the arena; empty, with the arena failed, when it is refused.
dd_string sys_files_join(dd_arena* arena, dd_string folder, dd_string name);

// The refusal of a walk's scratch: DD_NO_MEMORY, with words.
static inline dd_status sys_files_no_memory(dd_error* error)
{
	return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The call's scratch was refused."));
}

// ---- Natives: each system implements these in its own fenced files -------------------------------------------------

// One entry of a folder as the system gives it. name is in the arena the listing is built in. The flags are
// sys_state_flag bits; identity is valid only with SYS_STATE_IDENTITY, which a system without one leaves clear.
typedef struct sys_native_entry
{
	dd_string name;
	uint64_t size;
	int64_t created;
	int64_t modified;
	uint64_t volume;
	uint64_t index;
	uint32_t flags;
} sys_native_entry;

typedef struct sys_native_entries
{
	sys_native_entry* p; // in the arena it was listed into, which its caller may compact in place
	size_t len;
} sys_native_entries;

// The state of the entry at path, as sys_path_state_get reports it. Allocates nothing.
dd_status sys_native_state(dd_string path, sys_path_state* out, dd_error* error);
// The entries of folder, excluding "." and "..", hidden ones included and flagged. A missing folder answers DD_NOT_FOUND
// and a path that is not a folder DD_NOT_DIRECTORY. Writes *out; the array lives in arena.
dd_status sys_native_list(dd_string folder, dd_arena* arena, sys_native_entries* out, dd_error* error);
// Whether name may name a file on this system (sys_name_is_valid).
bool sys_native_name_valid(dd_string name);
// Gives the open file to the permission bits of the open file from, where the system keeps them with the file. Best
// effort: a file system that keeps none refuses.
void sys_native_copy_mode(const sys_file* from, const sys_file* to);
// The canonical form of path, written NUL-terminated into storage.
dd_status sys_native_canonical(dd_string path, dd_slice_u8 storage, dd_string* out, dd_error* error);

// The Trash: its name, whether a path may go there, and moving one item there (trash.h), working in scratch.
dd_string sys_native_trash_name(void);
bool sys_native_trash_can(dd_string path, dd_arena* scratch);
dd_status sys_native_trash_move(dd_string path, dd_arena* scratch, dd_error* error);

// Drives: one per drive or mounted volume, with its strings in the arena.
typedef struct sys_native_drive
{
	uint64_t used;
	uint64_t available;
	uint64_t capacity;
	uint32_t type;
	dd_string name;
	dd_string vol_name;
	dd_string file_system;
} sys_native_drive;

typedef struct sys_native_drives
{
	const sys_native_drive* p;
	size_t len;
} sys_native_drives;

dd_status sys_native_drive_list(dd_arena* arena, sys_native_drives* out, dd_error* error);
dd_status sys_native_storage(dd_string path, dd_arena* scratch, sys_storage* out, dd_error* error);

// A known folder's path, NUL-terminated in storage; empty where the system has none. DD_TOO_SMALL, with nothing
// written, when storage cannot hold it.
dd_status sys_native_known(sys_known_folder folder, dd_slice_u8 storage, dd_string* out, dd_error* error);

// A file's shell description: strings in the arena, empty where unknown.
typedef struct sys_native_props
{
	dd_string type_name;
	dd_string title;
	dd_string keywords;
	uint32_t rating;
} sys_native_props;

dd_status sys_native_shell(dd_string path, dd_arena* arena, sys_native_props* out, dd_error* error);

// Thumbnails. The options are validated before a native is called.
dd_status sys_native_thumbnail_file(dd_string path, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                    dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error);
dd_status sys_native_thumbnail_compound(dd_view_u8 data, const sys_thumbnail_options* options, const sys_cancel* cancel,
                                        dd_slice_u8 pixels, sys_thumbnail_info* info, dd_error* error);

// Packs the names of changed folders into one block (watch.c), and the entries of a listing (listing.c), through pack.
// The names are copied into the block.
dd_status sys_files_pack_changes(dd_view_string names, dd_pack* pack, const dd_block** out, dd_error* error);
dd_status sys_files_pack_listing(sys_native_entries entries, dd_pack* pack, const dd_block** out, dd_error* error);

#endif

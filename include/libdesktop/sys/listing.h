// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what a folder holds beyond path.h's listing - the state of a path, its identity and its flags (read-only,
// hidden, offline, link), a folder's entries with that state, the files of a tree matched by a wildcard, a folder's
// size, the rules for a file name, and the canonical form of a path. Paths are UTF-8. A path's state allocates nothing;
// a listing kept whole is packed (dd_pack), its names UTF-8 in the listing's block, and its walks take the caller's
// scratch.

#ifndef LIBDESKTOP_SYS_LISTING_H
#define LIBDESKTOP_SYS_LISTING_H

#include "libdesktop/base.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Whether a path names anything: unknown until a query has looked, found, or confirmed missing. Zero is unknown, so a
// zeroed state says nothing.
typedef enum sys_presence
{
	SYS_PRESENCE_UNKNOWN,
	SYS_PRESENCE_NOT_FOUND,
	SYS_PRESENCE_FOUND,
} sys_presence;

// The flags of a path's state and of a listed entry, combined with |. A link is reported as itself, never as what it
// reaches: its flags are its own, and its size and times are the link's where the system reports them so.
typedef enum sys_state_flag
{
	SYS_STATE_DIRECTORY = 1u << 0,
	SYS_STATE_LINK = 1u << 1,
	SYS_STATE_READ_ONLY = 1u << 2,
	SYS_STATE_HIDDEN = 1u << 3,
	// The content is not on this device: a cloud placeholder, or a file recalled when it is opened.
	SYS_STATE_OFFLINE = 1u << 4,
	// volume and index hold the entry's identity, which is the same for every name of one file.
	SYS_STATE_IDENTITY = 1u << 5,
	// A folder a listing may descend into: a folder that is not a link.
	SYS_STATE_CAN_RECURSE = 1u << 6,
} sys_state_flag;

// What a path is, as its system reports it. Zeroed is unknown; times are sys's time unit, SYS_TIME_UNSET where the file
// system keeps none.
typedef struct sys_path_state
{
	sys_presence presence;
	uint32_t flags; // sys_state_flag
	uint64_t size;  // bytes; 0 for a folder
	int64_t created;
	int64_t modified;
	uint64_t volume; // with SYS_STATE_IDENTITY: the volume and the file's index on it
	uint64_t index;
} sys_path_state;

// Describes the entry at path. A missing path answers DD_OK with SYS_PRESENCE_NOT_FOUND; a failure the system will not
// explain, such as a permission refusal on the path itself, answers its status with presence unknown. Writes out.
dd_status sys_path_state_get(dd_string path, sys_path_state* out, dd_error* error);

// One entry of a listing as it is packed: its name in the listing's block, and its state. Records hold only fixed-width
// integers and refs, so a listing is position-independent.
typedef struct sys_entry
{
	uint64_t size;
	int64_t created;
	int64_t modified;
	uint64_t volume;
	uint64_t index;
	dd_ref name;
	uint32_t flags; // sys_state_flag
	uint32_t zero;  // reserved: zero
} sys_entry;

// The magic and layout version of a listing's block, for dd_block_check of one read back from a cache.
enum
{
	SYS_LISTING_MAGIC = 0x5359454e, // "SYEN"
	SYS_LISTING_VERSION = 1
};

// The entries of a listing from sys_listing_list or sys_listing_select, and their number in *count; null, with *count 0,
// for a block that is not a listing. The records and the names live as long as the block.
const sys_entry* sys_listing_entries(const dd_block* listing, size_t* count);
// An entry's name, relative to the listed folder. A selection's names carry their parent folders, joined with '/'.
dd_string sys_listing_name(const dd_block* listing, const sys_entry* entry);

// Lists the entries of folder with their state, excluding "." and "..". Hidden entries are left out unless show_hidden:
// on Windows an entry with the hidden attribute, on POSIX a name that begins with a dot. A missing folder answers
// DD_NOT_FOUND and a path that is not a folder DD_NOT_DIRECTORY. The draft is built in scratch, which is given back
// before the call returns. The block goes where pack says: into its buffer, or from its allocator, to be freed with
// dd_block_free; a buffer too small with no allocator answers DD_TOO_SMALL with pack->needed set. Writes *out.
dd_status sys_listing_list(dd_string folder, bool show_hidden, dd_arena* scratch, dd_pack* pack, const dd_block** out,
                           dd_error* error);

// Lists the files in folder whose names match wildcard - '*' for any run of characters and '?' for one, case-insensitive
// for ASCII - and, when recursive, the files of its subfolders that match, each named by its path from folder. Links are
// not followed into folders. Folders are never listed here. A cancel stops the walk: the call answers DD_CANCELLED with
// nothing written. The walk is in scratch, and the block goes where pack says, as sys_listing_list's does.
dd_status sys_listing_select(dd_string folder, dd_string wildcard, bool recursive, bool show_hidden,
                             const sys_cancel* cancel, dd_arena* scratch, dd_pack* pack, const dd_block** out,
                             dd_error* error);

// The files and bytes under a folder, recursively, excluding hidden entries unless show_hidden and skipping links and
// reparse folders. With a cancel that is requested, the counts are partial and cancelled is set.
typedef struct sys_summary
{
	uint64_t files;
	uint64_t bytes;
	bool cancelled;
} sys_summary;

// Counts the folder's files and bytes into *out, walking in scratch, which is given back before the call returns.
dd_status sys_folder_summary(dd_string folder, bool show_hidden, const sys_cancel* cancel, dd_arena* scratch,
                             sys_summary* out, dd_error* error);

// Whether name may name a file in a folder: not empty, not "." or "..", with no '/' or NUL. On Windows also none of the
// characters <>:"|?* or a control character, no trailing dot or space, and not a device name (CON, NUL, COM1 and so on,
// with or without an extension).
bool sys_name_is_valid(dd_string name);

// The canonical form of path: absolute, with links and '.' and '..' resolved, written NUL-terminated into storage, and
// *out set to it. A path that does not exist answers DD_NOT_FOUND. A storage too small answers DD_TOO_SMALL.
dd_status sys_path_canonical(dd_string path, dd_slice_u8 storage, dd_string* out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif

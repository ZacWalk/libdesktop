// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: drives, mounted volumes and storage - the drives a machine has with their sizes, and what a path's volume is:
// remote, removable, or one whose media has no seek cost. Free space on a path's volume is path.h's sys_volume_space.

#ifndef LIBDESKTOP_SYS_VOLUME_H
#define LIBDESKTOP_SYS_VOLUME_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum sys_drive_type
{
	SYS_DRIVE_UNKNOWN,
	SYS_DRIVE_REMOVABLE,
	SYS_DRIVE_FIXED,
	SYS_DRIVE_REMOTE,
	SYS_DRIVE_CDROM,
	SYS_DRIVE_DEVICE,
} sys_drive_type;

// One drive or mounted volume. Records hold only fixed-width integers and refs, as a packed block requires. used is
// capacity less what the volume has free in total; available is what the caller may use, which a quota can make less than
// the free bytes. A probe that fails leaves its fields zero and its text empty.
typedef struct sys_drive
{
	uint64_t used;
	uint64_t available;
	uint64_t capacity;
	uint32_t type; // sys_drive_type
	uint32_t zero; // reserved: zero
	dd_ref name;   // the drive letter with its colon and separator on Windows, the mount point elsewhere
	dd_ref vol_name;
	dd_ref file_system;
} sys_drive;

// The magic and layout version of the drives' block, for dd_block_check of one read back from a cache.
enum
{
	SYS_DRIVES_MAGIC = 0x53594452, // "SYDR"
	SYS_DRIVES_VERSION = 1
};

// The drives, as one packed block. On Windows every drive letter in use is listed, media or not; on Linux and macOS the
// local, removable, network and optical mounts an ordinary user sees, with the mounts the system keeps for itself left
// out. The draft is built in scratch, which is given back before the call returns. The block goes where pack says: into
// its buffer, or from its allocator, to be freed with dd_block_free; a buffer too small with no allocator answers
// DD_TOO_SMALL with pack->needed set. Writes *out.
dd_status sys_drives_scan(dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error);

// The drives of a block from sys_drives_scan, and their number in *count; null, with *count 0, for a block that is not
// one. A drive's names are dd_block_string of its refs.
const sys_drive* sys_drives_entries(const dd_block* drives, size_t* count);

// What a path's volume is. Zeroed is a local fixed volume that is not known to have no seek cost.
typedef struct sys_storage
{
	sys_drive_type type;
	// A volume on another machine: a network share, a remote mount, or a drive on a UNC path.
	bool network;
	// Media that can be removed: a floppy, a card, a USB drive.
	bool removable;
	// A local volume whose device reports no mechanical seek cost, such as a solid-state drive. Remote and unreported
	// volumes answer false, so a caller that reads in parallel for a seek-free volume alone waits for a local one.
	bool seek_free;
} sys_storage;

// Describes the volume that holds path, which must exist. Writes *out. A path that does not exist answers DD_NOT_FOUND.
// Where the system's mount table must be read - Linux - it is read into scratch, which is given back before the call
// returns.
dd_status sys_storage_of(dd_string path, dd_arena* scratch, sys_storage* out, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif

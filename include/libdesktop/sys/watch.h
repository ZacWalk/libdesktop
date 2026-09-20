// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a watch on folders, reported as the folders that changed. Nothing is called back: the caller asks, with a
// timeout, and gets the folders that changed since it last asked, each once. A change is reported against the folder
// that holds it, not the file, and a change the system could not describe (an overflow) reports the watched root.

#ifndef LIBDESKTOP_SYS_WATCH_H
#define LIBDESKTOP_SYS_WATCH_H

#include "libdesktop/base.h"
#include "libdesktop/sys/sync.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// A folder to watch: its path, and whether its subfolders are watched too (as links are not followed into them).
typedef struct sys_watch_root
{
	dd_string path;
	bool subfolders;
} sys_watch_root;

typedef struct sys_watch_roots
{
	const sys_watch_root* p;
	size_t len;
} sys_watch_roots;

// A watch: an instance made by sys_watch_open from the caller's allocator, which it keeps for what it must grow - the
// folders it learns of beneath a root - and freed by sys_watch_close with the same allocator. Opaque.
typedef struct sys_watch sys_watch;

// Starts watching every root. The roots are read during the call and not kept; alloc must outlive the watch. A root that
// is not a folder answers DD_NOT_DIRECTORY, a missing one DD_NOT_FOUND, and no root is watched then. Writes *out.
dd_status sys_watch_open(sys_watch_roots roots, const dd_allocator* alloc, sys_watch** out, dd_error* error);

// Stops the watch and frees all it took from alloc, the allocator it was opened with. Null is ignored.
void sys_watch_close(sys_watch* watch, const dd_allocator* alloc);

// The magic and layout version of the changes' block, for dd_block_check of one read back from a cache.
enum
{
	SYS_CHANGES_MAGIC = 0x53594348, // "SYCH"
	SYS_CHANGES_VERSION = 1
};

// Waits up to timeout_ms for changes (zero does not wait; SYS_WAIT_INFINITE waits until one comes), then answers the
// folders that changed since the last take, each once, as one packed block. An empty answer is a timeout. The folder
// names are full paths in the form the root was given. The draft is built in scratch, which is given back before the
// call returns. The block goes where pack says: into its buffer, or from its allocator, to be freed with dd_block_free;
// a buffer too small with no allocator answers DD_TOO_SMALL with pack->needed set, and each root whose changes the
// failed take held (on macOS, every root) is reported as changed at the next one, as an overflow is. Writes *out.
dd_status sys_watch_take(sys_watch* watch, uint32_t timeout_ms, dd_arena* scratch, dd_pack* pack, const dd_block** out,
                         dd_error* error);

// The folders of a block from sys_watch_take: a ref for each, in the order they changed, and their number in *count;
// null, with *count 0, for a block that is not one. A name is dd_block_string(changes, ref).
const dd_ref* sys_watch_changed(const dd_block* changes, size_t* count);

#ifdef __cplusplus
}
#endif

#endif

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Linux's mount table, read from /proc/self/mountinfo, for everything the window-less services ask of a path
// on Linux - the drives, the storage behind a path and the Trash - with the one answer to which mounts are networks,
// Windows drives under WSL, or memory, so that those questions cannot disagree. Internal to sys's Linux backend.

#ifndef SYS_LINUX_MOUNT_TABLE_H
#define SYS_LINUX_MOUNT_TABLE_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// One line of /proc/self/mountinfo. The strings live in the arena the table was read into.
typedef struct sys_mount
{
	uint32_t major;
	uint32_t minor;
	// Where the mount starts within its file system: a device and root mounted twice are one place seen twice.
	dd_string root;
	dd_string mount_point;
	dd_string fs_type;
	dd_string source;
	// The mount's options, then its file system's super options, joined with a comma: WSL marks a Windows drive in the
	// second.
	dd_string options;
} sys_mount;

typedef struct sys_mounts
{
	const sys_mount* p;
	size_t len;
} sys_mounts;

// Reads and parses the mount table into arena. Nothing is kept of the text once the call returns.
dd_status sys_mounts_read(dd_arena* arena, sys_mounts* out, dd_error* error);

// Parses a mountinfo text the way sys_mounts_read parses the file, for tests. The table lives in arena.
dd_status sys_mounts_parse(dd_string text, dd_arena* arena, sys_mounts* out);

// The mount a path is on: the one whose mount point is the longest prefix of it by whole components. Of two at one
// point, the later covers the earlier. Null when none matches.
const sys_mount* sys_mounts_find(sys_mounts mounts, dd_string path);

// Whether path is the directory or lies below it, by whole components: /mnt/cc is not within /mnt/c.
bool sys_path_within(dd_string path, dd_string directory);

// The path made absolute and normal by its text alone, so a symbolic link in it is not followed. Writes out into arena,
// empty for no path. False when the working folder cannot be read for a relative path.
bool sys_path_lexical(dd_string path, dd_arena* arena, dd_string* out);

// What a mount is. A network mount may wait on a server; a Windows drive is a WSL mount of a Windows volume; memory
// is a file system of the kernel or of RAM, which nothing outlasts a boot on.
bool sys_mount_is_network(const sys_mount* mount);
bool sys_mount_is_windows_drive(const sys_mount* mount);
bool sys_mount_is_virtual(const sys_mount* mount);

// Whether a path is on a mount that may wait on a network, from its text and the table alone: nothing is asked of it.
// The path is made absolute in scratch, which is given back before the call returns.
bool sys_mounts_network_path(sys_mounts mounts, dd_string path, dd_arena* scratch);

#ifdef __cplusplus
}
#endif

#endif

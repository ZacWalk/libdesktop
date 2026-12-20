// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Linux's drives and storage: the root, a separate home, what the desktop mounts for the user as media, and
// what is mounted by hand or by WSL one level below /mnt - taken from the mount table, with the size of each local one
// from statvfs. A path's storage is the mount it is on, and whether that seeks for free is the block device's
// "rotational" flag in /sys.

#define _GNU_SOURCE 1

#include "sys_posix.h"

#include "../files/files_internal.h"
#include "files_linux.h"
#include "mount_table.h"

#include <inttypes.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

// The file systems whose sizes are asked: a local disk, or a host's share of one. A FUSE file system is served by a
// program that may have hung, so only the block-backed one is asked.
static const char* const sys_volume_local_types[] = {
	"ext2",    "ext3",  "ext4",     "xfs",    "btrfs",    "f2fs",     "vfat",  "msdos",    "exfat",
	"ntfs",    "ntfs3", "fuseblk",  "zfs",    "jfs",      "reiserfs", "hfs",   "hfsplus",  "apfs",
	"iso9660", "udf",   "bcachefs", "nilfs2", "ecryptfs", "9p",       "drvfs", "virtiofs",
};

// Storage that is still the system's own or holds no user files, wherever it is mounted, beside the virtual ones.
static const char* const sys_volume_excluded_types[] = {
	"autofs", "overlay",     "overlayfs",       "aufs",          "squashfs",
	"erofs",  "fuse.portal", "fuse.gvfsd-fuse", "fuse.snapfuse", "fuse.lxcfs",
};

typedef enum sys_volume_place
{
	SYS_VOLUME_PLACE_NONE,
	SYS_VOLUME_PLACE_ROOT,
	SYS_VOLUME_PLACE_HOME,
	SYS_VOLUME_PLACE_MEDIA,
	SYS_VOLUME_PLACE_MOUNTED,
} sys_volume_place;

// A mount that is a drive, with its place and the index of its mount in the table.
typedef struct sys_volume_candidate
{
	sys_volume_place place;
	size_t mount;
	sys_native_drive drive;
} sys_volume_candidate;

static bool sys_volume_listed(dd_string text, const char* const* names, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		const size_t n = strlen(names[i]);
		if (text.len == n && memcmp(text.p, names[i], n) == 0)
		{
			return true;
		}
	}
	return false;
}

// The name one level below folder, as path has it; empty when path is not in folder, is folder itself, or is deeper.
static dd_string sys_volume_child(dd_string path, const char* folder)
{
	const size_t n = strlen(folder);
	dd_string name = ld_string_make(NULL, 0);
	if (path.len <= n + 1 || memcmp(path.p, folder, n) != 0 || path.p[n] != '/')
	{
		return name;
	}
	name = ld_string_make(path.p + n + 1, path.len - n - 1);
	return memchr(name.p, '/', name.len) == NULL ? name : ld_string_make(NULL, 0);
}

// Whether path is one level below folder/<user>, the folder a desktop names a user's media after.
static bool sys_volume_user_child(dd_string path, const char* folder, dd_string user)
{
	// A login name is short, and the folders are /media and /run/media: a name longer than this is no user's folder.
	char prefix[512];
	const int n = snprintf(prefix, sizeof prefix, "%s/%.*s", folder, (int)user.len, (const char*)user.p);
	if (n < 0 || (size_t)n >= sizeof prefix)
	{
		return false;
	}
	return sys_volume_child(path, prefix).len != 0;
}

// The place a mount point is in, as a person thinks of a drive: the root, a separate home, the media the desktop mounts
// for the user, and what is mounted by hand or by WSL one level below /mnt.
static sys_volume_place sys_volume_place_of(dd_string mount_point, dd_string user)
{
	if (mount_point.len == 1 && mount_point.p[0] == '/')
	{
		return SYS_VOLUME_PLACE_ROOT;
	}
	if (mount_point.len == 5 && memcmp(mount_point.p, "/home", 5) == 0)
	{
		return SYS_VOLUME_PLACE_HOME;
	}
	if (user.len != 0 && dd_string_eq(sys_volume_child(mount_point, "/home"), user))
	{
		return SYS_VOLUME_PLACE_HOME;
	}
	if (sys_volume_child(mount_point, "/mnt").len != 0)
	{
		return SYS_VOLUME_PLACE_MOUNTED;
	}
	if (sys_volume_child(mount_point, "/media").len != 0)
	{
		return SYS_VOLUME_PLACE_MEDIA;
	}
	if (user.len != 0 &&
	    (sys_volume_user_child(mount_point, "/media", user) || sys_volume_user_child(mount_point, "/run/media", user)))
	{
		return SYS_VOLUME_PLACE_MEDIA;
	}
	return SYS_VOLUME_PLACE_NONE;
}

// A drive's type: remote when its mount is a network's, an optical disc, removable in a media folder, else fixed.
static sys_drive_type sys_volume_type_of(const sys_mount* mount, sys_volume_place place)
{
	if (sys_mount_is_network(mount))
	{
		return SYS_DRIVE_REMOTE;
	}
	if (sys_volume_listed(mount->fs_type, (const char* const[]){"iso9660", "udf"}, 2))
	{
		return SYS_DRIVE_CDROM;
	}
	return place == SYS_VOLUME_PLACE_MEDIA ? SYS_DRIVE_REMOVABLE : SYS_DRIVE_FIXED;
}

// The login name: $USER, else $LOGNAME, else the account database's name for the effective user; empty when none.
static dd_string sys_volume_login(dd_arena* arena)
{
	const char* value = getenv("USER");
	char buffer[1024];
	struct passwd entry;
	struct passwd* found = NULL;
	if (value == NULL || value[0] == 0)
	{
		value = getenv("LOGNAME");
	}
	if (value != NULL && value[0] != 0)
	{
		return dd_arena_string(arena, dd_string_cstr(value));
	}
	if (getpwuid_r(geteuid(), &entry, buffer, sizeof buffer, &found) == 0 && found != NULL && found->pw_name != NULL)
	{
		return dd_arena_string(arena, dd_string_cstr(found->pw_name));
	}
	return ld_string_make(NULL, 0);
}

// The sizes of a local drive from statvfs: what the caller may use is the free space, and the rest of the total is used.
static void sys_volume_size(sys_native_drive* drive)
{
	char path[SYS_POSIX_MAX_PATH];
	struct statvfs fs;
	uint64_t unit, blocks, unused;
	if (drive->name.len >= sizeof path)
	{
		return;
	}
	memcpy(path, drive->name.p, drive->name.len);
	path[drive->name.len] = 0;
	if (statvfs(path, &fs) != 0 || fs.f_blocks == 0)
	{
		return;
	}
	unit = (uint64_t)(fs.f_frsize != 0 ? fs.f_frsize : fs.f_bsize);
	blocks = (uint64_t)fs.f_blocks;
	unused = (uint64_t)fs.f_bfree < blocks ? (uint64_t)fs.f_bfree : blocks;
	drive->capacity = blocks * unit;
	drive->available = (uint64_t)fs.f_bavail * unit;
	drive->used = (blocks - unused) * unit;
}

static bool sys_volume_reads_size(const sys_native_drive* drive)
{
	return drive->type != SYS_DRIVE_REMOTE &&
	       sys_volume_listed(drive->file_system, sys_volume_local_types,
	                         sizeof sys_volume_local_types / sizeof sys_volume_local_types[0]);
}

static int sys_volume_rank(sys_volume_place place)
{
	return place == SYS_VOLUME_PLACE_ROOT ? 0 : place == SYS_VOLUME_PLACE_HOME ? 1 : 2;
}

// Whether a's name sorts before b's, by bytes.
static bool sys_volume_name_before(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int c = n == 0 ? 0 : memcmp(a.p, b.p, n);
	return c != 0 ? c < 0 : a.len < b.len;
}

// The drives in the order a person reads them: the root, then home, then the rest by name.
static bool sys_volume_before(const sys_volume_candidate* a, const sys_volume_candidate* b)
{
	const int ra = sys_volume_rank(a->place), rb = sys_volume_rank(b->place);
	if (ra != rb)
	{
		return ra < rb;
	}
	return sys_volume_name_before(a->drive.name, b->drive.name);
}

// Whether a mount is one that is not listed: the kernel's, the automounts and the system's own.
static bool sys_volume_excluded(const sys_mount* mount)
{
	return sys_mount_is_virtual(mount) ||
	       sys_volume_listed(mount->fs_type, sys_volume_excluded_types,
	                         sizeof sys_volume_excluded_types / sizeof sys_volume_excluded_types[0]);
}

dd_status sys_native_drive_list(dd_arena* arena, sys_native_drives* out, dd_error* error)
{
	sys_mounts mounts = {NULL, 0};
	dd_string user;
	sys_volume_candidate* found = NULL;
	size_t n = 0, cap = 0;
	size_t* seen = NULL;
	size_t seen_count = 0, seen_cap = 0;
	sys_native_drive* list = NULL;
	size_t list_count = 0, list_cap = 0;
	dd_status status;
	out->p = NULL;
	out->len = 0;
	status = sys_mounts_read(arena, &mounts, error);
	if (status != DD_OK)
	{
		return status;
	}
	user = sys_volume_login(arena);
	for (size_t i = 0; status == DD_OK && i < mounts.len; ++i)
	{
		const sys_mount* mount = &mounts.p[i];
		sys_volume_candidate candidate;
		bool duplicate = false;
		if (sys_volume_excluded(mount))
		{
			continue;
		}
		candidate.place = sys_volume_place_of(mount->mount_point, user);
		if (candidate.place == SYS_VOLUME_PLACE_NONE)
		{
			continue;
		}
		/* A later mount at the same place covers an earlier one, which is the one a path there reaches. */
		if (sys_mounts_find(mounts, mount->mount_point) != mount)
		{
			continue;
		}
		/* The same part of the same file system mounted twice is one drive. */
		for (size_t j = 0; j < seen_count && !duplicate; ++j)
		{
			const sys_mount* other = &mounts.p[seen[j]];
			duplicate = other->major == mount->major && other->minor == mount->minor &&
			            dd_string_eq(other->root, mount->root);
		}
		if (duplicate)
		{
			continue;
		}
		seen = (size_t*)sys_files_push(arena, seen, &seen_count, &seen_cap, sizeof i, &i);
		if (seen == NULL)
		{
			status = DD_NO_MEMORY;
		}
		candidate.mount = i;
		candidate.drive.used = 0;
		candidate.drive.available = 0;
		candidate.drive.capacity = 0;
		candidate.drive.type = (uint32_t)sys_volume_type_of(mount, candidate.place);
		candidate.drive.name = dd_arena_string(arena, mount->mount_point);
		candidate.drive.file_system = dd_arena_string(arena, mount->fs_type);
		candidate.drive.vol_name = ld_string_make(NULL, 0);
		/* The desktop names a medium's folder after its label, which is the last component of its mount point. */
		if (candidate.place == SYS_VOLUME_PLACE_MEDIA)
		{
			size_t at = mount->mount_point.len;
			while (at > 0 && mount->mount_point.p[at - 1] != '/')
			{
				--at;
			}
			candidate.drive.vol_name = dd_arena_string(arena, ld_string_make(mount->mount_point.p + at,
			                                                                 mount->mount_point.len - at));
		}
		if (arena->failed)
		{
			status = DD_NO_MEMORY;
			break;
		}
		found = (sys_volume_candidate*)sys_files_push(arena, found, &n, &cap, sizeof candidate, &candidate);
		if (found == NULL)
		{
			status = DD_NO_MEMORY;
		}
	}
	/* An insertion sort: a machine has a handful of drives. */
	for (size_t i = 1; status == DD_OK && i < n; ++i)
	{
		for (size_t j = i; j > 0 && sys_volume_before(&found[j], &found[j - 1]); --j)
		{
			const sys_volume_candidate swap = found[j];
			found[j] = found[j - 1];
			found[j - 1] = swap;
		}
	}
	for (size_t i = 0; status == DD_OK && i < n; ++i)
	{
		if (sys_volume_reads_size(&found[i].drive))
		{
			sys_volume_size(&found[i].drive);
		}
		list = (sys_native_drive*)sys_files_push(arena, list, &list_count, &list_cap, sizeof found[i].drive,
		                                         &found[i].drive);
		if (list == NULL)
		{
			status = DD_NO_MEMORY;
		}
	}
	if (status != DD_OK)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The drives could not be listed: memory is short."));
		return status;
	}
	out->p = list;
	out->len = list_count;
	return DD_OK;
}

// The device's folder in /sys and a file in it, which seek_free reads, from scratch.
typedef struct sys_volume_device_paths
{
	char device[SYS_POSIX_MAX_PATH];
	char file[SYS_POSIX_MAX_PATH];
} sys_volume_device_paths;

// Whether the device of a block-device number reports no seek cost: its "rotational" flag reads zero. A partition has
// none of its own, so its disk is asked. The paths are made in scratch.
static bool sys_volume_seek_free(uint32_t major, uint32_t minor, dd_arena* scratch)
{
	sys_volume_device_paths* paths = (sys_volume_device_paths*)dd_arena_alloc_uninit(scratch,
	                                                                                 sizeof(sys_volume_device_paths),
	                                                                                 1);
	char link[64];
	char value[16];
	ssize_t got;
	int fd;
	int n;
	size_t at = 0;
	if (paths == NULL)
	{
		return false;
	}
	n = snprintf(link, sizeof link, "/sys/dev/block/%" PRIu32 ":%" PRIu32, major, minor);
	if (n < 0 || (size_t)n >= sizeof link || realpath(link, paths->device) == NULL)
	{
		return false;
	}
	n = snprintf(paths->file, sizeof paths->file, "%s/partition", paths->device);
	if (n >= 0 && (size_t)n < sizeof paths->file && access(paths->file, F_OK) == 0)
	{
		char* slash = strrchr(paths->device, '/');
		if (slash == NULL || slash == paths->device)
		{
			return false;
		}
		*slash = 0;
	}
	n = snprintf(paths->file, sizeof paths->file, "%s/queue/rotational", paths->device);
	if (n < 0 || (size_t)n >= sizeof paths->file)
	{
		return false;
	}
	fd = open(paths->file, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
	{
		return false;
	}
	got = read(fd, value, sizeof value - 1);
	close(fd);
	if (got <= 0)
	{
		return false;
	}
	value[got] = 0;
	while (at < (size_t)got && (value[at] == ' ' || value[at] == '\t' || value[at] == '\n'))
	{
		++at;
	}
	return at < (size_t)got && value[at] == '0' &&
	       (at + 1 >= (size_t)got || value[at + 1] < '0' || value[at + 1] > '9');
}

void sys_storage_on(sys_mounts mounts, dd_string path, dev_t device, dd_arena* scratch, sys_storage* out)
{
	dd_arena_mark mark;
	dd_string absolute = {NULL, 0};
	dd_string user;
	const sys_mount* mount = NULL;
	memset(out, 0, sizeof *out);
	if (scratch == NULL)
	{
		return;
	}
	mark = dd_arena_save(scratch);
	if (sys_path_lexical(path, scratch, &absolute))
	{
		mount = sys_mounts_find(mounts, absolute);
	}
	if (mount != NULL)
	{
		user = sys_volume_login(scratch);
		out->type = sys_volume_type_of(mount, sys_volume_place_of(mount->mount_point, user));
		out->network = sys_mount_is_network(mount);
		out->removable = out->type == SYS_DRIVE_REMOVABLE;
	}
	if (!out->network && out->type != SYS_DRIVE_REMOTE)
	{
		out->seek_free = sys_volume_seek_free((uint32_t)major(device), (uint32_t)minor(device), scratch);
	}
	dd_arena_restore(scratch, mark);
}

dd_status sys_native_storage(dd_string path, dd_arena* scratch, sys_storage* out, dd_error* error)
{
	sys_posix_path buf;
	struct stat st;
	dd_arena_mark mark;
	sys_mounts mounts = {NULL, 0};
	dd_status status;
	memset(out, 0, sizeof *out);
	status = sys_posix_path_make(path, &buf, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (stat(buf.text, &st) != 0)
	{
		(void)dd_fail(error, DD_NOT_FOUND, dd_string_cstr("The path is not there."));
		return DD_NOT_FOUND;
	}
	mark = dd_arena_save(scratch);
	status = sys_mounts_read(scratch, &mounts, error);
	if (status == DD_OK)
	{
		sys_storage_on(mounts, path, st.st_dev, scratch, out);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS's drives and storage: the root and the volumes under /Volumes that are browsable, from getmntinfo,
// with the sizes of each; and whether a path's volume is a network's, removable, optical, or solid-state, the last
// asked of IOKit's block storage device for the volume's BSD name. The C APIs only - CoreFoundation and IOKit - so this
// file needs no Objective-C.

#include "sys_posix.h"

#include "../files/files_internal.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <limits.h>
#include <stdbool.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>

// The file systems that are not storage a person has.
static const char* const sys_volume_excluded_types[] = {"autofs", "devfs", "nullfs", "synthfs",
                                                        "volfs",  "fdesc", "vmhgfs"};

static bool sys_volume_excluded(const char* type)
{
	for (size_t i = 0; i < sizeof sys_volume_excluded_types / sizeof sys_volume_excluded_types[0]; ++i)
	{
		if (strcmp(type, sys_volume_excluded_types[i]) == 0)
		{
			return true;
		}
	}
	return false;
}

// Whether a mount is one a person browses: the root, or a volume directly under /Volumes that is not hidden.
static bool sys_volume_browsable(const char* mount_point, uint32_t flags)
{
	const char* rest;
	if (strcmp(mount_point, "/") == 0)
	{
		return true;
	}
	if ((flags & MNT_DONTBROWSE) != 0)
	{
		return false;
	}
	if (strncmp(mount_point, "/Volumes/", 9) != 0)
	{
		return false;
	}
	rest = mount_point + 9;
	return *rest != 0 && strchr(rest, '/') == NULL;
}

static sys_drive_type sys_volume_type(const struct statfs* fs)
{
	if ((fs->f_flags & MNT_LOCAL) == 0)
	{
		return SYS_DRIVE_REMOTE;
	}
	if (strcmp(fs->f_fstypename, "cd9660") == 0 || strcmp(fs->f_fstypename, "udf") == 0)
	{
		return SYS_DRIVE_CDROM;
	}
	if ((fs->f_flags & MNT_REMOVABLE) != 0)
	{
		return SYS_DRIVE_REMOVABLE;
	}
	return SYS_DRIVE_FIXED;
}

// Whether a volume's device is a solid-state one, as IOKit's block storage device characteristics say. Its BSD name is
// the device's name without "/dev/", as the mount table gives it: disk3s1.
static bool sys_volume_solid_state(const char* bsd_name)
{
	mach_port_t port;
	CFMutableDictionaryRef matching;
	io_service_t service;
	CFTypeRef characteristics;
	bool solid = false;
	if (bsd_name == NULL || bsd_name[0] == 0)
	{
		return false;
	}
#if defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED >= 120000
	port = kIOMainPortDefault;
#else
	port = kIOMasterPortDefault;
#endif
	matching = IOBSDNameMatching(port, 0, bsd_name);
	if (matching == NULL)
	{
		return false;
	}
	service = IOServiceGetMatchingService(port, matching);
	if (service == IO_OBJECT_NULL)
	{
		return false;
	}
	characteristics = IORegistryEntrySearchCFProperty(service, kIOServicePlane,
	                                                  CFSTR(kIOPropertyDeviceCharacteristicsKey), kCFAllocatorDefault,
	                                                  kIORegistryIterateRecursively | kIORegistryIterateParents);
	IOObjectRelease(service);
	if (characteristics != NULL)
	{
		if (CFGetTypeID(characteristics) == CFDictionaryGetTypeID())
		{
			const void* medium = CFDictionaryGetValue((CFDictionaryRef)characteristics,
			                                          CFSTR(kIOPropertyMediumTypeKey));
			if (medium != NULL && CFGetTypeID(medium) == CFStringGetTypeID())
			{
				solid = CFStringCompare((CFStringRef)medium, CFSTR(kIOPropertyMediumTypeSolidStateKey), 0) ==
				        kCFCompareEqualTo;
			}
		}
		CFRelease(characteristics);
	}
	return solid;
}

// The name a volume is shown by: the root's is the system's, a volume under /Volumes is its folder's name.
static dd_string sys_volume_label(dd_arena* arena, const char* mount_point)
{
	if (strcmp(mount_point, "/") == 0)
	{
		return dd_arena_string(arena, dd_string_cstr("Macintosh HD"));
	}
	if (strncmp(mount_point, "/Volumes/", 9) == 0)
	{
		return dd_arena_string(arena, dd_string_cstr(mount_point + 9));
	}
	return ld_string_make(NULL, 0);
}

// Whether a's name sorts before b's: the root first, then by bytes.
static bool sys_volume_before(const sys_native_drive* a, const sys_native_drive* b)
{
	const bool a_root = a->name.len == 1 && a->name.p[0] == '/';
	const bool b_root = b->name.len == 1 && b->name.p[0] == '/';
	const size_t n = a->name.len < b->name.len ? a->name.len : b->name.len;
	const int c = n == 0 ? 0 : memcmp(a->name.p, b->name.p, n);
	if (a_root || b_root)
	{
		return a_root && !b_root;
	}
	return c != 0 ? c < 0 : a->name.len < b->name.len;
}

dd_status sys_native_drive_list(dd_arena* arena, sys_native_drives* out, dd_error* error)
{
	struct statfs* mounts = NULL;
	const int total = getmntinfo(&mounts, MNT_NOWAIT);
	sys_native_drive* list = NULL;
	size_t n = 0;
	size_t cap = 0;
	dd_status status = DD_OK;
	out->p = NULL;
	out->len = 0;
	if (total <= 0 || mounts == NULL)
	{
		return DD_OK;
	}
	for (int i = 0; status == DD_OK && i < total; ++i)
	{
		const struct statfs* fs = &mounts[i];
		sys_native_drive drive;
		bool duplicate = false;
		if (sys_volume_excluded(fs->f_fstypename) || !sys_volume_browsable(fs->f_mntonname, fs->f_flags))
		{
			continue;
		}
		for (size_t j = 0; j < n && !duplicate; ++j)
		{
			duplicate = dd_string_eq(list[j].name, dd_string_cstr(fs->f_mntonname));
		}
		if (duplicate)
		{
			continue;
		}
		memset(&drive, 0, sizeof drive);
		drive.type = (uint32_t)sys_volume_type(fs);
		drive.name = dd_arena_string(arena, dd_string_cstr(fs->f_mntonname));
		drive.file_system = dd_arena_string(arena, dd_string_cstr(fs->f_fstypename));
		drive.vol_name = sys_volume_label(arena, fs->f_mntonname);
		if (arena->failed)
		{
			status = DD_NO_MEMORY;
			break;
		}
		if (drive.type != SYS_DRIVE_REMOTE && fs->f_blocks > 0)
		{
			const uint64_t unit = (uint64_t)fs->f_bsize;
			const uint64_t blocks = (uint64_t)fs->f_blocks;
			const uint64_t free_blocks = (uint64_t)fs->f_bfree < blocks ? (uint64_t)fs->f_bfree : blocks;
			drive.capacity = blocks * unit;
			drive.available = (uint64_t)fs->f_bavail * unit;
			drive.used = (blocks - free_blocks) * unit;
		}
		list = (sys_native_drive*)sys_files_push(arena, list, &n, &cap, sizeof drive, &drive);
		if (list == NULL)
		{
			status = DD_NO_MEMORY;
		}
	}
	// An insertion sort: a machine has a handful of volumes.
	for (size_t i = 1; status == DD_OK && i < n; ++i)
	{
		for (size_t j = i; j > 0 && sys_volume_before(&list[j], &list[j - 1]); --j)
		{
			const sys_native_drive swap = list[j];
			list[j] = list[j - 1];
			list[j - 1] = swap;
		}
	}
	if (status != DD_OK)
	{
		(void)dd_fail(error, DD_NO_MEMORY, dd_string_cstr("The drives could not be listed: memory is short."));
		return status;
	}
	out->p = list;
	out->len = n;
	return DD_OK;
}

dd_status sys_native_storage(dd_string path, dd_arena* scratch, sys_storage* out, dd_error* error)
{
	sys_posix_path buf;
	struct stat st;
	struct statfs fs;
	dd_status status;
	(void)scratch;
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
	if (statfs(buf.text, &fs) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	out->type = sys_volume_type(&fs);
	out->network = out->type == SYS_DRIVE_REMOTE;
	out->removable = out->type == SYS_DRIVE_REMOVABLE;
	if (!out->network)
	{
		// The volume's device, by its BSD name: the mount table names it /dev/disk3s1, and IOKit names it disk3s1.
		const char* bsd = fs.f_mntfromname;
		if (strncmp(bsd, "/dev/", 5) == 0)
		{
			bsd += 5;
		}
		out->seek_free = sys_volume_solid_state(bsd);
	}
	return DD_OK;
}

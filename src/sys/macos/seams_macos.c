// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS's answers to the POSIX seams - the birth time in stat, the xattr calls with their position and options,
// renamex_np for a rename that does not replace, _NSGetExecutablePath, pthread_threadid_np, F_FULLFSYNC for durable
// writes, and sysctl for the Arm features.

#include "sys_posix.h"

#include "seams.h"

#include "libdesktop/sys/cpu.h"

#include <mach-o/dyld.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/sysctl.h>
#include <sys/xattr.h>

// The longest name macOS keeps for a thread, NUL excluded.
enum
{
	SYS_POSIX_MACOS_NAME_LIMIT = 63
};

bool sys_posix_birth_fd(const int fd, struct timespec* out)
{
	struct stat status;
	if (fstat(fd, &status) != 0)
	{
		return false;
	}
	*out = status.st_birthtimespec;
	return true;
}

bool sys_posix_birth_at(const int dirfd, const char* name, const bool follow, struct timespec* out)
{
	struct stat status;
	const int flags = follow ? 0 : AT_SYMLINK_NOFOLLOW;
	if (fstatat(dirfd, name, &status, flags) != 0)
	{
		return false;
	}
	*out = status.st_birthtimespec;
	return true;
}

ssize_t sys_posix_xattr_get(const int fd, const char* path, const char* name, void* value, const size_t size)
{
	return fd >= 0 ? fgetxattr(fd, name, value, size, 0, 0) : getxattr(path, name, value, size, 0, 0);
}

int sys_posix_xattr_set(const int fd, const char* path, const char* name, const void* value, const size_t size)
{
	return fd >= 0 ? fsetxattr(fd, name, value, size, 0, 0) : setxattr(path, name, value, size, 0, 0);
}

int sys_posix_xattr_remove(const int fd, const char* path, const char* name)
{
	return fd >= 0 ? fremovexattr(fd, name, 0) : removexattr(path, name, 0);
}

int sys_posix_rename_no_replace(const char* from, const char* to)
{
	return renamex_np(from, to, RENAME_EXCL);
}

int sys_posix_executable_path(char* out, const size_t cap)
{
	char raw[PATH_MAX];
	uint32_t size = sizeof raw;
	if (cap < PATH_MAX || _NSGetExecutablePath(raw, &size) != 0)
	{
		errno = ENAMETOOLONG;
		return -1;
	}
	if (realpath(raw, out) == NULL)
	{
		return -1;
	}
	return (int)strlen(out);
}

uint64_t sys_posix_thread_id(void)
{
	uint64_t id = 0;
	(void)pthread_threadid_np(NULL, &id);
	return id;
}

size_t sys_posix_thread_name_limit(void)
{
	return SYS_POSIX_MACOS_NAME_LIMIT;
}

void sys_posix_thread_name_set(const char* name)
{
	(void)pthread_setname_np(name);
}

int sys_posix_durable_flush(const int fd)
{
	// fsync alone leaves the data in the drive's cache; F_FULLFSYNC reaches the medium where the file system supports it.
	if (fcntl(fd, F_FULLFSYNC) == 0)
	{
		return 0;
	}
	return fsync(fd);
}

uint32_t sys_posix_arm_features(void)
{
#if defined(__aarch64__)
	int value = 0;
	size_t size = sizeof value;
	if (sysctlbyname("hw.optional.armv8_crc32", &value, &size, NULL, 0) == 0 && value != 0)
	{
		return SYS_CPU_CRC32;
	}
	return 0;
#else
	return 0;
#endif
}

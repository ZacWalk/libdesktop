// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Linux's answers to the POSIX seams - statx for a creation time, the xattr calls without macOS's extra
// arguments, renameat2 for a rename that does not replace, /proc for the executable, gettid for the thread, and the
// glibc calls for thread names and CPU features.

#include "sys_posix.h"

#include "seams.h"

#include "libdesktop/sys/cpu.h"

#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <sys/auxv.h>
#include <sys/syscall.h>
#include <sys/xattr.h>

enum
{
	// renameat2's RENAME_NOREPLACE, and AArch64's HWCAP_CRC32, as the kernel numbers them: an older C library's headers
	// do not name them.
	SYS_POSIX_LINUX_RENAME_NOREPLACE = 1,
	SYS_POSIX_LINUX_HWCAP_CRC32 = 1 << 7,
	// The longest name glibc keeps for a thread, NUL excluded.
	SYS_POSIX_LINUX_NAME_LIMIT = 15
};

bool sys_posix_birth_fd(const int fd, struct timespec* out)
{
	struct statx status;
	if (statx(fd, "", AT_EMPTY_PATH, STATX_BTIME, &status) != 0 || (status.stx_mask & STATX_BTIME) == 0)
	{
		return false;
	}
	out->tv_sec = (time_t)status.stx_btime.tv_sec;
	out->tv_nsec = status.stx_btime.tv_nsec;
	return true;
}

bool sys_posix_birth_at(const int dirfd, const char* name, const bool follow, struct timespec* out)
{
	struct statx status;
	const int flags = follow ? 0 : AT_SYMLINK_NOFOLLOW;
	if (statx(dirfd, name, flags, STATX_BTIME, &status) != 0 || (status.stx_mask & STATX_BTIME) == 0)
	{
		return false;
	}
	out->tv_sec = (time_t)status.stx_btime.tv_sec;
	out->tv_nsec = status.stx_btime.tv_nsec;
	return true;
}

ssize_t sys_posix_xattr_get(const int fd, const char* path, const char* name, void* value, const size_t size)
{
	return fd >= 0 ? fgetxattr(fd, name, value, size) : getxattr(path, name, value, size);
}

int sys_posix_xattr_set(const int fd, const char* path, const char* name, const void* value, const size_t size)
{
	return fd >= 0 ? fsetxattr(fd, name, value, size, 0) : setxattr(path, name, value, size, 0);
}

int sys_posix_xattr_remove(const int fd, const char* path, const char* name)
{
	return fd >= 0 ? fremovexattr(fd, name) : removexattr(path, name);
}

int sys_posix_rename_no_replace(const char* from, const char* to)
{
	if (renameat2(AT_FDCWD, from, AT_FDCWD, to, SYS_POSIX_LINUX_RENAME_NOREPLACE) == 0)
	{
		return 0;
	}
	// A file system or kernel without the flag: check, then rename.
	if (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP)
	{
		return -1;
	}
	struct stat status;
	if (lstat(to, &status) == 0)
	{
		errno = EEXIST;
		return -1;
	}
	if (errno != ENOENT)
	{
		return -1;
	}
	return rename(from, to);
}

int sys_posix_executable_path(char* out, const size_t cap)
{
	if (cap < 2)
	{
		errno = ERANGE;
		return -1;
	}
	const ssize_t length = readlink("/proc/self/exe", out, cap - 1);
	if (length < 0)
	{
		return -1;
	}
	if ((size_t)length >= cap - 1)
	{
		errno = ERANGE;
		return -1;
	}
	out[length] = 0;
	return (int)length;
}

uint64_t sys_posix_thread_id(void)
{
	return (uint64_t)syscall(SYS_gettid);
}

size_t sys_posix_thread_name_limit(void)
{
	return SYS_POSIX_LINUX_NAME_LIMIT;
}

void sys_posix_thread_name_set(const char* name)
{
	(void)pthread_setname_np(pthread_self(), name);
}

int sys_posix_durable_flush(const int fd)
{
	return fsync(fd);
}

uint32_t sys_posix_arm_features(void)
{
#if defined(__aarch64__)
	uint32_t features = 0;
	if ((getauxval(AT_HWCAP) & SYS_POSIX_LINUX_HWCAP_CRC32) != 0)
	{
		features |= SYS_CPU_CRC32;
	}
	return features;
#else
	return 0;
#endif
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the POSIX backend's shared helpers - errno as statuses with the system's words, paths and times as sys takes
// them, the DOS attributes (a file's read-only is its write permission; the rest is kept in user.DOSATTRIB), and the
// information of an entry or an open file.

#include "sys_posix.h"

#include "seams.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

dd_status sys_posix_status(const int code)
{
	switch (code)
	{
	case ENOENT: return DD_NOT_FOUND;
	case ENOTDIR: return DD_NOT_DIRECTORY;
	case EISDIR: return DD_IS_DIRECTORY;
	case EEXIST: return DD_EXISTS;
	case ENOTEMPTY: return DD_NOT_EMPTY;
	case EACCES:
	case EPERM:
	case EROFS:
	case ETXTBSY:
	case EBUSY: return DD_ACCESS_DENIED;
	case ENOMEM: return DD_NO_MEMORY;
	case EINVAL:
	case ENAMETOOLONG:
	case EBADF:
	case EFAULT: return DD_INVALID_ARGUMENT;
	case ENOTSUP:
	case ENOSYS: return DD_UNSUPPORTED;
	case ERANGE: return DD_TOO_SMALL;
	case ETIMEDOUT: return DD_TIMEOUT;
	default: return DD_IO;
	}
}

dd_status sys_posix_fail(dd_error* error, const int code)
{
	const dd_status status = sys_posix_status(code);
	char text[256];
	const char* message = NULL;
#if defined(_GNU_SOURCE)
	message = strerror_r(code, text, sizeof text);
#else
	if (strerror_r(code, text, sizeof text) == 0)
	{
		message = text;
	}
#endif
	if (message == NULL)
	{
		message = "";
	}
	return dd_fail(error, status, dd_string_cstr(message));
}

dd_status sys_posix_path_make(const dd_string path, sys_posix_path* out, dd_error* error)
{
	if (path.len == 0 || path.len >= SYS_POSIX_MAX_PATH || memchr(path.p, 0, path.len) != NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	memcpy(out->text, path.p, path.len);
	out->text[path.len] = 0;
	return DD_OK;
}

dd_status sys_posix_text_result(const dd_slice_u8 storage, const char* text, dd_string* out)
{
	return sys_put_text(storage, ld_string_make((const uint8_t*)text, strlen(text)), out);
}

int64_t sys_posix_ticks(const struct timespec ts)
{
	return ((int64_t)ts.tv_sec + SYS_POSIX_EPOCH_SECONDS) * SYS_POSIX_TICKS_PER_SECOND + (int64_t)(ts.tv_nsec / 100);
}

struct timespec sys_posix_timespec(const int64_t ticks)
{
	int64_t seconds = ticks / SYS_POSIX_TICKS_PER_SECOND;
	int64_t rest = ticks % SYS_POSIX_TICKS_PER_SECOND;
	if (rest < 0)
	{
		rest += SYS_POSIX_TICKS_PER_SECOND;
		seconds -= 1;
	}
	struct timespec ts;
	ts.tv_sec = (time_t)(seconds - SYS_POSIX_EPOCH_SECONDS);
	ts.tv_nsec = rest * 100;
	return ts;
}

// The stored attributes, if the attribute is there and reads as "0x" and hex digits, with the bits a file or folder keeps.
static bool sys_posix_stored(const int fd, const char* path, const bool directory, uint32_t* bits)
{
	char text[256];
	ssize_t length = -1;
	if (fd >= 0)
	{
		length = sys_posix_xattr_get(fd, NULL, SYS_POSIX_DOS_NAME, text, sizeof text - 1);
	}
	else if (path != NULL)
	{
		length = sys_posix_xattr_get(-1, path, SYS_POSIX_DOS_NAME, text, sizeof text - 1);
	}
	if (length < 3)
	{
		return false;
	}
	text[length] = 0;
	if (text[0] != '0' || (text[1] != 'x' && text[1] != 'X'))
	{
		return false;
	}
	*bits = (uint32_t)strtoul(text + 2, NULL, 16) & (directory ? SYS_POSIX_KEPT_DIR : SYS_POSIX_KEPT_FILE);
	return true;
}

uint32_t sys_posix_attributes(const int fd, const char* path, const struct stat* st)
{
	const bool directory = S_ISDIR(st->st_mode);
	uint32_t bits = directory ? 0u : (uint32_t)SYS_ATTR_ARCHIVE;
	uint32_t stored = 0;
	if (sys_posix_stored(fd, path, directory, &stored))
	{
		bits = stored;
	}
	if (!directory && (st->st_mode & 0222) == 0)
	{
		bits |= SYS_ATTR_READ_ONLY;
	}
	return bits;
}

dd_status sys_posix_store_attributes(const int fd, const char* path, const bool directory, const uint32_t bits,
                                     dd_error* error)
{
	const uint32_t kept = bits & (directory ? SYS_POSIX_KEPT_DIR : SYS_POSIX_KEPT_FILE);
	const uint32_t usual = directory ? 0u : (uint32_t)SYS_ATTR_ARCHIVE;
	if (kept == usual)
	{
		// The usual bits are what the file reads as without the attribute, so it is removed rather than stored.
		if (sys_posix_xattr_remove(fd, path, SYS_POSIX_DOS_NAME) == 0 || sys_posix_no_attribute(errno) ||
		    errno == ENOTSUP)
		{
			return DD_OK;
		}
		return sys_posix_fail(error, errno);
	}
	char text[16];
	(void)snprintf(text, sizeof text, "0x%" PRIx32, kept);
	if (sys_posix_xattr_set(fd, path, SYS_POSIX_DOS_NAME, text, strlen(text)) == 0)
	{
		return DD_OK;
	}
	return sys_posix_fail(error, errno);
}

static sys_kind sys_posix_kind(const mode_t mode)
{
	if (S_ISLNK(mode))
	{
		return SYS_KIND_LINK;
	}
	if (S_ISDIR(mode))
	{
		return SYS_KIND_DIRECTORY;
	}
	if (S_ISREG(mode))
	{
		return SYS_KIND_FILE;
	}
	return SYS_KIND_OTHER;
}

static void sys_posix_times(const struct stat* st, sys_file_info* info)
{
	info->modified = sys_posix_ticks(sys_posix_mtime(st));
	info->accessed = sys_posix_ticks(sys_posix_atime(st));
}

dd_status sys_posix_info_at(const int dirfd, const char* name, const int flags, sys_file_info* out, dd_error* error)
{
	struct stat st;
	if (fstatat(dirfd, name, &st, flags) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	const bool follow = (flags & AT_SYMLINK_NOFOLLOW) == 0;

	sys_file_info info;
	memset(&info, 0, sizeof info);
	info.kind = sys_posix_kind(st.st_mode);
	info.size = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;

	// Only regular files and directories carry extended attributes; opening special files (FIFOs, devices, sockets)
	// or links is unnecessary and can have side effects.
	struct timespec birth;
	if (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode))
	{
		info.attributes = 0;
	}
	else
	{
		const int fd = openat(dirfd, name, O_RDONLY | O_NONBLOCK | O_CLOEXEC | (follow ? 0 : O_NOFOLLOW));
		info.attributes = sys_posix_attributes(fd, NULL, &st);
		if (fd >= 0)
		{
			close(fd);
		}
	}
	info.created = sys_posix_birth_at(dirfd, name, follow, &birth) ? sys_posix_ticks(birth) : SYS_TIME_UNSET;
	sys_posix_times(&st, &info);
	*out = info;
	return DD_OK;
}

dd_status sys_posix_info_fd(const int fd, sys_file_info* out, dd_error* error)
{
	struct stat st;
	if (fstat(fd, &st) != 0)
	{
		return sys_posix_fail(error, errno);
	}

	sys_file_info info;
	memset(&info, 0, sizeof info);
	info.kind = sys_posix_kind(st.st_mode);
	info.size = S_ISDIR(st.st_mode) ? 0 : (uint64_t)st.st_size;
	info.attributes = sys_posix_attributes(fd, NULL, &st);
	struct timespec birth;
	info.created = sys_posix_birth_fd(fd, &birth) ? sys_posix_ticks(birth) : SYS_TIME_UNSET;
	sys_posix_times(&st, &info);
	*out = info;
	return DD_OK;
}

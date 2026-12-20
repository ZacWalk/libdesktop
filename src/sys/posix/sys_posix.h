// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the POSIX backend's files share - the feature macros the system headers need, the mapping of an errno to
// a status, the conversions of paths and times, and the DOS attributes Wine and Samba keep in an extended attribute.
// Fenced: only the POSIX backend includes it, and it must come first, before any system header.

#ifndef SYS_POSIX_H
#define SYS_POSIX_H

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if !defined(_GNU_SOURCE) && !defined(_DARWIN_C_SOURCE) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809
#endif

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/memory.h"
#include "libdesktop/sys/system.h"
#include "sys_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <crt_externs.h>
#else
extern char** environ;
#endif

static inline char** sys_posix_environ(void)
{
#if defined(__APPLE__)
	return *_NSGetEnviron();
#else
	return environ;
#endif
}

// The longest path the backend takes, NUL included.
enum
{
	SYS_POSIX_MAX_PATH = 4096
};

// A path as the system takes it: NUL-terminated UTF-8 in text.
typedef struct sys_posix_path
{
	char text[SYS_POSIX_MAX_PATH];
} sys_posix_path;

// Instants are 100-nanosecond intervals since 1601, as sys's time unit has them. The Unix epoch lies this many of them
// after 1601: 11644473600 seconds.
static const int64_t SYS_POSIX_TICKS_PER_SECOND = INT64_C(10000000);
static const int64_t SYS_POSIX_EPOCH_SECONDS = INT64_C(11644473600);

// The times a stat holds, under the names Linux and macOS give them.
static inline struct timespec sys_posix_atime(const struct stat* st)
{
#if defined(__APPLE__)
	return st->st_atimespec;
#else
	return st->st_atim;
#endif
}

static inline struct timespec sys_posix_mtime(const struct stat* st)
{
#if defined(__APPLE__)
	return st->st_mtimespec;
#else
	return st->st_mtim;
#endif
}

// The extended attribute that keeps a file's or folder's DOS attributes as text such as "0x22".
static const char SYS_POSIX_DOS_NAME[] = "user.DOSATTRIB";

// Whether an errno says an extended attribute is not there: ENOATTR where the system names it, else ENODATA.
static inline bool sys_posix_no_attribute(int code)
{
#if defined(ENOATTR)
	return code == ENOATTR;
#else
	return code == ENODATA;
#endif
}

// The attribute bits a file keeps in that attribute (its read-only is its write permission) and a folder keeps.
enum
{
	SYS_POSIX_KEPT_FILE = SYS_ATTR_HIDDEN | SYS_ATTR_SYSTEM | SYS_ATTR_ARCHIVE,
	SYS_POSIX_KEPT_DIR = SYS_ATTR_READ_ONLY | SYS_ATTR_HIDDEN | SYS_ATTR_SYSTEM | SYS_ATTR_ARCHIVE
};

// The status an errno stands for, and the same with the system's words for it recorded in error (which may be null).
dd_status sys_posix_status(int code);
dd_status sys_posix_fail(dd_error* error, int code);

// Copies a UTF-8 path into out, NUL-terminated. A path that is empty, too long, or holds a NUL is invalid.
dd_status sys_posix_path_make(dd_string path, sys_posix_path* out, dd_error* error);

// Writes a NUL-terminated text into storage, as sys_put_text does, and sets *out to it.
dd_status sys_posix_text_result(dd_slice_u8 storage, const char* text, dd_string* out);

// A timespec as sys's instant, and back. The fractional part is kept to 100 nanoseconds.
int64_t sys_posix_ticks(struct timespec ts);
struct timespec sys_posix_timespec(int64_t ticks);

// The DOS attributes of an entry with the given stat: the stored ones where the descriptor (or path) has them, else the
// usual ones, with read-only where a file has no write permission. A descriptor of -1 and a null path read nothing.
uint32_t sys_posix_attributes(int fd, const char* path, const struct stat* st);

// Stores the DOS attributes bits of a file or folder, or removes them where they are the usual ones. Stores nothing a
// folder or file does not keep; a file system with no extended attributes answers DD_UNSUPPORTED.
dd_status sys_posix_store_attributes(int fd, const char* path, bool directory, uint32_t bits, dd_error* error);

// What an entry under dirfd (or the path itself, with AT_FDCWD) is, as sys_file_info. flags are AT_SYMLINK_NOFOLLOW or 0.
dd_status sys_posix_info_at(int dirfd, const char* name, int flags, sys_file_info* out, dd_error* error);
// What an open file is, as sys_file_info.
dd_status sys_posix_info_fd(int fd, sys_file_info* out, dd_error* error);

// The poll timeout, in milliseconds, for a wait with left milliseconds to run. poll takes an int, and a negative timeout waits
// forever, so a wait longer than INT_MAX is polled in steps of INT_MAX, and the wait asks again until its deadline.
int sys_posix_poll_ms(uint64_t left);

#endif

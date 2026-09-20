// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: files as POSIX descriptors, with positional transfers. A file opened for DOS does not share its position, and
// a folder does not open as a file, as on Windows; the share modes are the one thing POSIX does not enforce.

#include "sys_posix.h"

#include "seams.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/thread.h"

#include <sys/file.h>

// The most one positional transfer moves, so a length always fits the system's signed size type.
enum
{
	SYS_POSIX_CHUNK = 0x10000000
};

// The attributes a created file gets: as libdos creates one, hidden and system come with archive, and every other bit is
// the usual one. Read-only is the write permission, taken away after the file is open for writing.
static uint32_t sys_posix_created_attributes(const uint32_t attributes)
{
	const uint32_t hidden_or_system = SYS_ATTR_HIDDEN | SYS_ATTR_SYSTEM;
	return (attributes & hidden_or_system) != 0 ? (attributes | SYS_ATTR_ARCHIVE) : SYS_ATTR_ARCHIVE;
}

static void sys_posix_advise_sequential(const int fd)
{
#if defined(__APPLE__)
	(void)fcntl(fd, F_RDAHEAD, 1);
#elif defined(POSIX_FADV_SEQUENTIAL)
	(void)posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#else
	(void)fd;
#endif
}

dd_status sys_file_open(const dd_string path, const sys_open_mode mode, sys_file* out, dd_error* error)
{
	sys_posix_path text;
	const dd_status made = sys_posix_path_make(path, &text, error);
	if (made != DD_OK)
	{
		return made;
	}

	int flags = O_RDONLY;
	if ((mode.access & SYS_ACCESS_READ) != 0 && (mode.access & SYS_ACCESS_WRITE) != 0)
	{
		flags = O_RDWR;
	}
	else if ((mode.access & SYS_ACCESS_WRITE) != 0)
	{
		flags = O_WRONLY;
	}

	// A file the open makes, or empties in place of one that was there, takes the attributes it is given.
	bool created = false;
	int fd = -1;
	switch (mode.disposition)
	{
	case SYS_OPEN_EXISTING: fd = open(text.text, flags | O_CLOEXEC); break;
	case SYS_OPEN_OR_CREATE:
		fd = open(text.text, flags | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
		if (fd >= 0)
		{
			created = true;
		}
		else if (errno == EEXIST)
		{
			fd = open(text.text, flags | O_CLOEXEC);
		}
		break;
	case SYS_CREATE_ALWAYS:
		fd = open(text.text, flags | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
		created = fd >= 0;
		break;
	case SYS_CREATE_NEW:
		fd = open(text.text, flags | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
		created = fd >= 0;
		break;
	case SYS_TRUNCATE_EXISTING: fd = open(text.text, flags | O_TRUNC | O_CLOEXEC); break;
	}
	if (fd < 0)
	{
		return sys_posix_fail(error, errno);
	}

	// DOS does not open a folder as a file; a POSIX system opens one for reading.
	struct stat status;
	if (fstat(fd, &status) != 0)
	{
		const int code = errno;
		close(fd);
		return sys_posix_fail(error, code);
	}
	if (S_ISDIR(status.st_mode))
	{
		close(fd);
		return sys_posix_fail(error, EISDIR);
	}

	if (mode.sequential)
	{
		sys_posix_advise_sequential(fd);
	}

	if (created)
	{
		// The attributes are best effort: a file system with no extended attributes keeps the usual ones.
		(void)sys_posix_store_attributes(fd, NULL, false, sys_posix_created_attributes(mode.attributes), NULL);
		if ((mode.attributes & SYS_ATTR_READ_ONLY) != 0)
		{
			(void)fchmod(fd, status.st_mode & 07555);
		}
	}

	out->native = (uintptr_t)fd + 1;
	return DD_OK;
}

void sys_file_close(sys_file* file)
{
	if (file->native != 0)
	{
		(void)close((int)(file->native - 1));
	}
	memset(file, 0, sizeof *file);
}

dd_status sys_file_size(const sys_file* file, uint64_t* size, dd_error* error)
{
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	struct stat status;
	if (fstat((int)(file->native - 1), &status) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	*size = (uint64_t)status.st_size;
	return DD_OK;
}

dd_status sys_file_read_at(const sys_file* file, const uint64_t offset, dd_slice_u8 out, size_t* done, dd_error* error)
{
	*done = 0;
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const int fd = (int)(file->native - 1);

	size_t total = 0;
	while (total < out.len)
	{
		if (offset > UINT64_MAX - (uint64_t)total)
		{
			return DD_INVALID_ARGUMENT;
		}
		const uint64_t at = offset + (uint64_t)total;
		if (at > (uint64_t)INT64_MAX)
		{
			return DD_INVALID_ARGUMENT;
		}
		const size_t want = (out.len - total) > SYS_POSIX_CHUNK ? SYS_POSIX_CHUNK : out.len - total;
		const ssize_t got = pread(fd, out.p + total, want, (off_t)at);
		if (got < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			*done = total;
			return sys_posix_fail(error, errno);
		}
		if (got == 0)
		{
			break;
		}
		total += (size_t)got;
	}
	*done = total;
	return DD_OK;
}

dd_status sys_file_write_at(const sys_file* file, const uint64_t offset, const dd_view_u8 data, size_t* done,
                            dd_error* error)
{
	*done = 0;
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (sys_test_atomic_forced(SYS_ATOMIC_TEST_WRITE))
	{
		return sys_test_fail(error, "the test set the atomic publish's write to fail");
	}
	const int fd = (int)(file->native - 1);

	size_t total = 0;
	while (total < data.len)
	{
		if (offset > UINT64_MAX - (uint64_t)total)
		{
			return DD_INVALID_ARGUMENT;
		}
		const uint64_t at = offset + (uint64_t)total;
		if (at > (uint64_t)INT64_MAX)
		{
			return DD_INVALID_ARGUMENT;
		}
		const size_t want = (data.len - total) > SYS_POSIX_CHUNK ? SYS_POSIX_CHUNK : data.len - total;
		const ssize_t put = pwrite(fd, data.p + total, want, (off_t)at);
		if (put < 0)
		{
			if (errno == EINTR)
			{
				continue;
			}
			*done = total;
			return sys_posix_fail(error, errno);
		}
		if (put == 0)
		{
			*done = total;
			return DD_IO;
		}
		total += (size_t)put;
		*done = total;
	}
	return DD_OK;
}

dd_status sys_file_set_size(const sys_file* file, const uint64_t size, dd_error* error)
{
	if (file->native == 0 || size > (uint64_t)INT64_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (ftruncate((int)(file->native - 1), (off_t)size) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

dd_status sys_file_flush(const sys_file* file, dd_error* error)
{
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (sys_test_atomic_forced(SYS_ATOMIC_TEST_FLUSH))
	{
		return sys_test_fail(error, "the test set the atomic publish's flush to fail");
	}
	if (sys_posix_durable_flush((int)(file->native - 1)) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

// The longest pause between tries of a lock that is held, so a release is seen within it.
enum
{
	SYS_POSIX_LOCK_PAUSE_MS = 50
};

dd_status sys_file_lock(const sys_file* file, const bool exclusive, const uint32_t wait_ms, dd_error* error)
{
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const int fd = (int)(file->native - 1);
	const int kind = exclusive ? LOCK_EX : LOCK_SH;
	const uint64_t start = sys_monotonic_ns();
	uint32_t pause = 1;
	for (;;)
	{
		if (flock(fd, wait_ms == SYS_WAIT_INFINITE ? kind : kind | LOCK_NB) == 0)
		{
			return DD_OK;
		}
		const int code = errno;
		if (code == EINTR)
		{
			continue;
		}
		if (code != EWOULDBLOCK)
		{
			return sys_posix_fail(error, code);
		}
		const uint64_t waited_ms = (sys_monotonic_ns() - start) / 1000000u;
		if (waited_ms >= wait_ms)
		{
			return dd_fail(error, DD_TIMEOUT, dd_string_cstr("another process holds the file's lock"));
		}
		const uint64_t left = wait_ms - waited_ms;
		sys_sleep_ms(pause < left ? pause : (uint32_t)left);
		pause = pause * 2 < SYS_POSIX_LOCK_PAUSE_MS ? pause * 2 : SYS_POSIX_LOCK_PAUSE_MS;
	}
}

void sys_file_unlock(const sys_file* file)
{
	if (file->native != 0)
	{
		(void)flock((int)(file->native - 1), LOCK_UN);
	}
}

dd_status sys_file_position(const sys_file* file, uint64_t* position, dd_error* error)
{
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const off_t at = lseek((int)(file->native - 1), 0, SEEK_CUR);
	if (at < 0)
	{
		return sys_posix_fail(error, errno);
	}
	*position = (uint64_t)at;
	return DD_OK;
}

dd_status sys_file_get_info(const sys_file* file, sys_file_info* out, dd_error* error)
{
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	return sys_posix_info_fd((int)(file->native - 1), out, error);
}

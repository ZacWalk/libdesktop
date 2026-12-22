// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: files as Windows handles. A file opened with SYS_SHARE_ALL behaves as DOS without SHARE does: any number of
// opens share it, and a delete or a rename proceeds while it is open.

#include "sys_win.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/thread.h"

static uint32_t sys_win_access(const uint32_t access)
{
	uint32_t desired = 0;
	if (access & SYS_ACCESS_READ)
	{
		desired |= GENERIC_READ;
	}
	if (access & SYS_ACCESS_WRITE)
	{
		desired |= GENERIC_WRITE;
	}
	return desired;
}

static uint32_t sys_win_share(const uint32_t share)
{
	uint32_t mode = 0;
	if (share & SYS_SHARE_READ)
	{
		mode |= FILE_SHARE_READ;
	}
	if (share & SYS_SHARE_WRITE)
	{
		mode |= FILE_SHARE_WRITE;
	}
	if (share & SYS_SHARE_DELETE)
	{
		mode |= FILE_SHARE_DELETE;
	}
	return mode;
}

static uint32_t sys_win_creation(const sys_disposition disposition)
{
	switch (disposition)
	{
	case SYS_OPEN_EXISTING: return OPEN_EXISTING;
	case SYS_OPEN_OR_CREATE: return OPEN_ALWAYS;
	case SYS_CREATE_ALWAYS: return CREATE_ALWAYS;
	case SYS_CREATE_NEW: return CREATE_NEW;
	case SYS_TRUNCATE_EXISTING: return TRUNCATE_EXISTING;
	}
	return OPEN_EXISTING;
}

// Whether the path names a folder. Used only to say why an open failed, so a race with the folder's removal is harmless.
static bool sys_win_is_folder(const wchar_t* path)
{
	const uint32_t attributes = GetFileAttributesW(path);
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

dd_status sys_file_open(const dd_string path, const sys_open_mode mode, sys_file* out, dd_error* error)
{
	sys_win_path wide;
	const dd_status made = sys_win_path_make(path, &wide, error);
	if (made != DD_OK)
	{
		return made;
	}

	uint32_t attributes = sys_win_attribute_bits(mode.attributes);
	if (attributes == 0)
	{
		attributes = FILE_ATTRIBUTE_NORMAL;
	}
	if (mode.sequential)
	{
		attributes |= FILE_FLAG_SEQUENTIAL_SCAN;
	}
	const HANDLE handle = CreateFileW(wide.text, (uint32_t)sys_win_access(mode.access),
	                                  (uint32_t)sys_win_share(mode.share), NULL,
	                                  (uint32_t)sys_win_creation(mode.disposition), (uint32_t)attributes, NULL);
	if (handle == INVALID_HANDLE_VALUE)
	{
		const uint32_t code = GetLastError();
		if (code == ERROR_ACCESS_DENIED && sys_win_is_folder(wide.text))
		{
			(void)dd_fail(error, DD_IS_DIRECTORY, dd_string_make(NULL, 0));
			return DD_IS_DIRECTORY;
		}
		return sys_win_fail(error, code);
	}
	out->native = (uintptr_t)handle;
	return DD_OK;
}

void sys_file_close(sys_file* file)
{
	if (file->native != 0)
	{
		CloseHandle((HANDLE)file->native);
	}
	memset(file, 0, sizeof *file);
}

dd_status sys_file_size(const sys_file* file, uint64_t* size, dd_error* error)
{
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	LARGE_INTEGER length;
	if (!GetFileSizeEx((HANDLE)file->native, &length))
	{
		return sys_win_fail(error, GetLastError());
	}
	*size = (uint64_t)length.QuadPart;
	return DD_OK;
}

// The offset of the next chunk of a positional transfer: each call moves at most 256 MiB, so one DWORD suffices.
enum
{
	SYS_WIN_CHUNK = 0x10000000
};

dd_status sys_file_read_at(const sys_file* file, const uint64_t offset, dd_slice_u8 out, size_t* done, dd_error* error)
{
	*done = 0;
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const HANDLE handle = (HANDLE)file->native;

	size_t total = 0;
	while (total < out.len)
	{
		if (offset > UINT64_MAX - (uint64_t)total)
		{
			return DD_INVALID_ARGUMENT;
		}
		const uint64_t at = offset + (uint64_t)total;
		const uint32_t want = (out.len - total) > SYS_WIN_CHUNK ? SYS_WIN_CHUNK : (uint32_t)(out.len - total);
		OVERLAPPED position;
		memset(&position, 0, sizeof position);
		position.Offset = (uint32_t)(at & 0xffffffffu);
		position.OffsetHigh = (uint32_t)(at >> 32);
		DWORD got = 0;
		if (!ReadFile(handle, out.p + total, (uint32_t)want, &got, &position))
		{
			const uint32_t code = GetLastError();
			if (code != ERROR_HANDLE_EOF)
			{
				*done = total;
				return sys_win_fail(error, code);
			}
			break;
		}
		const uint32_t read_count = got;
		if (read_count == 0)
		{
			break;
		}
		total += read_count;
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
	const HANDLE handle = (HANDLE)file->native;

	size_t total = 0;
	while (total < data.len)
	{
		if (offset > UINT64_MAX - (uint64_t)total)
		{
			return DD_INVALID_ARGUMENT;
		}
		const uint64_t at = offset + (uint64_t)total;
		const uint32_t want = (data.len - total) > SYS_WIN_CHUNK ? SYS_WIN_CHUNK : (uint32_t)(data.len - total);
		OVERLAPPED position;
		memset(&position, 0, sizeof position);
		position.Offset = (uint32_t)(at & 0xffffffffu);
		position.OffsetHigh = (uint32_t)(at >> 32);
		DWORD put = 0;
		if (!WriteFile(handle, data.p + total, (uint32_t)want, &put, &position))
		{
			*done = total;
			return sys_win_fail(error, GetLastError());
		}
		const uint32_t written = put;
		if (written == 0)
		{
			*done = total;
			return DD_IO;
		}
		total += written;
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
	const HANDLE handle = (HANDLE)file->native;
	LARGE_INTEGER position;
	position.QuadPart = (int64_t)size;
	if (!SetFilePointerEx(handle, position, NULL, FILE_BEGIN))
	{
		return sys_win_fail(error, GetLastError());
	}
	if (!SetEndOfFile(handle))
	{
		return sys_win_fail(error, GetLastError());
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
	if (!FlushFileBuffers((HANDLE)file->native))
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}

// The longest pause between tries of a lock that is held, so a release is seen within it.
enum
{
	SYS_WIN_LOCK_PAUSE_MS = 50
};

dd_status sys_file_lock(const sys_file* file, const bool exclusive, const uint32_t wait_ms, dd_error* error)
{
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const uint32_t kind = exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0;
	const uint64_t start = sys_monotonic_ns();
	uint32_t pause = 1;
	for (;;)
	{
		OVERLAPPED at;
		memset(&at, 0, sizeof at);
		const uint32_t flags = wait_ms == SYS_WAIT_INFINITE ? kind : kind | LOCKFILE_FAIL_IMMEDIATELY;
		if (LockFileEx((HANDLE)file->native, flags, 0, MAXDWORD, MAXDWORD, &at))
		{
			return DD_OK;
		}
		const uint32_t code = GetLastError();
		if (code != ERROR_LOCK_VIOLATION)
		{
			return sys_win_fail(error, code);
		}
		const uint64_t waited_ms = (sys_monotonic_ns() - start) / 1000000u;
		if (waited_ms >= wait_ms)
		{
			return dd_fail(error, DD_TIMEOUT, dd_string_cstr("another process holds the file's lock"));
		}
		const uint64_t left = wait_ms - waited_ms;
		sys_sleep_ms(pause < left ? pause : (uint32_t)left);
		pause = pause * 2 < SYS_WIN_LOCK_PAUSE_MS ? pause * 2 : SYS_WIN_LOCK_PAUSE_MS;
	}
}

void sys_file_unlock(const sys_file* file)
{
	if (file->native != 0)
	{
		OVERLAPPED at;
		memset(&at, 0, sizeof at);
		(void)UnlockFileEx((HANDLE)file->native, 0, MAXDWORD, MAXDWORD, &at);
	}
}

dd_status sys_file_position(const sys_file* file, uint64_t* position, dd_error* error)
{
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	LARGE_INTEGER zero = {.QuadPart = 0};
	LARGE_INTEGER at = {.QuadPart = 0};
	if (!SetFilePointerEx((HANDLE)file->native, zero, &at, FILE_CURRENT))
	{
		return sys_win_fail(error, GetLastError());
	}
	*position = (uint64_t)at.QuadPart;
	return DD_OK;
}

dd_status sys_file_get_info(const sys_file* file, sys_file_info* out, dd_error* error)
{
	if (file->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	BY_HANDLE_FILE_INFORMATION info;
	if (!GetFileInformationByHandle((HANDLE)file->native, &info))
	{
		return sys_win_fail(error, GetLastError());
	}

	sys_file_info result;
	result.size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
	result.kind = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ? SYS_KIND_DIRECTORY : SYS_KIND_FILE;
	result.attributes = sys_win_attributes(info.dwFileAttributes);
	result.created = sys_win_time(info.ftCreationTime);
	result.modified = sys_win_time(info.ftLastWriteTime);
	result.accessed = sys_win_time(info.ftLastAccessTime);
	*out = result;
	return DD_OK;
}

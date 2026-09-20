// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: POSIX read-only mappings of open files, which a shared mmap of the descriptor makes, and the prefetch that
// advises the system to read them ahead.

#include "sys_posix.h"

#include "libdesktop/sys/mapping.h"

#include <sys/mman.h>

dd_status sys_map_file(const sys_file* file, const uint64_t offset, const size_t length, sys_mapping* out,
                       dd_error* error)
{
	if (file == NULL || file->native == 0)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	const int fd = (int)(file->native - 1);

	struct stat status;
	if (fstat(fd, &status) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	if (status.st_size < 0)
	{
		(void)dd_fail(error, DD_IO, dd_string_make(NULL, 0));
		return DD_IO;
	}
	const uint64_t total = (uint64_t)status.st_size;
	if (offset > total)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	const uint64_t end = length == 0 ? total : offset + (uint64_t)length;
	if (end > total || end < offset)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}

	sys_mapping result;
	memset(&result, 0, sizeof result);
	if (end == offset)
	{
		*out = result;
		return DD_OK;
	}

	// A mapping starts on a page boundary, so the requested bytes begin a little way into it.
	const uint64_t granularity = sys_allocation_granularity();
	const uint64_t aligned = offset & ~(granularity - 1);
	const uint64_t span = end - aligned;
	if (span > SIZE_MAX || aligned > (uint64_t)INT64_MAX)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	void* base = mmap(NULL, (size_t)span, PROT_READ, MAP_SHARED, fd, (off_t)aligned);
	if (base == MAP_FAILED)
	{
		return sys_posix_fail(error, errno);
	}

	result.base = (uintptr_t)base;
	result.base_len = (size_t)span;
	result.section = 0;
	result.view.p = (const uint8_t*)base + (offset - aligned);
	result.view.len = (size_t)(end - offset);
	*out = result;
	return DD_OK;
}

void sys_unmap(sys_mapping* mapping)
{
	if (mapping->base != 0)
	{
		(void)munmap((void*)mapping->base, mapping->base_len);
	}
	memset(mapping, 0, sizeof *mapping);
}

void sys_map_trim(const sys_mapping* mapping)
{
	// Read-only file pages are clean, so dropping their mappings loses nothing: the next touch reads them from the file.
	if (mapping->base != 0)
	{
		(void)madvise((void*)mapping->base, mapping->base_len, MADV_DONTNEED);
	}
}

void sys_map_prefetch(const dd_view_u8 view)
{
	if (view.p == NULL || view.len == 0)
	{
		return;
	}
	const uintptr_t page = (uintptr_t)sys_page_size();
	const uintptr_t start = (uintptr_t)view.p & ~(page - 1);
	(void)madvise((void*)start, view.len + ((uintptr_t)view.p - start), MADV_WILLNEED);
}

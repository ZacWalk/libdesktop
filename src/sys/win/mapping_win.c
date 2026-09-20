// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: read-only mappings of open files, through a file mapping object and a view of it.

#include "sys_win.h"

#include "libdesktop/sys/mapping.h"

dd_status sys_map_file(const sys_file* file, const uint64_t offset, const size_t length, sys_mapping* out,
                       dd_error* error)
{
	if (file == NULL || file->native == 0)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	const HANDLE handle = (HANDLE)file->native;

	LARGE_INTEGER size;
	if (!GetFileSizeEx(handle, &size))
	{
		return sys_win_fail(error, GetLastError());
	}
	const uint64_t total = (uint64_t)size.QuadPart;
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

	HANDLE section = CreateFileMappingW(handle, NULL, PAGE_READONLY, 0, 0, NULL);
	if (section == NULL)
	{
		return sys_win_fail(error, GetLastError());
	}

	// A view starts on an allocation boundary, so the requested bytes begin a little way into it.
	const uint64_t granularity = sys_allocation_granularity();
	const uint64_t aligned = offset & ~(granularity - 1);
	const uint64_t span = end - aligned;
	if (span > SIZE_MAX)
	{
		CloseHandle(section);
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	void* base = MapViewOfFile(section, FILE_MAP_READ, (uint32_t)(aligned >> 32), (uint32_t)(aligned & 0xffffffffu),
	                           (SIZE_T)span);
	if (base == NULL)
	{
		const uint32_t code = GetLastError();
		CloseHandle(section);
		return sys_win_fail(error, code);
	}

	result.base = (uintptr_t)base;
	result.base_len = (size_t)span;
	result.section = (uintptr_t)section;
	result.view.p = (const uint8_t*)base + (offset - aligned);
	result.view.len = (size_t)(end - offset);
	*out = result;
	return DD_OK;
}

void sys_unmap(sys_mapping* mapping)
{
	if (mapping->base != 0)
	{
		(void)UnmapViewOfFile((LPCVOID)mapping->base);
	}
	if (mapping->section != 0)
	{
		CloseHandle((HANDLE)mapping->section);
	}
	memset(mapping, 0, sizeof *mapping);
}

void sys_map_trim(const sys_mapping* mapping)
{
	// VirtualUnlock on pages that were never locked removes them from the working set and reports ERROR_NOT_LOCKED: the
	// documented way to trim just this mapping, and the failure is expected.
	if (mapping->base != 0)
	{
		(void)VirtualUnlock((LPVOID)mapping->base, mapping->base_len);
	}
}

void sys_map_prefetch(const dd_view_u8 view)
{
	if (view.p == NULL || view.len == 0)
	{
		return;
	}
	WIN32_MEMORY_RANGE_ENTRY range;
	range.VirtualAddress = (void*)view.p;
	range.NumberOfBytes = view.len;
	(void)PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0);
}

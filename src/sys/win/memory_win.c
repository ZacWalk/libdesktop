// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows' memory pages - reservations, commitment, protection and the instruction cache.

#include "sys_win.h"

#include "libdesktop/sys/memory.h"

size_t sys_page_size(void)
{
	SYSTEM_INFO info;
	GetSystemInfo(&info);
	return info.dwPageSize;
}

size_t sys_allocation_granularity(void)
{
	SYSTEM_INFO info;
	GetSystemInfo(&info);
	return info.dwAllocationGranularity;
}

static uint32_t sys_win_page_protection(const sys_page_access access)
{
	switch (access)
	{
	case SYS_PAGE_READ: return PAGE_READONLY;
	case SYS_PAGE_READ_WRITE: return PAGE_READWRITE;
	case SYS_PAGE_READ_EXECUTE: return PAGE_EXECUTE_READ;
	}
	return PAGE_NOACCESS;
}

// Whole pages, starting on a page boundary: what commitment, protection and decommitment take.
static bool sys_win_whole_pages(const dd_slice_u8 pages)
{
	const size_t page = sys_page_size();
	return pages.p != NULL && pages.len != 0 && ((uintptr_t)pages.p % page) == 0 && (pages.len % page) == 0;
}

dd_status sys_pages_reserve(const size_t bytes, dd_slice_u8* out, dd_error* error)
{
	const size_t granularity = sys_allocation_granularity();
	size_t rounded = 0;
	if (bytes == 0 || !dd_add_size(bytes, granularity - 1, &rounded))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	rounded &= ~(granularity - 1);

	void* base = VirtualAlloc(NULL, rounded, MEM_RESERVE, PAGE_NOACCESS);
	if (base == NULL)
	{
		return sys_win_fail(error, GetLastError());
	}
	out->p = base;
	out->len = rounded;
	return DD_OK;
}

dd_status sys_pages_commit(const dd_slice_u8 pages, const sys_page_access access, dd_error* error)
{
	if (!sys_win_whole_pages(pages))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	if (VirtualAlloc(pages.p, pages.len, MEM_COMMIT, (uint32_t)sys_win_page_protection(access)) == NULL)
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}

dd_status sys_pages_protect(const dd_slice_u8 pages, const sys_page_access access, dd_error* error)
{
	if (!sys_win_whole_pages(pages))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	DWORD previous = 0;
	if (!VirtualProtect(pages.p, pages.len, (uint32_t)sys_win_page_protection(access), &previous))
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}

dd_status sys_pages_decommit(const dd_slice_u8 pages, dd_error* error)
{
	if (!sys_win_whole_pages(pages))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	if (!VirtualFree(pages.p, pages.len, MEM_DECOMMIT))
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}

dd_status sys_pages_release(const dd_slice_u8 reservation, dd_error* error)
{
	// Windows releases a whole reservation by its base address, with a size of zero.
	if (reservation.p == NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	if (!VirtualFree(reservation.p, 0, MEM_RELEASE))
	{
		return sys_win_fail(error, GetLastError());
	}
	return DD_OK;
}

void sys_icache_flush(const dd_view_u8 code)
{
	if (code.p != NULL && code.len != 0)
	{
		(void)FlushInstructionCache(GetCurrentProcess(), code.p, code.len);
	}
}

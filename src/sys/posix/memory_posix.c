// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: POSIX memory pages - reservations that take no memory until committed, committing and protecting pages with
// mprotect, decommitting them with madvise, and the instruction-cache flush.

#include "sys_posix.h"

#include "libdesktop/sys/memory.h"

#include <sys/mman.h>

#if defined(__APPLE__)
#include <libkern/OSCacheControl.h>
#endif

size_t sys_page_size(void)
{
	const long size = sysconf(_SC_PAGESIZE);
	return size > 0 ? (size_t)size : 4096;
}

size_t sys_allocation_granularity(void)
{
	return sys_page_size();
}

static int sys_posix_protection(const sys_page_access access)
{
	switch (access)
	{
	case SYS_PAGE_READ: return PROT_READ;
	case SYS_PAGE_READ_WRITE: return PROT_READ | PROT_WRITE;
	case SYS_PAGE_READ_EXECUTE: return PROT_READ | PROT_EXEC;
	}
	return PROT_NONE;
}

// Whole pages, starting on a page boundary: what commitment, protection and decommitment take.
static bool sys_posix_whole_pages(const dd_slice_u8 pages)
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

	int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_NORESERVE
	flags |= MAP_NORESERVE;
#endif
	void* base = mmap(NULL, rounded, PROT_NONE, flags, -1, 0);
	if (base == MAP_FAILED)
	{
		return sys_posix_fail(error, errno);
	}
	out->p = base;
	out->len = rounded;
	return DD_OK;
}

dd_status sys_pages_commit(const dd_slice_u8 pages, const sys_page_access access, dd_error* error)
{
	if (!sys_posix_whole_pages(pages))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	if (mprotect(pages.p, pages.len, sys_posix_protection(access)) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

dd_status sys_pages_protect(const dd_slice_u8 pages, const sys_page_access access, dd_error* error)
{
	if (!sys_posix_whole_pages(pages))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	if (mprotect(pages.p, pages.len, sys_posix_protection(access)) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

dd_status sys_pages_decommit(const dd_slice_u8 pages, dd_error* error)
{
	if (!sys_posix_whole_pages(pages))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	// The memory behind the pages goes back to the system; the access goes with it, as Windows' decommit takes it.
	// On macOS, MADV_DONTNEED does not release or zero anonymous pages, so remap the range PROT_NONE with MAP_FIXED.
#if defined(__APPLE__)
	if (mmap(pages.p, pages.len, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED)
	{
		return sys_posix_fail(error, errno);
	}
#else
	(void)madvise(pages.p, pages.len, MADV_DONTNEED);
	if (mprotect(pages.p, pages.len, PROT_NONE) != 0)
	{
		return sys_posix_fail(error, errno);
	}
#endif
	return DD_OK;
}

dd_status sys_pages_release(const dd_slice_u8 reservation, dd_error* error)
{
	if (reservation.p == NULL || reservation.len == 0)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	if (munmap(reservation.p, reservation.len) != 0)
	{
		return sys_posix_fail(error, errno);
	}
	return DD_OK;
}

void sys_icache_flush(const dd_view_u8 code)
{
	if (code.p == NULL || code.len == 0)
	{
		return;
	}
#if defined(__APPLE__)
	// Apple does not let a program run the cache maintenance instructions itself: its own calls do the same work, with the
	// kernel's help, and the compilers' __clear_cache is built on them. The cache operations write nothing, so the read-only
	// view is passed as the system's signature takes it.
	sys_dcache_flush((void*)(uintptr_t)code.p, code.len);
	sys_icache_invalidate((void*)(uintptr_t)code.p, code.len);
#elif defined(__aarch64__)
	// The data cache is cleaned to the point of unification and the instruction cache invalidated over the range, a line at
	// a time, as the compilers' own __clear_cache does, unless the cache type says that this CPU needs neither. The
	// addresses are numbers: the builtin would take the read-only view as writable. x86's instruction cache follows its
	// stores, so it needs nothing.
	uint64_t type = 0;
	__asm__ volatile("mrs %0, ctr_el0" : "=r"(type));
	const uint64_t start = (uint64_t)(uintptr_t)code.p;
	const uint64_t end = start + (uint64_t)code.len;
	if (((type >> 28) & 1) == 0)
	{
		const uint64_t line = UINT64_C(4) << ((type >> 16) & 15);
		for (uint64_t at = start & ~(line - 1); at < end; at += line)
		{
			__asm__ volatile("dc cvau, %0" : : "r"(at) : "memory");
		}
	}
	__asm__ volatile("dsb ish" : : : "memory");
	if (((type >> 29) & 1) == 0)
	{
		const uint64_t line = UINT64_C(4) << (type & 15);
		for (uint64_t at = start & ~(line - 1); at < end; at += line)
		{
			__asm__ volatile("ic ivau, %0" : : "r"(at) : "memory");
		}
		__asm__ volatile("dsb ish" : : : "memory");
	}
	__asm__ volatile("isb" : : : "memory");
#endif
}

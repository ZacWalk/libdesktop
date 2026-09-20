// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: memory pages - reserving address space, committing and protecting pages, and making newly written code
// executable. A reservation is address space with no backing; committing gives pages access and memory behind them.

#ifndef LIBDESKTOP_SYS_MEMORY_H
#define LIBDESKTOP_SYS_MEMORY_H

#include "libdesktop/base.h"

#ifdef __cplusplus
extern "C"
{
#endif

// Pages are the unit of protection and commitment: every region passed to the page calls starts on a page boundary and
// is a whole number of pages long, else the call answers DD_INVALID_ARGUMENT.

// The system's page size, a power of two.
size_t sys_page_size(void);
// The alignment reservations are made on (64 KiB on Windows, the page size elsewhere), a power of two.
size_t sys_allocation_granularity(void);

typedef enum sys_page_access
{
	SYS_PAGE_READ,
	SYS_PAGE_READ_WRITE,
	SYS_PAGE_READ_EXECUTE,
} sys_page_access;

// Reserves address space for at least bytes, rounded up to the allocation granularity. The pages have no access until
// they are committed. *out is the whole reservation, which sys_pages_release takes back.
dd_status sys_pages_reserve(size_t bytes, dd_slice_u8* out, dd_error* error);
// Commits pages of a reservation: backs them and gives them access. Committing pages already committed is allowed.
dd_status sys_pages_commit(dd_slice_u8 pages, sys_page_access access, dd_error* error);
// Changes the access of committed pages. Their contents are kept.
dd_status sys_pages_protect(dd_slice_u8 pages, sys_page_access access, dd_error* error);
// Gives back the memory behind committed pages and removes their access. The address space stays reserved.
dd_status sys_pages_decommit(dd_slice_u8 pages, dd_error* error);
// Frees a whole reservation as sys_pages_reserve returned it. Its pages must not be used afterwards.
dd_status sys_pages_release(dd_slice_u8 reservation, dd_error* error);
// Makes code written to code visible to instruction fetch on this CPU, before it is executed. Needed after publishing
// generated code; a no-op where the instruction cache is coherent with stores.
void sys_icache_flush(dd_view_u8 code);

#ifdef __cplusplus
}
#endif

#endif

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system's heap as the allocator an application may pass as its own (heap.h). This is the one file in sys
// that calls the C runtime's allocator, and it is listed beside the alloc-sites test for that reason: it is the
// application's door to the heap, which every library and layer is handed rather than having one of its own.

#include "sys_internal.h"

#include "libdesktop/base/check.h"

#include <stdint.h>
#include <stdlib.h>

// A debug build puts the block's size in a header before it, and a free that names another size is the caller's bug. The
// header is 16 bytes, the alignment malloc gives on every platform built for, so the block keeps it.
#ifndef NDEBUG
#define SYS_HEAP_HEADER ((size_t)16)
#else
#define SYS_HEAP_HEADER 0
#endif

// The counts, kept with sys's atomics so that any thread may allocate.
static uintptr_t g_live_bytes;
static uintptr_t g_live_count;
static uintptr_t g_peak_bytes;
static uintptr_t g_refused;

static void* sys_heap_alloc(void* ctx, size_t size)
{
	uintptr_t live;
	uintptr_t peak;
	void* p;
	(void)ctx;
	// malloc may answer null for 0 bytes; a byte is asked for instead, so a block of none can still be freed.
	if (size > SIZE_MAX - SYS_HEAP_HEADER - 1)
	{
		(void)sys_atomic_add_uptr(&g_refused, 1);
		return NULL;
	}
	p = malloc(SYS_HEAP_HEADER + (size != 0 ? size : 1));
	if (p == NULL)
	{
		(void)sys_atomic_add_uptr(&g_refused, 1);
		return NULL;
	}
#ifndef NDEBUG
	*(size_t*)p = size;
	p = (unsigned char*)p + SYS_HEAP_HEADER;
#endif
	live = sys_atomic_add_uptr(&g_live_bytes, (uintptr_t)size) + (uintptr_t)size;
	(void)sys_atomic_add_uptr(&g_live_count, 1);
	peak = sys_atomic_load_uptr(&g_peak_bytes);
	while (live > peak && !sys_atomic_compare_exchange_uptr(&g_peak_bytes, &peak, live))
	{
	}
	return p;
}

static void sys_heap_free(void* ctx, void* p, size_t size)
{
	(void)ctx;
	if (p == NULL)
	{
		return;
	}
#ifndef NDEBUG
	p = (unsigned char*)p - SYS_HEAP_HEADER;
	LD_CHECK(*(const size_t*)p == size);
#endif
	free(p);
	(void)sys_atomic_add_uptr(&g_live_bytes, (uintptr_t)0 - (uintptr_t)size);
	(void)sys_atomic_add_uptr(&g_live_count, UINTPTR_MAX);
}

static const dd_allocator g_heap = {sys_heap_alloc, sys_heap_free, NULL};

const dd_allocator* sys_heap_allocator(void)
{
	return &g_heap;
}

sys_heap_usage sys_heap_usage_now(void)
{
	sys_heap_usage usage;
	usage.live_bytes = (uint64_t)sys_atomic_load_uptr(&g_live_bytes);
	usage.live_count = (uint64_t)sys_atomic_load_uptr(&g_live_count);
	usage.peak_bytes = (uint64_t)sys_atomic_load_uptr(&g_peak_bytes);
	usage.refused = (uint64_t)sys_atomic_load_uptr(&g_refused);
	return usage;
}

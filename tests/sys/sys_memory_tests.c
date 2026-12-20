// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys's memory - page sizes, reserving and committing pages, protecting them and giving them back, the
// instruction-cache flush, the scratch a call is given and gives back, and the heap sys offers an application as its
// allocator.

#include "sys_tests.h"

static void memory_page_sizes(dd_test* t)
{
	const size_t page = sys_page_size();
	const size_t granularity = sys_allocation_granularity();
	DD_EXPECT(t, page >= 4096 && (page & (page - 1)) == 0);
	DD_EXPECT(t, granularity >= page && (granularity & (granularity - 1)) == 0);
}

static void memory_pages(dd_test* t)
{
	dd_error error;
	dd_slice_u8 reservation = {NULL, 0};
	dd_slice_u8 pages;
	const size_t page = sys_page_size();
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_pages_reserve(1000000, &reservation, &error)))
	{
		return;
	}
	DD_EXPECT(t, reservation.len >= 1000000 && reservation.len % sys_allocation_granularity() == 0);
	pages = dd_slice_u8_make(reservation.p, page * 4);
	if (DD_EXPECT(t, pages.p != NULL && pages.len >= 2) &&
	    DD_EXPECT_OK(t, sys_pages_commit(pages, SYS_PAGE_READ_WRITE, &error)))
	{
		for (size_t i = 0; i < pages.len; ++i)
		{
			pages.p[i] = (uint8_t)(i * 7);
		}
		DD_EXPECT_OK(t, sys_pages_protect(pages, SYS_PAGE_READ, &error));
		DD_EXPECT_EQ_U64(t, 7, pages.p[1]);
		DD_EXPECT_OK(t, sys_pages_protect(pages, SYS_PAGE_READ_WRITE, &error));
		DD_EXPECT_OK(t, sys_pages_decommit(pages, &error));
		DD_EXPECT_OK(t, sys_pages_commit(pages, SYS_PAGE_READ_EXECUTE, &error));
	}
	DD_EXPECT_OK(t, sys_pages_release(reservation, &error));
}

static void memory_pages_refused(dd_test* t)
{
	dd_error error;
	dd_slice_u8 reservation = {NULL, 0};
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_pages_reserve(0, &reservation, &error));
	if (!DD_EXPECT_OK(t, sys_pages_reserve(sys_page_size(), &reservation, &error)))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_pages_commit(dd_slice_u8_make(reservation.p, sys_page_size() - 1), SYS_PAGE_READ_WRITE,
	                                  &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_pages_commit(dd_slice_u8_make(reservation.p + 1, sys_page_size()), SYS_PAGE_READ_WRITE,
	                                  &error));
	DD_EXPECT_OK(t, sys_pages_release(reservation, &error));
}

static void memory_icache_flush(dd_test* t)
{
	uint8_t code[64];
	bool unchanged = true;
	for (size_t i = 0; i < sizeof code; ++i)
	{
		code[i] = (uint8_t)i;
	}
	sys_icache_flush(dd_view_u8_make(code, sizeof code));
	sys_icache_flush(dd_view_u8_make(NULL, 0));
	for (size_t i = 0; i < sizeof code; ++i)
	{
		unchanged = unchanged && code[i] == (uint8_t)i;
	}
	DD_EXPECT(t, unchanged);
}

static void memory_fixed_scratch(dd_test* t)
{
	enum
	{
		BLOCK = 64 * 1024
	};
	uint8_t* block = (uint8_t*)dd_alloc(t->alloc, BLOCK);
	uint8_t tiny[32];
	dd_arena arena;
	dd_arena small;
	dd_arena_mark mark;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* environment = NULL;
	const dd_block* refused = NULL;
	dd_error error;
	if (!DD_EXPECT(t, block != NULL))
	{
		return;
	}
	memset(&error, 0, sizeof error);
	dd_arena_init(&arena, dd_slice_u8_make(block, BLOCK));
	mark = dd_arena_save(&arena);
	if (DD_EXPECT_OK(t, sys_environment(&arena, &pack, &environment, &error)))
	{
		DD_EXPECT(t, environment != NULL && arena.used == mark.used);
		dd_block_free(environment, t->alloc);
	}
	dd_arena_init(&small, dd_slice_u8_make(tiny, sizeof tiny));
	pack = dd_pack_alloc(t->alloc);
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, sys_environment(&small, &pack, &refused, &error));
	DD_EXPECT(t, refused == NULL);
	dd_free(t->alloc, block, BLOCK);
}

static void memory_growable_scratch(dd_test* t)
{
	dd_arena arena;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* environment = NULL;
	size_t count = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&arena, t->alloc, 256);
	if (DD_EXPECT_OK(t, sys_environment(&arena, &pack, &environment, &error)))
	{
		DD_EXPECT(t, sys_environment_vars(environment, &count) != NULL && count > 0);
		dd_block_free(environment, t->alloc);
	}
	dd_arena_free(&arena);
}

static void memory_heap(dd_test* t)
{
	const dd_allocator* heap = sys_heap_allocator();
	const sys_heap_usage before = sys_heap_usage_now();
	sys_heap_usage during;
	sys_heap_usage after;
	uint8_t* a = (uint8_t*)dd_alloc(heap, 1000);
	uint8_t* b = (uint8_t*)dd_alloc(heap, 24);
	uint8_t* none = (uint8_t*)dd_alloc(heap, 0);
	if (!DD_EXPECT(t, a != NULL && b != NULL))
	{
		dd_free(heap, a, 1000);
		dd_free(heap, b, 24);
		dd_free(heap, none, 0);
		return;
	}
	DD_EXPECT(t, ((uintptr_t)a & 7) == 0 && ((uintptr_t)b & 7) == 0);
	memset(a, 1, 1000);
	memset(b, 2, 24);
	during = sys_heap_usage_now();
	DD_EXPECT(t, during.live_bytes >= before.live_bytes + 1024);
	DD_EXPECT(t, during.live_count >= before.live_count + 2);
	DD_EXPECT(t, during.peak_bytes >= during.live_bytes);
	dd_free(heap, a, 1000);
	dd_free(heap, b, 24);
	dd_free(heap, none, 0);
	after = sys_heap_usage_now();
	DD_EXPECT_EQ_U64(t, before.live_bytes, after.live_bytes);
	DD_EXPECT_EQ_U64(t, before.live_count, after.live_count);
}

static const dd_test_case memory_cases[] = {
	{"page_sizes", memory_page_sizes},
	{"pages", memory_pages},
	{"pages_refused", memory_pages_refused},
	{"icache_flush", memory_icache_flush},
	{"fixed_scratch", memory_fixed_scratch},
	{"growable_scratch", memory_growable_scratch},
	{"heap", memory_heap},
};

const dd_test_suite sys_memory_suite = {"memory", memory_cases, sizeof memory_cases / sizeof memory_cases[0]};

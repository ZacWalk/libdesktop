// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the packed kinds' suite: text, bytes and paths, each made into the caller's buffer, refused with the size
// needed where it does not fit, made from the caller's allocator and given back with dd_block_free, read back from a
// copy through its check, refused when damaged or of another kind, and made with each of its allocations refused in
// turn.

#include "platform_tests.h"

#include <string.h>

/* An aligned buffer for a pack into the caller's memory. */
typedef union aligned_buffer
{
	uint64_t align;
	uint8_t bytes[1024];
} aligned_buffer;

static dd_view_u8 block_bytes(const dd_block* block)
{
	return dd_view_u8_make((const uint8_t*)block, block->size);
}

/* ---- Text ------------------------------------------------------------------------------------------------------- */

static void test_text_into_the_callers_buffer(dd_test* t)
{
	aligned_buffer buffer;
	dd_pack pack = dd_pack_into(dd_slice_u8_make(buffer.bytes, sizeof buffer.bytes));
	const pf_text_block* block = NULL;
	DD_EXPECT_OK(t, pf_text_pack(dd_string_cstr("Clipboard \xC3\xA9 \xE2\x9C\x93"), &pack, &block));
	if (!DD_EXPECT(t, block != NULL))
	{
		return;
	}
	DD_EXPECT(t, (const uint8_t*)block == buffer.bytes);
	DD_EXPECT(t, !pack.allocated);
	DD_EXPECT_EQ_U64(t, block->header.size, pack.needed);
	DD_EXPECT_EQ_U64(t, PF_TEXT_MAGIC, block->header.magic);
	DD_EXPECT_STR(t, "Clipboard \xC3\xA9 \xE2\x9C\x93", pf_text_string(block));
	/* A copy, read back through its check: it refers only inside itself. */
	aligned_buffer copy;
	memcpy(copy.bytes, block, block->header.size);
	const pf_text_block* again = pf_text_check(dd_view_u8_make(copy.bytes, block->header.size));
	if (DD_EXPECT(t, again != NULL))
	{
		DD_EXPECT_STR(t, "Clipboard \xC3\xA9 \xE2\x9C\x93", pf_text_string(again));
	}
	/* The empty text is a block too. */
	dd_pack empty_pack = dd_pack_into(dd_slice_u8_make(buffer.bytes, sizeof buffer.bytes));
	const pf_text_block* empty = NULL;
	DD_EXPECT_OK(t, pf_text_pack(dd_string_make(NULL, 0), &empty_pack, &empty));
	if (DD_EXPECT(t, empty != NULL))
	{
		DD_EXPECT_EQ_U64(t, 0, pf_text_string(empty).len);
	}
}

static void test_text_too_small_says_what_it_needs(dd_test* t)
{
	aligned_buffer buffer;
	dd_pack pack = dd_pack_into(dd_slice_u8_make(buffer.bytes, 8));
	const pf_text_block* block = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, pf_text_pack(dd_string_cstr("more than eight bytes"), &pack, &block));
	DD_EXPECT(t, block == NULL);
	DD_EXPECT(t, pack.needed > 8);
	/* That size is enough. */
	dd_pack exact = dd_pack_into(dd_slice_u8_make(buffer.bytes, pack.needed));
	DD_EXPECT_OK(t, pf_text_pack(dd_string_cstr("more than eight bytes"), &exact, &block));
	DD_EXPECT(t, block != NULL);
}

static void test_text_from_the_allocator(dd_test* t)
{
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_text_block* block = NULL;
	DD_EXPECT_OK(t, pf_text_pack(dd_string_cstr("from the allocator"), &pack, &block));
	if (!DD_EXPECT(t, block != NULL))
	{
		return;
	}
	DD_EXPECT(t, pack.allocated);
	DD_EXPECT_EQ_U64(t, 1, t->tally.live_count);
	DD_EXPECT_STR(t, "from the allocator", pf_text_string(block));
	dd_block_free(&block->header, t->alloc);
	DD_EXPECT_EQ_U64(t, 0, t->tally.live_count);
}

static dd_status pack_text(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	dd_pack pack = dd_pack_alloc(alloc);
	const pf_text_block* block = NULL;
	const dd_status status = pf_text_pack(dd_string_cstr("refused in turn"), &pack, &block);
	if (status == DD_OK)
	{
		dd_block_free(&block->header, alloc);
	}
	return status;
}

static void test_text_refused(dd_test* t)
{
	dd_test_refuse_each(t, pack_text, NULL);
}

/* ---- Bytes ------------------------------------------------------------------------------------------------------ */

static void test_bytes_round_trip(dd_test* t)
{
	static const uint8_t png[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0, 1, 2, 3};
	aligned_buffer buffer;
	dd_pack pack = dd_pack_into(dd_slice_u8_make(buffer.bytes, sizeof buffer.bytes));
	const pf_bytes_block* block = NULL;
	DD_EXPECT_OK(t, pf_bytes_pack(dd_view_u8_make(png, sizeof png), &pack, &block));
	if (!DD_EXPECT(t, block != NULL))
	{
		return;
	}
	DD_EXPECT_BYTES(t, dd_view_u8_make(png, sizeof png), pf_bytes_view(block));
	DD_EXPECT(t, pf_bytes_check(block_bytes(&block->header)) != NULL);
	/* A text block is not a bytes block, nor the other way round. */
	DD_EXPECT(t, pf_text_check(block_bytes(&block->header)) == NULL);
	dd_pack small = dd_pack_into(dd_slice_u8_make(buffer.bytes, 4));
	const pf_bytes_block* none = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, pf_bytes_pack(dd_view_u8_make(png, sizeof png), &small, &none));
	DD_EXPECT(t, none == NULL);
	DD_EXPECT(t, small.needed >= sizeof png);
}

static dd_status pack_bytes(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	static const uint8_t bytes[] = {1, 2, 3, 4, 5};
	dd_pack pack = dd_pack_alloc(alloc);
	const pf_bytes_block* block = NULL;
	const dd_status status = pf_bytes_pack(dd_view_u8_make(bytes, sizeof bytes), &pack, &block);
	if (status == DD_OK)
	{
		dd_block_free(&block->header, alloc);
	}
	return status;
}

static void test_bytes_refused(dd_test* t)
{
	dd_test_refuse_each(t, pack_bytes, NULL);
}

/* ---- Paths ------------------------------------------------------------------------------------------------------ */

static const dd_string two_files[] = {DD_STR("C:\\one.txt"), DD_STR("C:\\services\\\xC3\xA9t\xC3\xA9.txt")};

static void test_paths_round_trip(dd_test* t)
{
	dd_view_string items;
	items.p = two_files;
	items.len = 2;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const pf_paths_block* block = NULL;
	DD_EXPECT_OK(t, pf_paths_pack(items, PF_PATHS_FILES, PF_PATHS_MOVE, 2, PF_DROP_MOVE, &pack, &block));
	if (!DD_EXPECT(t, block != NULL))
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 2, pf_paths_count(block));
	DD_EXPECT_STR(t, "C:\\one.txt", pf_paths_at(block, 0));
	DD_EXPECT_STR(t, "C:\\services\\\xC3\xA9t\xC3\xA9.txt", pf_paths_at(block, 1));
	DD_EXPECT_EQ_U64(t, 0, pf_paths_at(block, 2).len);
	DD_EXPECT_EQ_U64(t, PF_PATHS_FILES, block->kind);
	DD_EXPECT_EQ_U64(t, PF_PATHS_MOVE, block->flags);
	DD_EXPECT_EQ_U64(t, 2, block->filter);
	DD_EXPECT_EQ_U64(t, PF_DROP_MOVE, block->effect);
	/* Read back from a copy, and refused once damaged: a ref past the block's end. */
	aligned_buffer copy;
	if (DD_EXPECT(t, block->header.size <= sizeof copy.bytes))
	{
		memcpy(copy.bytes, block, block->header.size);
		DD_EXPECT(t, pf_paths_check(dd_view_u8_make(copy.bytes, block->header.size)) != NULL);
		DD_EXPECT(t, pf_paths_check(dd_view_u8_make(copy.bytes, block->header.size - 1)) == NULL);
		pf_paths_block* damaged = (pf_paths_block*)(void*)copy.bytes;
		damaged->header.magic ^= 1u;
		DD_EXPECT(t, pf_paths_check(dd_view_u8_make(copy.bytes, block->header.size)) == NULL);
	}
	dd_block_free(&block->header, t->alloc);
}

static void test_no_paths_is_a_block(dd_test* t)
{
	dd_view_string none;
	none.p = NULL;
	none.len = 0;
	aligned_buffer buffer;
	dd_pack pack = dd_pack_into(dd_slice_u8_make(buffer.bytes, sizeof buffer.bytes));
	const pf_paths_block* block = NULL;
	DD_EXPECT_OK(t, pf_paths_pack(none, PF_PATHS_FILES, PF_PATHS_CANCELLED, 0, 0, &pack, &block));
	if (DD_EXPECT(t, block != NULL))
	{
		DD_EXPECT_EQ_U64(t, 0, pf_paths_count(block));
		DD_EXPECT_EQ_U64(t, PF_PATHS_CANCELLED, block->flags);
	}
	/* Nothing to read from what is not a block at all. */
	static const uint8_t junk[16] = {1, 2, 3};
	DD_EXPECT(t, pf_paths_check(dd_view_u8_make(junk, sizeof junk)) == NULL);
	DD_EXPECT(t, pf_paths_check(dd_view_u8_make(NULL, 0)) == NULL);
	DD_EXPECT_EQ_U64(t, 0, pf_paths_count(NULL));
}

static dd_status pack_paths(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	dd_view_string items;
	items.p = two_files;
	items.len = 2;
	dd_pack pack = dd_pack_alloc(alloc);
	const pf_paths_block* block = NULL;
	const dd_status status = pf_paths_pack(items, PF_PATHS_FILES, 0, 0, 0, &pack, &block);
	if (status == DD_OK)
	{
		dd_block_free(&block->header, alloc);
	}
	return status;
}

static void test_paths_refused(dd_test* t)
{
	dd_test_refuse_each(t, pack_paths, NULL);
}

/* ---- A run, refused each allocation in turn ---------------------------------------------------------------------- */

/* A run begun with its allocator refusing one allocation in turn, and a window opened in it, never leaves anything
   live: a refusal at the start fails pf_begin with nothing made, and one later fails what asked, or is a failure the
   run carries on past, which its end gives back. */
static void test_a_run_refused_each_allocation_leaves_nothing(dd_test* t)
{
	uint64_t asked = 0;
	{
		pt_fixture f;
		pt_init(&f, t);
		const uint64_t before = t->tally.asked;
		if (!DD_EXPECT_OK(t, pt_begin(&f, NULL)))
		{
			return;
		}
		pf_window_desc desc;
		memset(&desc, 0, sizeof desc);
		desc.size.width = 200;
		desc.size.height = 120;
		desc.min_size = desc.size;
		DD_EXPECT_OK(t, pt_open_desc(&f, PT_MAIN, &desc));
		(void)pf_pump(0);
		(void)pt_end(&f);
		asked = t->tally.asked - before;
	}
	DD_EXPECT(t, asked != 0);
	DD_EXPECT_EQ_U64(t, 0, t->tally.live_count);
	const uint64_t step = asked > 256 ? asked / 128 : 1;
	for (uint64_t n = 1; n <= asked; n += step)
	{
		pt_fixture f;
		pt_init(&f, t);
		dd_tally_refuse_nth(&t->tally, n);
		if (pt_begin(&f, NULL) == DD_OK)
		{
			pf_window_desc desc;
			memset(&desc, 0, sizeof desc);
			desc.size.width = 200;
			desc.size.height = 120;
			desc.min_size = desc.size;
			(void)pt_open_desc(&f, PT_MAIN, &desc);
			(void)pf_pump(0);
			(void)pt_end(&f);
		}
		t->tally.refuse_at = 0;
		if (!DD_EXPECT_EQ_U64(t, 0, t->tally.live_count))
		{
			return;
		}
	}
}

static const dd_test_case cases[] = {
	{"text_into_buffer", test_text_into_the_callers_buffer},
	{"text_too_small", test_text_too_small_says_what_it_needs},
	{"text_from_allocator", test_text_from_the_allocator},
	{"text_refused", test_text_refused},
	{"bytes_round_trip", test_bytes_round_trip},
	{"bytes_refused", test_bytes_refused},
	{"paths_round_trip", test_paths_round_trip},
	{"no_paths", test_no_paths_is_a_block},
	{"paths_refused", test_paths_refused},
	{"run_refused_each", test_a_run_refused_each_allocation_leaves_nothing},
};

const dd_test_suite pt_data_suite = {"platform_data", cases, sizeof cases / sizeof cases[0]};

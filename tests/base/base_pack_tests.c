// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: dd.h's packed results - a result laid out by one layout function, packed into the caller's buffer, refused
// as too small, or allocated; read back through the resolvers, which answer empty for anything outside the block; and
// checked when a copy is read back from a cache.

#include "base_tests.h"

#include <string.h>

enum
{
	TEST_MAGIC = 0x74736574,
	TEST_VERSION = 3
};

typedef struct test_entry
{
	uint64_t size;
	dd_ref name;
	uint32_t kind;
	uint32_t pad;
} test_entry;

typedef struct test_result
{
	dd_block header;
	dd_ref title;
	dd_span entries;
} test_result;

typedef struct test_draft
{
	const char* title;
	const char* const* names;
	size_t count;
} test_draft;

static void test_layout(dd_packer* p, const void* d)
{
	const test_draft* draft = (const test_draft*)d;
	dd_ref self = dd_pack_space(p, sizeof(test_result), 8);
	dd_span entries = dd_pack_array(p, draft->count, sizeof(test_entry), 8);
	test_result* r = (test_result*)dd_packer_at(p, self);
	test_entry* e = (test_entry*)dd_packer_records(p, entries);
	dd_ref title = dd_pack_string(p, dd_string_cstr(draft->title));
	size_t i;
	for (i = 0; i < draft->count; ++i)
	{
		dd_ref name = dd_pack_string(p, dd_string_cstr(draft->names[i]));
		if (e != NULL)
		{
			e[i].size = (uint64_t)(i + 1) * 100u;
			e[i].name = name;
			e[i].kind = (uint32_t)i;
		}
	}
	if (r != NULL)
	{
		r->title = title;
		r->entries = entries;
	}
}

static const char* const test_names[] = {"one", "two", "three"};
static test_draft draft = {"files", test_names, 3};

static void expect_result(dd_test* t, const dd_block* b)
{
	const test_result* r = (const test_result*)b;
	size_t count = 0;
	const test_entry* e = (const test_entry*)dd_block_array(b, r->entries, sizeof(test_entry), 8, &count);
	DD_EXPECT_EQ_U64(t, TEST_MAGIC, b->magic);
	DD_EXPECT_EQ_U64(t, TEST_VERSION, b->version);
	DD_EXPECT_STR(t, "files", dd_block_string(b, r->title));
	if (!DD_EXPECT_EQ_U64(t, 3, count))
	{
		return;
	}
	DD_EXPECT_STR(t, "three", dd_block_string(b, e[2].name));
	DD_EXPECT_EQ_U64(t, 300, e[2].size);
}

static void results_pack_into_the_callers_buffer(dd_test* t)
{
	uint64_t storage[64];
	dd_pack pack = dd_pack_into(dd_slice_of(storage, sizeof storage));
	const dd_block* b = NULL;
	pack.tag = 42;
	if (!DD_EXPECT_OK(t, dd_pack_make(test_layout, &draft, TEST_MAGIC, TEST_VERSION, &pack, &b)))
	{
		return;
	}
	DD_EXPECT(t, (const void*)b == (const void*)storage);
	DD_EXPECT(t, !pack.allocated);
	DD_EXPECT_EQ_U64(t, b->size, pack.needed);
	DD_EXPECT_EQ_U64(t, 42, b->tag);
	expect_result(t, b);
	DD_EXPECT_EQ_U64(t, 0, t->tally.live_count);
}

static void too_small_a_buffer_says_how_much_is_needed(dd_test* t)
{
	uint64_t storage[2];
	dd_pack pack = dd_pack_into(dd_slice_of(storage, sizeof storage));
	const dd_block* b = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, dd_pack_make(test_layout, &draft, TEST_MAGIC, TEST_VERSION, &pack, &b));
	DD_EXPECT(t, b == NULL);
	DD_EXPECT(t, pack.needed > sizeof storage);
}

static void results_fall_back_to_the_allocator(dd_test* t)
{
	uint64_t storage[2];
	dd_pack pack = dd_pack_into(dd_slice_of(storage, sizeof storage));
	const dd_block* b = NULL;
	pack.alloc = t->alloc;
	if (!DD_EXPECT_OK(t, dd_pack_make(test_layout, &draft, TEST_MAGIC, TEST_VERSION, &pack, &b)))
	{
		return;
	}
	DD_EXPECT(t, pack.allocated);
	DD_EXPECT_EQ_U64(t, 1, t->tally.live_count);
	expect_result(t, b);
	dd_block_free(b, t->alloc);
}

static dd_status pack_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	dd_pack pack = dd_pack_alloc(alloc);
	const dd_block* b = NULL;
	dd_status s = dd_pack_make(test_layout, ctx, TEST_MAGIC, TEST_VERSION, &pack, &b);
	(void)t;
	if (s == DD_OK)
	{
		dd_block_free(b, alloc);
	}
	return s;
}

static void packing_fails_cleanly_when_refused(dd_test* t)
{
	dd_test_refuse_each(t, pack_with, &draft);
}

static void copies_read_back_only_when_they_are_whole(dd_test* t)
{
	uint64_t storage[64];
	uint64_t copy[64];
	dd_pack pack = dd_pack_into(dd_slice_of(storage, sizeof storage));
	const dd_block* b = NULL;
	const dd_block* back;
	if (!DD_EXPECT_OK(t, dd_pack_make(test_layout, &draft, TEST_MAGIC, TEST_VERSION, &pack, &b)))
	{
		return;
	}
	memcpy(copy, storage, b->size);
	back = dd_block_check(dd_view_u8_make((const uint8_t*)copy, b->size), TEST_MAGIC, TEST_VERSION);
	if (DD_EXPECT(t, back != NULL))
	{
		expect_result(t, back);
	}
	DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)copy, b->size - 1), TEST_MAGIC, TEST_VERSION) == NULL);
	DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)copy, b->size), TEST_MAGIC, TEST_VERSION + 1) == NULL);
	DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)copy + 1, 16), TEST_MAGIC, TEST_VERSION) == NULL);
}

static void resolvers_answer_empty_outside_the_block(dd_test* t)
{
	uint64_t storage[64];
	dd_pack pack = dd_pack_into(dd_slice_of(storage, sizeof storage));
	const dd_block* b = NULL;
	dd_ref outside;
	dd_span past;
	size_t count = 7;
	if (!DD_EXPECT_OK(t, dd_pack_make(test_layout, &draft, TEST_MAGIC, TEST_VERSION, &pack, &b)))
	{
		return;
	}
	outside.off = b->size - 2;
	outside.len = 4;
	DD_EXPECT_EQ_U64(t, 0, dd_block_bytes(b, outside).len);
	DD_EXPECT_EQ_U64(t, 0, dd_block_string(b, outside).len);
	past.off = 8;
	past.count = UINT32_MAX;
	DD_EXPECT(t, dd_block_array(b, past, sizeof(test_entry), 8, &count) == NULL && count == 0);
	past.off = 9;
	past.count = 1;
	DD_EXPECT(t, dd_block_array(b, past, sizeof(test_entry), 8, &count) == NULL);
}

static void layout_disagreement(dd_packer* p, const void* d)
{
	/* measures 24 bytes, then writes 32: a layout that depends on whether it is writing */
	(void)d;
	(void)dd_pack_space(p, sizeof(dd_block), 8);
	(void)dd_pack_space(p, p->base == NULL ? 8 : 16, 8);
}

static void a_layout_that_disagrees_is_refused(dd_test* t)
{
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* b = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, dd_pack_make(layout_disagreement, NULL, 1, 1, &pack, &b));
	DD_EXPECT(t, b == NULL && !pack.allocated);
	DD_EXPECT_EQ_U64(t, 0, t->tally.live_count);
}

static void layout_text_first(dd_packer* p, const void* d)
{
	(void)d;
	(void)dd_pack_string(p, dd_string_cstr("not a header"));
}

static void a_layout_without_a_leading_result_is_refused(dd_test* t)
{
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* b = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, dd_pack_make(layout_text_first, NULL, 1, 1, &pack, &b));
	DD_EXPECT(t, b == NULL && !pack.allocated);
	DD_EXPECT_EQ_U64(t, 0, t->tally.live_count);
}

static void empty_strings_resolve_to_their_terminator(dd_test* t)
{
	const test_draft empty = {"", test_names, 0};
	uint64_t storage[64];
	dd_pack pack = dd_pack_into(dd_slice_of(storage, sizeof storage));
	const dd_block* b = NULL;
	if (!DD_EXPECT_OK(t, dd_pack_make(test_layout, &empty, TEST_MAGIC, TEST_VERSION, &pack, &b)))
	{
		return;
	}
	const test_result* result = (const test_result*)b;
	const dd_string text = dd_block_string(b, result->title);
	DD_EXPECT_EQ_U64(t, 0, text.len);
	DD_EXPECT(t, text.p != NULL && text.p[0] == 0);
}

static const dd_test_case pack_cases[] = {
	{"results_pack_into_the_callers_buffer", results_pack_into_the_callers_buffer},
	{"too_small_a_buffer_says_how_much_is_needed", too_small_a_buffer_says_how_much_is_needed},
	{"results_fall_back_to_the_allocator", results_fall_back_to_the_allocator},
	{"packing_fails_cleanly_when_refused", packing_fails_cleanly_when_refused},
	{"copies_read_back_only_when_they_are_whole", copies_read_back_only_when_they_are_whole},
	{"resolvers_answer_empty_outside_the_block", resolvers_answer_empty_outside_the_block},
	{"a_layout_that_disagrees_is_refused", a_layout_that_disagrees_is_refused},
	{"a_layout_without_a_leading_result_is_refused", a_layout_without_a_leading_result_is_refused},
	{"empty_strings_resolve_to_their_terminator", empty_strings_resolve_to_their_terminator},
};

const dd_test_suite base_pack_suite = {"base.pack", pack_cases, sizeof pack_cases / sizeof pack_cases[0]};

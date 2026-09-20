// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: values - dd.h's checked arithmetic, literals in static tables and descriptors, the statuses and their names,
// the error's cut at a character's boundary - and the bounded reader and writer.

#include "base_tests.h"

#include <string.h>

typedef struct test_command
{
	dd_string name;
	dd_string text;
	uint32_t action;
} test_command;

static const test_command commands[] = {
	{DD_STR("file_open"), DD_STR("&Open..."), 1},
	{DD_STR("file_save"), DD_STR("&Save"), 2},
	{DD_STR(""), DD_STR("Nameless"), 3},
};

/* The largest size_t, returned by a call so that no test branches on a constant. */
static size_t largest_size(void)
{
	return SIZE_MAX;
}

static void sizes_add_and_multiply(dd_test* t)
{
	const size_t largest = largest_size();
	size_t out = 0;
	DD_EXPECT(t, dd_add_size(2, 3, &out) && out == 5);
	DD_EXPECT(t, !dd_add_size(largest, 1, &out));
	DD_EXPECT(t, dd_mul_size(6, 7, &out) && out == 42);
	DD_EXPECT(t, dd_mul_size(0, largest, &out) && out == 0);
	DD_EXPECT(t, !dd_mul_size(largest / 2 + 1, 2, &out));
	out = 7;
	DD_EXPECT(t, dd_align_size(9, 8, &out) && out == 16);
	DD_EXPECT(t, dd_align_size(16, 8, &out) && out == 16);
	DD_EXPECT(t, !dd_align_size(9, 6, &out));
	DD_EXPECT(t, !dd_align_size(largest, 8, &out));
}

static void sizes_narrow_only_when_they_fit(dd_test* t)
{
	uint32_t narrow = 0;
	DD_EXPECT(t, dd_size_to_u32(UINT32_MAX, &narrow) && narrow == UINT32_MAX);
	DD_EXPECT(t, (largest_size() <= UINT32_MAX) == dd_size_to_u32(largest_size(), &narrow));
}

static void literals_stand_in_tables_and_descriptors(dd_test* t)
{
	const test_command local = {.name = DD_STR("local"), .text = DD_STR("Local text"), .action = 9};
	DD_EXPECT_STR(t, "file_open", commands[0].name);
	DD_EXPECT_STR(t, "&Open...", commands[0].text);
	DD_EXPECT_EQ_U64(t, 2, commands[1].action);
	DD_EXPECT(t, commands[2].name.len == 0);
	DD_EXPECT_STR(t, "local", local.name);
	DD_EXPECT_STR(t, "Local text", local.text);
	DD_EXPECT_STR(t, "abc", dd_string_cstr("abc"));
	DD_EXPECT(t, dd_string_cstr(NULL).len == 0);
	DD_EXPECT(t, dd_string_eq(dd_string_cstr("same"), (dd_string)DD_STR("same")));
	DD_EXPECT(t, !dd_string_eq(dd_string_cstr("same"), (dd_string)DD_STR("sam")));
}

static void statuses_have_distinct_names(dd_test* t)
{
	uint32_t i;
	uint32_t j;
	DD_EXPECT_STR(t, "ok", dd_status_name(DD_OK));
	DD_EXPECT_STR(t, "too small", dd_status_name(DD_TOO_SMALL));
	DD_EXPECT_STR(t, "unknown status", dd_status_name((dd_status)99));
	for (i = 0; i < (uint32_t)DD_STATUS_COUNT; ++i)
	{
		dd_string a = dd_status_name((dd_status)i);
		DD_EXPECT(t, a.len != 0 && !dd_string_eq(a, dd_string_cstr("unknown status")));
		for (j = i + 1; j < (uint32_t)DD_STATUS_COUNT; ++j)
		{
			DD_EXPECT(t, !dd_string_eq(a, dd_status_name((dd_status)j)));
		}
	}
	DD_EXPECT_STATUS(t, DD_TIMEOUT, dd_status_from_u32((uint32_t)DD_TIMEOUT));
	DD_EXPECT_STATUS(t, DD_MALFORMED, dd_status_from_u32((uint32_t)DD_STATUS_COUNT));
}

static void errors_say_why_and_cut_at_a_character(dd_test* t)
{
	dd_error e;
	char long_text[400];
	size_t i;
	DD_EXPECT_STATUS(t, DD_IO, dd_fail(NULL, DD_IO, dd_string_cstr("ignored")));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, dd_fail(&e, DD_NOT_FOUND, dd_string_cstr("no such file")));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, e.status);
	DD_EXPECT_STR(t, "no such file", dd_string_cstr(e.text));
	/* 254 bytes of 'a', then a two-byte character that would straddle the 255-byte cut */
	for (i = 0; i < 254; ++i)
	{
		long_text[i] = 'a';
	}
	memcpy(&long_text[254], "\xC3\xA9", 3);
	(void)dd_fail(&e, DD_MALFORMED, dd_string_cstr(long_text));
	DD_EXPECT_EQ_U64(t, 254, strlen(e.text));
}

static void readers_stay_failed_past_the_end(dd_test* t)
{
	static const uint8_t bytes[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
	dd_reader r = dd_reader_make(dd_view_u8_make(bytes, sizeof bytes));
	DD_EXPECT_EQ_U64(t, 0x0201, dd_read_u16le(&r));
	DD_EXPECT_EQ_U64(t, 0x0304, dd_read_u16be(&r));
	DD_EXPECT(t, !r.failed);
	DD_EXPECT_EQ_U64(t, 0, dd_read_u32le(&r));
	DD_EXPECT(t, r.failed);
	DD_EXPECT_EQ_U64(t, 0, dd_read_u8(&r));
	DD_EXPECT_EQ_U64(t, 0, dd_reader_left(&r));

	r = dd_reader_make(dd_view_u8_make(bytes, sizeof bytes));
	dd_read_seek(&r, 3);
	DD_EXPECT_EQ_U64(t, 0x04, dd_read_u8(&r));
	dd_read_skip(&r, 2);
	DD_EXPECT_EQ_U64(t, 0x07, dd_read_u8(&r));
	dd_read_seek(&r, 8);
	DD_EXPECT(t, r.failed);
}

static void readers_read_64_bits_either_way(dd_test* t)
{
	static const uint8_t bytes[] = {1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 5, 6, 7, 8};
	dd_reader r = dd_reader_make(dd_view_u8_make(bytes, sizeof bytes));
	DD_EXPECT_EQ_U64(t, UINT64_C(0x0807060504030201), dd_read_u64le(&r));
	DD_EXPECT_EQ_U64(t, UINT64_C(0x0102030405060708), dd_read_u64be(&r));
	DD_EXPECT(t, !r.failed);
}

static void empty_reads_do_not_make_null_pointers(dd_test* t)
{
	dd_reader r = dd_reader_make(dd_view_u8_make(NULL, 0));
	const dd_view_u8 empty = dd_read_bytes(&r, 0);
	DD_EXPECT(t, !r.failed);
	DD_EXPECT(t, empty.p == NULL && empty.len == 0);
	dd_read_skip(&r, 0);
	DD_EXPECT(t, !r.failed);
}

static void writers_fail_without_writing_once_full(dd_test* t)
{
	uint8_t out[6] = {0};
	dd_writer w = dd_writer_make(dd_slice_u8_make(out, sizeof out));
	dd_write_u16be(&w, 0x0102);
	dd_write_u32le(&w, 0x0A0B0C0D);
	DD_EXPECT(t, !w.failed);
	DD_EXPECT(t,
	          out[0] == 0x01 && out[1] == 0x02 && out[2] == 0x0D && out[3] == 0x0C && out[4] == 0x0B && out[5] == 0x0A);
	DD_EXPECT_EQ_U64(t, 6, dd_writer_written(&w).len);
	dd_write_u8(&w, 1);
	DD_EXPECT(t, w.failed && w.pos == 6);
}

static void writers_measure_what_they_were_asked(dd_test* t)
{
	dd_writer none = dd_writer_make(dd_slice_u8_make(NULL, 0));
	uint8_t small[2];
	dd_writer w = dd_writer_make(dd_slice_u8_make(small, sizeof small));
	dd_write_u32be(&none, 1);
	dd_write_u64le(&none, 2);
	DD_EXPECT(t, none.failed);
	DD_EXPECT_EQ_U64(t, 12, none.wanted);
	DD_EXPECT_EQ_U64(t, 0, none.pos);
	dd_write_u8(&w, 1);
	dd_write_u16le(&w, 2);
	dd_write_u8(&w, 3);
	DD_EXPECT_EQ_U64(t, 4, w.wanted);
	DD_EXPECT_EQ_U64(t, 1, w.pos);
}

static void typed_makers_normalise(dd_test* t)
{
	uint32_t values[2] = {7, 8};
	double weights[1] = {0.5};
	dd_string words[1] = {DD_STR("one")};
	DD_EXPECT(t, dd_view_u32_make(values, 2).len == 2 && dd_view_u32_make(NULL, 2).len == 0);
	DD_EXPECT(t, dd_slice_u32_make(values, 0).p == NULL);
	DD_EXPECT(t, dd_slice_u32_view(dd_slice_u32_make(values, 2)).p == values);
	DD_EXPECT(t, dd_view_f64_make(weights, 1).p[0] == 0.5);
	DD_EXPECT(t, dd_view_i64_make(NULL, 0).p == NULL);
	DD_EXPECT_STR(t, "one", dd_view_string_make(words, 1).p[0]);
	DD_EXPECT(t, dd_slice_string_make(words, 0).len == 0);
}

static void the_test_tally_rejects_unknown_frees_without_touching_them(dd_test* t)
{
	dd_tally tally;
	dd_tally_init(&tally);
	void* p = tally.alloc.alloc(tally.alloc.ctx, 4);
	DD_EXPECT(t, p != NULL);
	tally.alloc.free(tally.alloc.ctx, p, 3);
	DD_EXPECT_EQ_U64(t, 1, tally.bad_frees);
	DD_EXPECT_EQ_U64(t, 1, tally.live_count);
	// NOLINTNEXTLINE(clang-analyzer-unix.Malloc): the tally wrapper records this allocation's checked size.
	tally.alloc.free(tally.alloc.ctx, p, 4);
	DD_EXPECT_EQ_U64(t, 0, tally.live_count);
	DD_EXPECT_EQ_U64(t, 0, tally.live_bytes);
	// NOLINTNEXTLINE(clang-analyzer-unix.Malloc): this deliberate second call verifies the tally's bad-free guard.
	tally.alloc.free(tally.alloc.ctx, p, 4);
	// NOLINTNEXTLINE(clang-analyzer-unix.Malloc): the previous guarded free did release the wrapper's own allocation.
	DD_EXPECT_EQ_U64(t, 2, tally.bad_frees);
}

static void a_skip_does_not_replace_a_failure(dd_test* t)
{
	dd_test inner;
	memset(&inner, 0, sizeof inner);
	DD_EXPECT(t, !dd_test_failed_at(&inner, "fixture.c", 42, "the first failure"));
	dd_test_skip(&inner, "later skip");
	DD_EXPECT(t, !inner.skipped);
	DD_EXPECT(t, strstr(inner.message, "the first failure") != NULL);
	dd_test second;
	memset(&second, 0, sizeof second);
	dd_test_skip(&second, "no CPU here");
	DD_EXPECT(t, second.skipped);
	DD_EXPECT_STR(t, "no CPU here", dd_string_cstr(second.message));
}

typedef struct many_allocations
{
	void* blocks[600];
	uint32_t calls;
} many_allocations;

static dd_status allocate_many(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	many_allocations* many = (many_allocations*)ctx;
	(void)t;
	++many->calls;
	size_t count = 0;
	for (; count < sizeof many->blocks / sizeof many->blocks[0]; ++count)
	{
		many->blocks[count] = dd_alloc(alloc, 8);
		if (many->blocks[count] == NULL)
		{
			for (size_t i = 0; i < count; ++i)
			{
				dd_free(alloc, many->blocks[i], 8);
			}
			return DD_NO_MEMORY;
		}
	}
	for (size_t i = 0; i < count; ++i)
	{
		dd_free(alloc, many->blocks[i], 8);
	}
	return DD_OK;
}

static void refusal_sweeps_cover_the_ends_of_large_calls(dd_test* t)
{
	many_allocations many = {0};
	dd_test_refuse_each(t, allocate_many, &many);
	DD_EXPECT_EQ_U64(t, 257, many.calls);
}

static const dd_test_case value_cases[] = {
	{"sizes_add_and_multiply", sizes_add_and_multiply},
	{"sizes_narrow_only_when_they_fit", sizes_narrow_only_when_they_fit},
	{"literals_stand_in_tables_and_descriptors", literals_stand_in_tables_and_descriptors},
	{"statuses_have_distinct_names", statuses_have_distinct_names},
	{"errors_say_why_and_cut_at_a_character", errors_say_why_and_cut_at_a_character},
	{"readers_stay_failed_past_the_end", readers_stay_failed_past_the_end},
	{"readers_read_64_bits_either_way", readers_read_64_bits_either_way},
	{"empty_reads_do_not_make_null_pointers", empty_reads_do_not_make_null_pointers},
	{"writers_fail_without_writing_once_full", writers_fail_without_writing_once_full},
	{"writers_measure_what_they_were_asked", writers_measure_what_they_were_asked},
	{"typed_makers_normalise", typed_makers_normalise},
	{"the_test_tally_rejects_unknown_frees_without_touching_them",
     the_test_tally_rejects_unknown_frees_without_touching_them},
	{"a_skip_does_not_replace_a_failure", a_skip_does_not_replace_a_failure},
	{"refusal_sweeps_cover_the_ends_of_large_calls", refusal_sweeps_cover_the_ends_of_large_calls},
};

const dd_test_suite base_value_suite = {"base.values", value_cases, sizeof value_cases / sizeof value_cases[0]};

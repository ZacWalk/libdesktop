// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: dd.h's arenas - fixed and growable, marks, growth in place and by copy, the refusal that sticks - and the
// work and progress helpers' serial path.

#include "base_tests.h"

#include <string.h>

static void fixed_arenas_hand_out_their_block(dd_test* t)
{
	uint64_t storage[8];
	dd_arena a;
	uint8_t* p;
	uint32_t* q;
	dd_arena_init(&a, dd_slice_of(storage, sizeof storage));
	p = (uint8_t*)dd_arena_alloc(&a, 3, 1);
	q = (uint32_t*)dd_arena_alloc(&a, sizeof(uint32_t), 4);
	DD_EXPECT(t, p != NULL && q != NULL);
	DD_EXPECT(t, ((uintptr_t)q & 3u) == 0);
	DD_EXPECT(t, p[0] == 0 && p[2] == 0 && *q == 0);
	DD_EXPECT(t, dd_arena_alloc(&a, sizeof storage, 1) == NULL);
	DD_EXPECT(t, a.failed);
	DD_EXPECT(t, dd_arena_alloc(&a, 1, 1) == NULL);
	dd_arena_free(&a);
	DD_EXPECT(t, !a.failed && a.used == 0);
	DD_EXPECT(t, dd_arena_alloc(&a, 8, 8) != NULL);
}

static void growable_arenas_take_chunks_and_give_them_back(dd_test* t)
{
	dd_arena a;
	size_t i;
	void* big;
	dd_arena_init_growable(&a, t->alloc, 256);
	for (i = 0; i < 100; ++i)
	{
		DD_EXPECT(t, dd_arena_alloc(&a, 24, 8) != NULL);
	}
	big = dd_arena_alloc(&a, 4096, 16);
	DD_EXPECT(t, big != NULL && ((uintptr_t)big & 15u) == 0);
	DD_EXPECT(t, t->tally.live_count > 1);
	dd_arena_free(&a);
	DD_EXPECT_EQ_U64(t, 0, t->tally.live_count);
}

static void marks_give_back_what_came_after(dd_test* t)
{
	dd_arena a;
	dd_arena_mark m;
	uint64_t chunks;
	dd_arena_init_growable(&a, t->alloc, 128);
	DD_EXPECT(t, dd_arena_alloc(&a, 64, 8) != NULL);
	chunks = t->tally.live_count;
	m = dd_arena_save(&a);
	DD_EXPECT(t, dd_arena_alloc(&a, 1000, 8) != NULL);
	DD_EXPECT(t, dd_arena_alloc(&a, 1000, 8) != NULL);
	DD_EXPECT(t, t->tally.live_count > chunks);
	dd_arena_restore(&a, m);
	DD_EXPECT_EQ_U64(t, chunks, t->tally.live_count);
	DD_EXPECT_EQ_U64(t, m.used, a.used);
	dd_arena_free(&a);
}

static void refusals_stick_until_a_restore(dd_test* t)
{
	dd_arena a;
	dd_arena_mark m;
	dd_arena_init_growable(&a, t->alloc, 64);
	m = dd_arena_save(&a);
	dd_tally_refuse_nth(&t->tally, 1);
	DD_EXPECT(t, dd_arena_alloc(&a, 16, 8) == NULL);
	t->tally.refuse_at = 0;
	DD_EXPECT(t, dd_arena_alloc(&a, 16, 8) == NULL);
	DD_EXPECT(t, a.failed);
	dd_arena_restore(&a, m);
	DD_EXPECT(t, !a.failed);
	DD_EXPECT(t, dd_arena_alloc(&a, 16, 8) != NULL);
	dd_arena_free(&a);
}

static void growth_is_in_place_for_the_newest_piece(dd_test* t)
{
	uint64_t storage[32];
	dd_arena a;
	uint8_t* p;
	uint8_t* q;
	uint8_t* r;
	dd_arena_init(&a, dd_slice_of(storage, sizeof storage));
	p = (uint8_t*)dd_arena_alloc(&a, 8, 8);
	memset(p, 0xAB, 8);
	q = (uint8_t*)dd_arena_grow(&a, p, 8, 32, 8);
	DD_EXPECT(t, q == p);
	DD_EXPECT(t, q[7] == 0xAB && q[8] == 0 && q[31] == 0);
	DD_EXPECT(t, dd_arena_alloc(&a, 8, 8) != NULL);
	r = (uint8_t*)dd_arena_grow(&a, q, 32, 48, 8);
	if (!DD_EXPECT(t, r != NULL && r != q))
	{
		return;
	}
	DD_EXPECT(t, r[0] == 0xAB && r[7] == 0xAB && r[47] == 0);
}

static void strings_and_arrays_are_checked(dd_test* t)
{
	dd_arena a;
	dd_string s;
	dd_arena_init_growable(&a, t->alloc, 0);
	s = dd_arena_string(&a, dd_string_cstr("copied"));
	DD_EXPECT_STR(t, "copied", s);
	DD_EXPECT(t, s.p != NULL && s.p[s.len] == 0);
	DD_EXPECT(t, dd_arena_array(&a, SIZE_MAX / 2, 4, 4) == NULL);
	DD_EXPECT(t, a.failed);
	dd_arena_free(&a);
}

static void reserving_keeps_a_chunk_across_restores(dd_test* t)
{
	dd_arena a;
	dd_arena_mark m;
	uint64_t made;
	int round;
	dd_arena_init_growable(&a, t->alloc, 1024);
	DD_EXPECT(t, dd_arena_reserve(&a, 512));
	made = t->tally.asked;
	DD_EXPECT_EQ_U64(t, 1, t->tally.live_count);
	m = dd_arena_save(&a);
	for (round = 0; round < 3; ++round)
	{
		DD_EXPECT(t, dd_arena_alloc(&a, 256, 8) != NULL);
		dd_arena_restore(&a, m);
	}
	DD_EXPECT_EQ_U64(t, made, t->tally.asked);
	DD_EXPECT_EQ_U64(t, 1, t->tally.live_count);
	DD_EXPECT_EQ_U64(t, m.used, a.used);
	dd_arena_free(&a);
}

static void growable_arenas_start_over_a_block(dd_test* t)
{
	uint64_t first[8];
	dd_arena a;
	dd_arena_mark m;
	void* p;
	dd_arena_init_growable_over(&a, dd_slice_of(first, sizeof first), t->alloc, 256);
	m = dd_arena_save(&a);
	p = dd_arena_alloc(&a, 32, 8);
	DD_EXPECT(t, (uint8_t*)p >= (uint8_t*)first && (uint8_t*)p < (uint8_t*)first + sizeof first);
	DD_EXPECT_EQ_U64(t, 0, t->tally.live_count);
	DD_EXPECT(t, dd_arena_alloc(&a, 200, 8) != NULL);
	DD_EXPECT_EQ_U64(t, 1, t->tally.live_count);
	dd_arena_restore(&a, m);
	DD_EXPECT_EQ_U64(t, 0, t->tally.live_count);
	DD_EXPECT(t, a.base == (uint8_t*)first);
	dd_arena_free(&a);
}

static void empty_copies_are_not_refusals(dd_test* t)
{
	dd_arena a;
	dd_string s;
	dd_arena_init_growable(&a, t->alloc, 0);
	s = dd_arena_string(&a, dd_string_make(NULL, 0));
	DD_EXPECT(t, s.p != NULL && s.len == 0 && s.p[0] == 0);
	dd_arena_free(&a);
}

static void count_task(void* ctx, size_t index, uint32_t worker)
{
	uint64_t* sum = (uint64_t*)ctx;
	*sum += (uint64_t)index + 1u + worker;
}

static bool stop_at_three(void* ctx, uint64_t done, uint64_t total)
{
	(void)ctx;
	(void)total;
	return done < 3;
}

static void work_runs_in_order_without_a_dispatcher(dd_test* t)
{
	uint64_t sum = 0;
	dd_progress p = {stop_at_three, NULL};
	dd_dispatch_run(NULL, 4, count_task, &sum);
	DD_EXPECT_EQ_U64(t, 10, sum);
	DD_EXPECT_EQ_U64(t, 1, dd_dispatch_width(NULL));
	DD_EXPECT(t, dd_progress_report(NULL, 5, 10));
	DD_EXPECT(t, dd_progress_report(&p, 2, 10));
	DD_EXPECT(t, !dd_progress_report(&p, 3, 10));
}

static const dd_test_case arena_cases[] = {
	{"fixed_arenas_hand_out_their_block", fixed_arenas_hand_out_their_block},
	{"growable_arenas_take_chunks_and_give_them_back", growable_arenas_take_chunks_and_give_them_back},
	{"marks_give_back_what_came_after", marks_give_back_what_came_after},
	{"refusals_stick_until_a_restore", refusals_stick_until_a_restore},
	{"growth_is_in_place_for_the_newest_piece", growth_is_in_place_for_the_newest_piece},
	{"strings_and_arrays_are_checked", strings_and_arrays_are_checked},
	{"reserving_keeps_a_chunk_across_restores", reserving_keeps_a_chunk_across_restores},
	{"growable_arenas_start_over_a_block", growable_arenas_start_over_a_block},
	{"empty_copies_are_not_refusals", empty_copies_are_not_refusals},
	{"work_runs_in_order_without_a_dispatcher", work_runs_in_order_without_a_dispatcher},
};

const dd_test_suite base_arena_suite = {"base.arena", arena_cases, sizeof arena_cases / sizeof arena_cases[0]};

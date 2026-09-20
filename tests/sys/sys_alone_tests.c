// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys linked alone, as C17, with nothing of libdesktop beneath it but its base: the clock, the status names,
// the processor count, the atomics, a pool dispatch, the random source and a file round trip through the public API.

#include "sys_tests.h"

static void count_task(void* ctx, size_t task, uint32_t worker)
{
	(void)worker;
	(void)sys_atomic_add_u32(&((uint32_t*)ctx)[task], 1);
}

static void alone_basics(dd_test* t)
{
	DD_EXPECT(t, sys_monotonic_ns() > 0);
	DD_EXPECT(t, dd_status_name(DD_NOT_FOUND).len > 0);
	DD_EXPECT(t, sys_cpu_count() >= 1);
}

static void alone_atomics(dd_test* t)
{
	uint32_t word = 5;
	uint32_t expected = 5;
	DD_EXPECT(t, sys_atomic_add_u32(&word, 2) == 5 && sys_atomic_load_u32(&word) == 7);
	DD_EXPECT(t, sys_atomic_exchange_u32(&word, 9) == 7 && word == 9);
	// A failed compare-exchange reports the value it found.
	DD_EXPECT(t, !sys_atomic_compare_exchange_u32(&word, &expected, 11) && expected == 9 && word == 9);
	expected = 9;
	DD_EXPECT(t, sys_atomic_compare_exchange_u32(&word, &expected, 11) && word == 11);
}

static void alone_pool(dd_test* t)
{
	sys_pool pool;
	uint32_t counts[100];
	size_t wrong = 0;
	dd_error error;
	memset(&pool, 0, sizeof pool);
	memset(counts, 0, sizeof counts);
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_pool_start(&pool, 4, &error)))
	{
		return;
	}
	sys_pool_run(&pool, count_task, counts, sizeof counts / sizeof counts[0]);
	for (size_t i = 0; i < sizeof counts / sizeof counts[0]; ++i)
	{
		wrong += counts[i] != 1 ? 1 : 0;
	}
	DD_EXPECT_EQ_U64(t, 0, wrong);
	sys_pool_stop(&pool);
}

static void alone_random_and_zero(dd_test* t)
{
	uint8_t bytes[32];
	bool any = false;
	dd_error error;
	memset(bytes, 0, sizeof bytes);
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, sys_random_bytes(dd_slice_u8_make(bytes, sizeof bytes), &error));
	for (size_t i = 0; i < sizeof bytes; ++i)
	{
		any = any || bytes[i] != 0;
	}
	DD_EXPECT(t, any);
	sys_secure_zero(dd_slice_u8_make(bytes, sizeof bytes));
	any = false;
	for (size_t i = 0; i < sizeof bytes; ++i)
	{
		any = any || bytes[i] != 0;
	}
	DD_EXPECT(t, !any);
}

static void alone_file_round_trip(dd_test* t)
{
	static const sys_open_mode write_mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL, SYS_ATTR_ARCHIVE,
	                                         false};
	st_path p;
	const dd_string path = st_path_in(t, &p, "sys-alone.txt");
	sys_file file;
	uint8_t readback[16];
	size_t done = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (path.len == 0 || !DD_EXPECT_OK(t, sys_file_open(path, write_mode, &file, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_file_write_at(&file, 0, st_bytes("alone"), &done, &error));
	DD_EXPECT_EQ_U64(t, 5, done);
	sys_file_close(&file);
	if (DD_EXPECT_OK(t, sys_file_open(path, st_open_read, &file, &error)))
	{
		DD_EXPECT_OK(t, sys_file_read_at(&file, 0, dd_slice_u8_make(readback, sizeof readback), &done, &error));
		DD_EXPECT(t, st_eq(dd_view_u8_make(readback, done), "alone"));
		sys_file_close(&file);
	}
	DD_EXPECT_OK(t, sys_path_delete(path, &error));
}

static const dd_test_case alone_cases[] = {
	{"basics", alone_basics},
	{"atomics", alone_atomics},
	{"pool", alone_pool},
	{"random_and_zero", alone_random_and_zero},
	{"file_round_trip", alone_file_round_trip},
};

const dd_test_suite sys_alone_suite = {"alone", alone_cases, sizeof alone_cases / sizeof alone_cases[0]};

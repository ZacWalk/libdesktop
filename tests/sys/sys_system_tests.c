// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys's system services - the two clocks and the conversions between UTC and local time, the processor's
// features and logical processor count, the environment, random bytes, secure zeroing, status names, the interrupt
// routine, the console's code page, and the bounds the block readers hold to.

#include "sys_tests.h"

#include <string.h>
#include <time.h>

static const int64_t ticks_per_second = INT64_C(10000000);

// 2024-01-15T12:00:00Z in 100-nanosecond intervals since 1601 (Unix 1705320000, plus 11644473600 seconds to 1970).
static const int64_t instant_2024_01_15_noon = (INT64_C(1705320000) + INT64_C(11644473600)) * INT64_C(10000000);

// ASCII case folding, for names that Windows keeps in the case the process was started with.
static bool system_ascii_same(dd_string a, dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		const uint8_t x = a.p[i] >= 'a' && a.p[i] <= 'z' ? (uint8_t)(a.p[i] - 'a' + 'A') : a.p[i];
		const uint8_t y = b.p[i] >= 'a' && b.p[i] <= 'z' ? (uint8_t)(b.p[i] - 'a' + 'A') : b.p[i];
		if (x != y)
		{
			return false;
		}
	}
	return true;
}

static void system_monotonic(dd_test* t)
{
	uint64_t previous = sys_monotonic_ns();
	bool backwards = false;
	for (int i = 0; i < 100000; ++i)
	{
		const uint64_t now = sys_monotonic_ns();
		backwards = backwards || now < previous;
		previous = now;
	}
	DD_EXPECT(t, !backwards);
}

static void system_utc(dd_test* t)
{
	struct timespec now;
	int64_t expected;
	int64_t drift;
	const int64_t utc = sys_utc_now();
	if (!DD_EXPECT(t, timespec_get(&now, TIME_UTC) == TIME_UTC))
	{
		return;
	}
	// Seconds since 1970 become 100-nanosecond intervals, after the 11644473600 seconds from 1601 to 1970.
	expected = ((int64_t)now.tv_sec + INT64_C(11644473600)) * ticks_per_second + (int64_t)now.tv_nsec / 100;
	drift = utc - expected;
	DD_EXPECT(t, drift > -5 * ticks_per_second && drift < 5 * ticks_per_second);
}

static void system_local_round_trip(dd_test* t)
{
	int64_t local = 0;
	int64_t back = 0;
	int64_t offset;
	DD_EXPECT_OK(t, sys_utc_to_local(instant_2024_01_15_noon, &local));
	DD_EXPECT_OK(t, sys_local_to_utc(local, &back));
	DD_EXPECT_EQ_I64(t, instant_2024_01_15_noon, back);
	offset = local - instant_2024_01_15_noon;
	DD_EXPECT(t, offset > -14 * 3600 * ticks_per_second && offset < 14 * 3600 * ticks_per_second);
}

static void system_local_refused(dd_test* t)
{
	int64_t local = 0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_utc_to_local(INT64_MAX, &local));
}

/* Whether the C library says the wall clock of that day, at noon, is in daylight saving. */
static bool noon_in_daylight_saving(int year, int month, int day)
{
	struct tm when;
	memset(&when, 0, sizeof when);
	when.tm_year = year - 1900;
	when.tm_mon = month - 1;
	when.tm_mday = day;
	when.tm_hour = 12;
	when.tm_isdst = -1;
	return mktime(&when) != (time_t)-1 && when.tm_isdst > 0;
}

/* A winter and a summer instant each take the offset of their own date, daylight saving included, not today's: where
   the C library says one of them is in daylight saving and the other is not, their offsets differ. */
static void system_local_offset_of_its_date(dd_test* t)
{
	// 182 days after 15 January 2024 is 15 July 2024.
	const int64_t summer = instant_2024_01_15_noon + INT64_C(182) * 86400 * ticks_per_second;
	int64_t winter_local = 0;
	int64_t summer_local = 0;
	int64_t back = 0;
	DD_EXPECT_OK(t, sys_utc_to_local(instant_2024_01_15_noon, &winter_local));
	DD_EXPECT_OK(t, sys_utc_to_local(summer, &summer_local));
	if (noon_in_daylight_saving(2024, 1, 15) != noon_in_daylight_saving(2024, 7, 15))
	{
		DD_EXPECT(t, winter_local - instant_2024_01_15_noon != summer_local - summer);
	}
	else
	{
		DD_EXPECT_EQ_I64(t, winter_local - instant_2024_01_15_noon, summer_local - summer);
	}
	DD_EXPECT_OK(t, sys_local_to_utc(summer_local, &back));
	DD_EXPECT_EQ_I64(t, summer, back);
}

static void system_sleep(dd_test* t)
{
	const uint64_t start = sys_monotonic_ns();
	sys_sleep_ms(50);
	// About its time, allowing for the timer's granularity.
	DD_EXPECT(t, (sys_monotonic_ns() - start) / 1000000 >= 40);
}

static void system_cpu_count(dd_test* t)
{
	DD_EXPECT(t, sys_cpu_count() >= 1);
}

static void system_cpu_features(dd_test* t)
{
	const uint32_t features = sys_cpu_features();
	bool agree = true;
	if (sys_environment_facts_now().process == SYS_ARCH_X64)
	{
		DD_EXPECT(t, sys_cpu_has(SYS_CPU_SSE2));
	}
	DD_EXPECT(t, (features & SYS_CPU_AVX2) == 0 || (features & SYS_CPU_AVX) != 0);
	DD_EXPECT(t, (features & (SYS_CPU_FMA | SYS_CPU_F16C)) == 0 || (features & SYS_CPU_AVX) != 0);
	for (uint32_t bit = 0; bit <= 10; ++bit)
	{
		const uint32_t feature = UINT32_C(1) << bit;
		agree = agree && ((features & feature) != 0) == sys_cpu_has(feature);
	}
	DD_EXPECT(t, agree);
}

static void system_env_get(dd_test* t)
{
	enum
	{
		CAP = 65536
	};
	// A PATH can run past 4 KiB, so the storage is sized for the largest value Windows keeps.
	uint8_t* storage = (uint8_t*)dd_alloc(t->alloc, CAP);
	dd_string value = {NULL, 0};
	size_t needed = 0;
	dd_error error;
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, sys_env_get(dd_string_cstr("PATH"), dd_slice_u8_make(storage, CAP), &value, &needed, &error));
	DD_EXPECT(t, value.len > 0);
	DD_EXPECT_EQ_U64(t, value.len + 1, needed);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_env_get(dd_string_cstr("SYS_TEST_NO_SUCH_VARIABLE"), dd_slice_u8_make(storage, CAP), &value,
	                             NULL, &error));
	dd_free(t->alloc, storage, CAP);
}

static void system_env_too_small(dd_test* t)
{
	uint8_t storage[2] = {0x55, 0x55};
	dd_string value = {NULL, 0};
	size_t needed = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 sys_env_get(dd_string_cstr("PATH"), dd_slice_u8_make(storage, sizeof storage), &value, &needed,
	                             &error));
	DD_EXPECT(t, storage[0] == 0x55 && storage[1] == 0x55);
	// The size it would take is answered, so a caller can ask again with storage of that size.
	DD_EXPECT(t, needed > sizeof storage);
}

static void system_environment(dd_test* t)
{
	enum
	{
		CAP = 65536
	};
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* block = NULL;
	const sys_env_var* vars;
	uint8_t* storage = (uint8_t*)dd_alloc(t->alloc, CAP);
	size_t count = 0;
	bool found = false;
	dd_ref past;
	dd_view_u8 bytes;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!DD_EXPECT(t, storage != NULL) || !DD_EXPECT_OK(t, sys_environment(&scratch, &pack, &block, &error)))
	{
		dd_arena_free(&scratch);
		dd_free(t->alloc, storage, CAP);
		return;
	}
	dd_arena_free(&scratch);
	vars = sys_environment_vars(block, &count);
	DD_EXPECT(t, count > 0 && vars != NULL);
	for (size_t i = 0; vars != NULL && i < count && !found; ++i)
	{
		const dd_string name = dd_block_string(block, vars[i].name);
		dd_string value = {NULL, 0};
		if (!system_ascii_same(name, dd_string_cstr("PATH")))
		{
			continue;
		}
		found = true;
		DD_EXPECT_OK(t, sys_env_get(name, dd_slice_u8_make(storage, CAP), &value, NULL, &error));
		DD_EXPECT(t, dd_string_eq(value, dd_block_string(block, vars[i].value)));
	}
	DD_EXPECT(t, found);
	// The block's readers hold to its bounds: a reference past its end reads as nothing, and a block of another magic is
	// refused.
	past.off = 0xFFFFFFF0u;
	past.len = 0x20u;
	DD_EXPECT_EQ_U64(t, 0, dd_block_bytes(block, past).len);
	bytes = dd_view_u8_make((const uint8_t*)block, block->size);
	DD_EXPECT(t, dd_block_check(bytes, SYS_ENVIRONMENT_MAGIC, SYS_ENVIRONMENT_VERSION) == block);
	DD_EXPECT(t, dd_block_check(bytes, SYS_ENVIRONMENT_MAGIC ^ 1u, SYS_ENVIRONMENT_VERSION) == NULL);
	dd_block_free(block, t->alloc);
	dd_free(t->alloc, storage, CAP);
}

static void system_random(dd_test* t)
{
	uint8_t first[32];
	uint8_t second[32];
	bool any_set = false;
	dd_error error;
	memset(first, 0, sizeof first);
	memset(second, 0, sizeof second);
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, sys_random_bytes(dd_slice_u8_make(first, sizeof first), &error));
	DD_EXPECT_OK(t, sys_random_bytes(dd_slice_u8_make(second, sizeof second), &error));
	DD_EXPECT(t, memcmp(first, second, sizeof first) != 0);
	for (size_t i = 0; i < sizeof first; ++i)
	{
		any_set = any_set || first[i] != 0;
	}
	DD_EXPECT(t, any_set);
}

static void system_secure_zero(dd_test* t)
{
	uint8_t bytes[64];
	bool clear = true;
	memset(bytes, 0xA5, sizeof bytes);
	sys_secure_zero(dd_slice_u8_make(bytes, sizeof bytes));
	for (size_t i = 0; i < sizeof bytes; ++i)
	{
		clear = clear && bytes[i] == 0;
	}
	DD_EXPECT(t, clear);
}

static void system_status_names(dd_test* t)
{
	bool empty = false;
	bool distinct = true;
	for (uint32_t a = 0; a < DD_STATUS_COUNT; ++a)
	{
		const dd_string name = dd_status_name((dd_status)a);
		empty = empty || name.len == 0;
		for (uint32_t b = 0; b < a; ++b)
		{
			distinct = distinct && !dd_string_eq(name, dd_status_name((dd_status)b));
		}
	}
	DD_EXPECT(t, !empty);
	DD_EXPECT(t, distinct);
}

static bool system_interrupt(void)
{
	return false;
}

static void system_interrupt_handler(dd_test* t)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, sys_interrupt_handler(system_interrupt, &error));
	DD_EXPECT_OK(t, sys_interrupt_handler(NULL, &error));
}

static void system_console_utf8(dd_test* t)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	// The console switches to UTF-8, or has none to switch.
	DD_EXPECT_OK(t, sys_console_use_utf8(&error));
	sys_console_restore();
	sys_console_restore();
}

static const dd_test_case system_cases[] = {
	{"monotonic", system_monotonic},
	{"utc", system_utc},
	{"local_round_trip", system_local_round_trip},
	{"local_refused", system_local_refused},
	{"local_offset_of_its_date", system_local_offset_of_its_date},
	{"sleep", system_sleep},
	{"cpu_count", system_cpu_count},
	{"cpu_features", system_cpu_features},
	{"env_get", system_env_get},
	{"env_too_small", system_env_too_small},
	{"environment", system_environment},
	{"random", system_random},
	{"secure_zero", system_secure_zero},
	{"status_names", system_status_names},
	{"interrupt_handler", system_interrupt_handler},
	{"console_utf8", system_console_utf8},
};

const dd_test_suite sys_system_suite = {"system", system_cases, sizeof system_cases / sizeof system_cases[0]};

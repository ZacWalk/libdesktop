// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the app program - its suites, run in a folder of the run's own, its probe runs, and the helpers its suites share.

#include "app_tests.h"

#include <stdio.h>

static uint32_t app_random_u32(void)
{
	uint8_t bytes[4] = {0, 0, 0, 0};
	if (sys_random_bytes(dd_slice_u8_make(bytes, sizeof bytes), NULL) != DD_OK)
	{
		return (uint32_t)sys_monotonic_ns();
	}
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

dd_string app_unique(const char* what, dd_slice_u8 storage)
{
	const int n = snprintf((char*)storage.p, storage.len, "libdesktop-sys-app-%s-%" PRIu32 "-%08" PRIx32, what,
	                       sys_process_id(), app_random_u32());
	if (n <= 0 || (size_t)n >= storage.len)
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(storage.p, (size_t)n);
}

static bool app_before(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int c = n == 0 ? 0 : memcmp(a.p, b.p, n);
	return c != 0 ? c < 0 : a.len < b.len;
}

dd_string app_names(dd_test* t, dd_string folder, dd_slice_u8 storage)
{
	enum
	{
		MAX_NAMES = 64
	};
	dd_string names[MAX_NAMES];
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* listing = NULL;
	const sys_entry* entries;
	size_t count = 0;
	size_t at = 0;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!DD_EXPECT_OK(t, sys_listing_list(folder, true, &scratch, &pack, &listing, NULL)))
	{
		dd_arena_free(&scratch);
		return dd_string_make(NULL, 0);
	}
	dd_arena_free(&scratch);
	entries = sys_listing_entries(listing, &count);
	count = count < MAX_NAMES ? count : MAX_NAMES;
	for (size_t i = 0; i < count; ++i)
	{
		names[i] = sys_listing_name(listing, &entries[i]);
	}
	for (size_t i = 1; i < count; ++i)
	{
		for (size_t j = i; j > 0 && app_before(names[j], names[j - 1]); --j)
		{
			const dd_string swap = names[j];
			names[j] = names[j - 1];
			names[j - 1] = swap;
		}
	}
	for (size_t i = 0; i < count && at + names[i].len + 2 <= storage.len; ++i)
	{
		if (i != 0)
		{
			storage.p[at++] = ',';
		}
		if (names[i].len != 0)
		{
			memcpy(storage.p + at, names[i].p, names[i].len);
		}
		at += names[i].len;
	}
	if (storage.len != 0)
	{
		storage.p[at] = 0;
	}
	dd_block_free(listing, t->alloc);
	return dd_string_make(storage.p, at);
}

bool app_set_modified(dd_test* t, dd_string path, int64_t ticks)
{
	return DD_EXPECT_OK(t, sys_path_set_times(path, SYS_TIME_UNSET, ticks, SYS_TIME_UNSET, NULL));
}

static bool app_is_digit(uint8_t c)
{
	return c >= '0' && c <= '9';
}

static bool app_has_log_columns(const uint8_t* line, size_t len)
{
	if (len < 18 || line[8] != ' ' || line[17] != ' ')
	{
		return false;
	}
	for (size_t i = 0; i < 8; ++i)
	{
		if (!app_is_digit(line[i]) || !app_is_digit(line[9 + i]))
		{
			return false;
		}
	}
	return true;
}

dd_string app_mask_log(dd_string text, dd_slice_u8 storage)
{
	static const char fixed[] = "00000001 00000000";
	size_t at = 0;
	size_t out = 0;
	while (at < text.len && out < storage.len)
	{
		size_t end = at;
		while (end < text.len && text.p[end] != '\n')
		{
			++end;
		}
		if (app_has_log_columns(text.p + at, end - at) && out + 17 <= storage.len)
		{
			memcpy(storage.p + out, fixed, 17);
			out += 17;
			at += 17;
		}
		while (at < end && out < storage.len)
		{
			storage.p[out++] = text.p[at++];
		}
		if (end < text.len && out < storage.len)
		{
			storage.p[out++] = '\n';
		}
		at = end + 1;
	}
	return dd_string_make(storage.p, out);
}

bool app_wait_for(app_done_fn* done, void* ctx, uint32_t timeout_ms)
{
	const uint64_t until = sys_monotonic_ns() + (uint64_t)timeout_ms * 1000000u;
	while (!done(ctx))
	{
		if (sys_monotonic_ns() >= until)
		{
			return false;
		}
		sys_sleep_ms(1);
	}
	return true;
}

sys_process_options app_self_options(dd_test* t, app_self* self, const char* flag)
{
	sys_process_options options;
	memset(&options, 0, sizeof options);
	self->words[0] = st_self(t, dd_slice_u8_make(self->storage, sizeof self->storage));
	self->words[1] = dd_string_cstr(flag);
	options.argv.p = self->words;
	options.argv.len = 2;
	return options;
}

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {
		&app_settings_suite, &app_log_suite,      &app_crash_suite,    &app_tasks_suite,    &app_text_suite,
		&app_info_suite,     &app_identity_suite, &app_launch_suite,   &app_instance_suite, &app_console_suite,
		&app_process_suite,  &app_path_suite,     &app_platform_suite,
	};
	if (argc == 4 && strcmp(argv[1], "--write-file-probe") == 0)
	{
		return app_write_file_probe(argv[2], argv[3]);
	}
	if (argc == 2)
	{
		const char* flag = argv[1];
		if (strcmp(flag, "--write-probe") == 0)
		{
			return app_write_probe();
		}
		if (strcmp(flag, "--text-probe") == 0)
		{
			return app_text_probe();
		}
		if (strcmp(flag, "--lines-probe") == 0)
		{
			return app_lines_probe();
		}
		if (strcmp(flag, "--sleep-probe") == 0)
		{
			return app_sleep_probe();
		}
		if (strcmp(flag, "--overflow-probe") == 0)
		{
			return app_overflow_probe();
		}
		if (strcmp(flag, "--flood-probe") == 0)
		{
			return app_flood_probe();
		}
	}
	return sys_test_temp_main(argc, argv, suites, sizeof suites / sizeof suites[0], "libdesktop-sys-app");
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys_process_run_lines, which hands the lines a child writes to the caller as they arrive and reports its exit
// code. The test program runs itself with --lines-probe, which writes lines to both streams and ends with 7;
// --sleep-probe, which writes a line and does not end; --overflow-probe, which writes a line longer than a pipe holds;
// and --flood-probe, which writes lines until it is ended.

#include "app_tests.h"

// The lines a run handed over: the text of each, joined with '|', per stream.
typedef struct line_record
{
	uint8_t out[256];
	size_t out_len;
	uint8_t err[256];
	size_t err_len;
	size_t lines;
	bool done;
} line_record;

static void line_add(uint8_t* text, size_t* len, size_t cap, dd_view_u8 line)
{
	if (*len != 0 && *len < cap)
	{
		text[(*len)++] = '|';
	}
	for (size_t i = 0; i < line.len && *len < cap; ++i)
	{
		text[(*len)++] = line.p[i];
	}
}

static void collect_line(void* ctx, sys_stream stream, dd_view_u8 line)
{
	line_record* record = (line_record*)ctx;
	record->lines += 1;
	if (stream == SYS_STREAM_ERR)
	{
		line_add(record->err, &record->err_len, sizeof record->err, line);
	}
	else
	{
		line_add(record->out, &record->out_len, sizeof record->out, line);
	}
	record->done = record->done || (line.len == 4 && memcmp(line.p, "done", 4) == 0);
}

// Runs the options' program, its lines into record, with the test's scratch.
static dd_status lines_run(dd_test* t, sys_process_options options, dd_slice_u8 storage, line_record* record,
                           uint32_t timeout_ms, uint32_t* code, size_t* discarded, dd_error* error)
{
	dd_arena scratch;
	dd_status status;
	memset(record, 0, sizeof *record);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	status = sys_process_run_lines(options, storage, collect_line, record, timeout_ms, &scratch, code, discarded,
	                               error);
	dd_arena_free(&scratch);
	return status;
}

static void lines_each_line(dd_test* t)
{
	app_self self;
	uint8_t storage[4096];
	line_record record;
	uint32_t code = 0;
	size_t discarded = 99;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, lines_run(t, app_self_options(t, &self, "--lines-probe"), dd_slice_u8_make(storage, sizeof storage),
	                          &record, 30000, &code, &discarded, &error));
	DD_EXPECT_EQ_U64(t, 7, code);
	// Standard output's lines arrive in order, without line ends, and the last one is flushed.
	DD_EXPECT(t, st_eq(dd_view_u8_make(record.out, record.out_len), "one|two|three"));
	DD_EXPECT(t, st_eq(dd_view_u8_make(record.err, record.err_len), "bad"));
	DD_EXPECT_EQ_U64(t, 0, discarded);
}

static void lines_discarded(dd_test* t)
{
	app_self self;
	uint8_t storage[4];
	line_record record;
	uint32_t code = 0;
	size_t discarded = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, lines_run(t, app_self_options(t, &self, "--lines-probe"), dd_slice_u8_make(storage, sizeof storage),
	                          &record, 30000, &code, &discarded, &error));
	// No line fits in the two bytes each stream has, and each of one, two, three and bad is counted.
	DD_EXPECT_EQ_U64(t, 0, record.lines);
	DD_EXPECT_EQ_U64(t, 4, discarded);
}

static void lines_timeout(dd_test* t)
{
	app_self self;
	uint8_t storage[4096];
	line_record record;
	uint32_t code = 0;
	uint64_t before;
	dd_error error;
	memset(&error, 0, sizeof error);
	before = sys_monotonic_ns();
	DD_EXPECT_STATUS(t, DD_TIMEOUT,
	                 lines_run(t, app_self_options(t, &self, "--sleep-probe"),
	                           dd_slice_u8_make(storage, sizeof storage), &record, 400, &code, NULL, &error));
	// It is ended long before it would have finished.
	DD_EXPECT(t, sys_monotonic_ns() - before < UINT64_C(20000000000));
}

static void lines_refusals(dd_test* t)
{
	app_self self;
	uint8_t storage[64];
	uint32_t code = 0;
	dd_arena scratch;
	dd_error error;
	const sys_process_options options = app_self_options(t, &self, "--lines-probe");
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	// A program's lines need a callback, and scratch to start it in; neither refusal runs it.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_process_run_lines(options, dd_slice_u8_make(storage, sizeof storage), NULL, NULL, 1000,
	                                       &scratch, &code, NULL, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_process_run_lines(options, dd_slice_u8_make(storage, sizeof storage), collect_line, NULL, 1000,
	                                       NULL, &code, NULL, &error));
	dd_arena_free(&scratch);
}

// The program writes more than a pipe holds in one line, then one more line. The reader must keep reading past the first.
static void lines_past_long_line(dd_test* t)
{
	enum
	{
		STORAGE = 2 * 1024 * 1024
	};
	app_self self;
	uint8_t* storage = (uint8_t*)dd_alloc(t->alloc, STORAGE);
	line_record record;
	uint32_t code = 1;
	size_t discarded = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	DD_EXPECT_OK(t, lines_run(t, app_self_options(t, &self, "--overflow-probe"), dd_slice_u8_make(storage, STORAGE),
	                          &record, 20000, &code, &discarded, &error));
	DD_EXPECT_EQ_U64(t, 0, code);
	// The line longer than its storage is discarded and counted once, and the line after it still arrives.
	DD_EXPECT_EQ_U64(t, 1, discarded);
	DD_EXPECT(t, st_eq(dd_view_u8_make(record.out, record.out_len), "after"));
	dd_free(t->alloc, storage, STORAGE);
}

static void lines_flood_timeout(dd_test* t)
{
	app_self self;
	uint8_t storage[4096];
	line_record record;
	uint32_t code = 0;
	uint64_t before;
	dd_error error;
	memset(&error, 0, sizeof error);
	before = sys_monotonic_ns();
	DD_EXPECT_STATUS(t, DD_TIMEOUT,
	                 lines_run(t, app_self_options(t, &self, "--flood-probe"),
	                           dd_slice_u8_make(storage, sizeof storage), &record, 500, &code, NULL, &error));
	DD_EXPECT(t, record.lines > 0);
	DD_EXPECT(t, sys_monotonic_ns() - before < UINT64_C(20000000000));
}

// --lines-probe: one, two (with a carriage return) and three without a line end on standard output, bad on standard
// error, and the exit code 7.
int app_lines_probe(void)
{
	if (sys_stream_write(SYS_STREAM_OUT, st_bytes("one\ntwo\r\nthree"), NULL) != DD_OK)
	{
		return 2;
	}
	if (sys_stream_write(SYS_STREAM_ERR, st_bytes("bad\n"), NULL) != DD_OK)
	{
		return 3;
	}
	return 7;
}

// --sleep-probe: one line, then it sleeps for longer than any test waits.
int app_sleep_probe(void)
{
	if (sys_stream_write(SYS_STREAM_OUT, st_bytes("started\n"), NULL) != DD_OK)
	{
		return 2;
	}
	sys_sleep_ms(60000);
	return 0;
}

// --overflow-probe: 1,100,000 bytes with no line end, then a line end and "after", and the exit code 0. The first line is
// longer than the storage the tests give it and more than a pipe holds, so the reader must keep reading past it. The
// line is written from a static block of 'a's, so the probe allocates nothing.
int app_overflow_probe(void)
{
	static uint8_t chunk[100000];
	memset(chunk, 'a', sizeof chunk);
	for (int i = 0; i < 11; ++i)
	{
		if (sys_stream_write(SYS_STREAM_OUT, dd_view_u8_make(chunk, sizeof chunk), NULL) != DD_OK)
		{
			return 2;
		}
	}
	return sys_stream_write(SYS_STREAM_OUT, st_bytes("\nafter\n"), NULL) == DD_OK ? 0 : 3;
}

// --flood-probe: "flood" lines, one after another, until it is ended.
int app_flood_probe(void)
{
	for (;;)
	{
		if (sys_stream_write(SYS_STREAM_OUT, st_bytes("flood\n"), NULL) != DD_OK)
		{
			return 2;
		}
	}
}

static const dd_test_case process_cases[] = {
	{"each_line", lines_each_line}, {"discarded", lines_discarded},           {"timeout", lines_timeout},
	{"refusals", lines_refusals},   {"past_long_line", lines_past_long_line}, {"flood_timeout", lines_flood_timeout},
};

const dd_test_suite app_process_suite = {"process", process_cases, sizeof process_cases / sizeof process_cases[0]};

dd_status app_lines_count(dd_test* t, sys_process_options options, uint32_t* code, bool* done, size_t* lines,
                          dd_error* error)
{
	uint8_t storage[4096];
	line_record record;
	const dd_status status = lines_run(t, options, dd_slice_u8_make(storage, sizeof storage), &record, 20000, code,
	                                   NULL, error);
	*done = record.done;
	*lines = record.lines;
	return status;
}

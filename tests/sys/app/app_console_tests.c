// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the console streams: this program run with a probe flag through pipes writes the exact bytes it is given to
// each standard stream, and UTF-8 text to a pipe as its bytes; standard input is refused, and nothing written is nothing.

#include "app_tests.h"

static const char console_probe_out[] = "stdout probe\n";
static const char console_probe_err[] = "stderr probe\n";

// The bytes of "héllo ☃" and a line feed, written as escapes so the source's encoding does not matter.
static const char console_utf8[] = "h\xc3\xa9llo \xe2\x98\x83\n";

// Runs this program with flag through pipes: the capture, to free with dd_block_free, when it ended with status zero.
static const dd_block* console_capture(dd_test* t, const char* flag)
{
	app_self self;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* capture = NULL;
	const sys_process_options options = app_self_options(t, &self, flag);
	dd_status status;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	status = sys_process_capture(options, dd_view_u8_make(NULL, 0), 30000, &scratch, &pack, &capture, NULL);
	dd_arena_free(&scratch);
	if (!DD_EXPECT_OK(t, status) || !DD_EXPECT_EQ_U64(t, 0, sys_capture_exit_code(capture)))
	{
		dd_block_free(capture, t->alloc);
		return NULL;
	}
	return capture;
}

static void console_exact_bytes(dd_test* t)
{
	const dd_block* capture = console_capture(t, "--write-probe");
	if (capture == NULL)
	{
		return;
	}
	DD_EXPECT(t, st_eq(sys_capture_out(capture), console_probe_out));
	DD_EXPECT(t, st_eq(sys_capture_err(capture), console_probe_err));
	dd_block_free(capture, t->alloc);
}

static void console_utf8_to_pipe(dd_test* t)
{
	const dd_block* capture = console_capture(t, "--text-probe");
	if (capture == NULL)
	{
		return;
	}
	// A pipe takes the UTF-8 bytes as they are.
	DD_EXPECT(t, st_eq(sys_capture_out(capture), console_utf8));
	dd_block_free(capture, t->alloc);
}

static void console_refusals(dd_test* t)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_stream_write(SYS_STREAM_IN, st_bytes("not written\n"), &error));
	DD_EXPECT_STR(t, "standard input is not written", dd_string_cstr(error.text));
	DD_EXPECT_OK(t, sys_stream_write(SYS_STREAM_OUT, dd_view_u8_make(NULL, 0), &error));
	DD_EXPECT_OK(t, sys_console_write_text(SYS_STREAM_OUT, dd_string_make(NULL, 0), &error));
}

// The probe runs: the bytes of one line to each standard stream, then the status.
int app_write_probe(void)
{
	if (sys_stream_write(SYS_STREAM_OUT, st_bytes(console_probe_out), NULL) != DD_OK)
	{
		return 2;
	}
	if (sys_stream_write(SYS_STREAM_ERR, st_bytes(console_probe_err), NULL) != DD_OK)
	{
		return 3;
	}
	return 0;
}

int app_text_probe(void)
{
	return sys_console_write_text(SYS_STREAM_OUT, dd_string_cstr(console_utf8), NULL) == DD_OK ? 0 : 2;
}

static const dd_test_case console_cases[] = {
	{"exact_bytes", console_exact_bytes},
	{"utf8_to_pipe", console_utf8_to_pipe},
	{"refusals", console_refusals},
};

const dd_test_suite app_console_suite = {"console", console_cases, sizeof console_cases / sizeof console_cases[0]};

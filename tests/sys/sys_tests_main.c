// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys's test program - its suites, run in a folder of the run's own, and the child program the process tests
// start with --sys-child and a mode.

#include "sys_process_tests.h"

#include <stdio.h>

// The child's own scratch, for the grandchild it starts: static, so the child's frame stays small.
static uint8_t g_child_scratch[16 * 1024];

static void child_write(sys_stream stream, dd_view_u8 bytes)
{
	(void)sys_stream_write(stream, bytes, NULL);
}

// Creates the file at path, empty: how a child reports that it reached a point.
static bool child_touch(const char* path)
{
	static const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL, 0, false};
	sys_file file;
	if (sys_file_open(dd_string_cstr(path), mode, &file, NULL) != DD_OK)
	{
		return false;
	}
	sys_file_close(&file);
	return true;
}

// Reads all of standard input and writes it to standard output, then "err" to standard error.
static int child_echo(void)
{
	uint8_t buffer[4096];
	size_t got;
	while ((got = fread(buffer, 1, sizeof buffer, stdin)) > 0)
	{
		child_write(SYS_STREAM_OUT, dd_view_u8_make(buffer, got));
	}
	child_write(SYS_STREAM_ERR, st_bytes("err"));
	return 7;
}

// A mebibyte of 'x' to each output stream, more than a pipe holds.
static int child_big(void)
{
	static uint8_t chunk[65536];
	memset(chunk, 'x', sizeof chunk);
	for (int i = 0; i < 16; ++i)
	{
		child_write(SYS_STREAM_OUT, dd_view_u8_make(chunk, sizeof chunk));
	}
	for (int i = 0; i < 16; ++i)
	{
		child_write(SYS_STREAM_ERR, dd_view_u8_make(chunk, sizeof chunk));
	}
	return 0;
}

// Starts a grandchild that makes the file argv[4] a moment later, reports through the file argv[3] that it has started,
// and waits to be killed.
static int child_tree(int argc, char** argv)
{
	dd_string words[4];
	sys_process_options options;
	sys_process grandchild;
	dd_arena scratch;
	if (argc < 5)
	{
		return 2;
	}
	memset(&options, 0, sizeof options);
	words[0] = dd_string_cstr(argv[0]);
	words[1] = dd_string_cstr("--sys-child");
	words[2] = dd_string_cstr("late");
	words[3] = dd_string_cstr(argv[4]);
	options.argv.p = words;
	options.argv.len = 4;
	options.in = SYS_STDIO_NULL;
	options.out = SYS_STDIO_NULL;
	options.err = SYS_STDIO_NULL;
	dd_arena_init(&scratch, dd_slice_u8_make(g_child_scratch, sizeof g_child_scratch));
	if (sys_process_spawn(options, &scratch, &grandchild, NULL) != DD_OK)
	{
		return 2;
	}
	sys_process_close(&grandchild);
	if (!child_touch(argv[3]))
	{
		return 2;
	}
	sys_sleep_ms(30000);
	return 0;
}

// Starts a grandchild that inherits this child's input and never reads it, and ends at once, leaving the input held open
// by the grandchild for a few seconds.
static int child_hold(char** argv)
{
	dd_string words[3];
	sys_process_options options;
	sys_process grandchild;
	dd_arena scratch;
	memset(&options, 0, sizeof options);
	words[0] = dd_string_cstr(argv[0]);
	words[1] = dd_string_cstr("--sys-child");
	words[2] = dd_string_cstr("nap");
	options.argv.p = words;
	options.argv.len = 3;
	options.in = SYS_STDIO_INHERIT;
	options.out = SYS_STDIO_NULL;
	options.err = SYS_STDIO_NULL;
	dd_arena_init(&scratch, dd_slice_u8_make(g_child_scratch, sizeof g_child_scratch));
	if (sys_process_spawn(options, &scratch, &grandchild, NULL) != DD_OK)
	{
		return 2;
	}
	sys_process_close(&grandchild);
	return 0;
}

// Makes the file argv[3] after a delay, which it reaches only if nothing has ended it first.
static int child_late(int argc, char** argv)
{
	if (argc < 4)
	{
		return 2;
	}
	sys_sleep_ms(1000);
	return child_touch(argv[3]) ? 0 : 2;
}

static int child_args(int argc, char** argv)
{
	for (int i = 3; i < argc; ++i)
	{
		child_write(SYS_STREAM_OUT, st_bytes(argv[i]));
		child_write(SYS_STREAM_OUT, st_bytes("|"));
	}
	return 0;
}

static int child_env(void)
{
	uint8_t storage[256];
	dd_string value = {NULL, 0};
	if (sys_env_get(dd_string_cstr("SYS_TEST_VALUE"), dd_slice_u8_make(storage, sizeof storage), &value, NULL, NULL) !=
	    DD_OK)
	{
		return 2;
	}
	child_write(SYS_STREAM_OUT, dd_view_u8_make(value.p, value.len));
	return 0;
}

// The marker is opened by a relative name, so it is found only in the folder the child starts in.
static int child_cwd(void)
{
	sys_file marker;
	uint8_t storage[256];
	size_t done = 0;
	dd_status status;
	if (sys_file_open(dd_string_cstr("cwd-marker.txt"), st_open_read, &marker, NULL) != DD_OK)
	{
		return 2;
	}
	status = sys_file_read_at(&marker, 0, dd_slice_u8_make(storage, sizeof storage), &done, NULL);
	sys_file_close(&marker);
	if (status != DD_OK)
	{
		return 2;
	}
	child_write(SYS_STREAM_OUT, dd_view_u8_make(storage, done));
	return 0;
}

// One line of standard input as UTF-8, reported with whether input is a terminal and whether a line came. A line too long
// for the storage answers 4.
static int child_line(void)
{
	uint8_t storage[256];
	dd_string line = {NULL, 0};
	bool got = false;
	const dd_status status = sys_console_read_line(dd_slice_u8_make(storage, sizeof storage), &line, &got, NULL);
	if (status == DD_TOO_SMALL)
	{
		return 4;
	}
	if (status != DD_OK)
	{
		return 2;
	}
	child_write(SYS_STREAM_OUT, st_bytes(sys_stream_is_terminal(SYS_STREAM_IN) ? "1|" : "0|"));
	if (got)
	{
		child_write(SYS_STREAM_OUT, dd_view_u8_make(line.p, line.len));
	}
	child_write(SYS_STREAM_OUT, st_bytes(got ? "|1" : "|0"));
	return 0;
}

int sys_child_main(int argc, char** argv)
{
	const char* mode = argc > 2 ? argv[2] : "";
	int code = 2;
	if (strcmp(mode, "exit") == 0)
	{
		return 3;
	}
	if (strcmp(mode, "echo") == 0)
	{
		return child_echo();
	}
	if (strcmp(mode, "big") == 0)
	{
		return child_big();
	}
	if (strcmp(mode, "sleep") == 0)
	{
		sys_sleep_ms(30000);
		return 0;
	}
	if (strcmp(mode, "tree") == 0)
	{
		return child_tree(argc, argv);
	}
	if (strcmp(mode, "hold") == 0)
	{
		return child_hold(argv);
	}
	if (strcmp(mode, "nap") == 0)
	{
		sys_sleep_ms(6000);
		return 0;
	}
	if (strcmp(mode, "late") == 0)
	{
		return child_late(argc, argv);
	}
	if (strcmp(mode, "args") == 0)
	{
		return child_args(argc, argv);
	}
	if (strcmp(mode, "env") == 0)
	{
		return child_env();
	}
	if (strcmp(mode, "cwd") == 0)
	{
		return child_cwd();
	}
	if (strcmp(mode, "line") == 0)
	{
		return child_line();
	}
	if (sys_platform_child(mode, argc, argv, &code))
	{
		return code;
	}
	return 2;
}

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {
		&sys_alone_suite,   &sys_file_suite,     &sys_memory_suite, &sys_thread_suite,
		&sys_process_suite, &sys_platform_suite, &sys_system_suite, &sys_result_suite,
	};
	if (argc > 1 && strcmp(argv[1], "--sys-child") == 0)
	{
		return sys_child_main(argc, argv);
	}
	return sys_test_temp_main(argc, argv, suites, sizeof suites / sizeof suites[0], "libdesktop-sys");
}

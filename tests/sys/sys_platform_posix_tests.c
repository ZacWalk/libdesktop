// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the process cases only POSIX systems have: raw command-line text refused, since the arguments are passed
// exactly; a child given none of the caller's other descriptors; and a wait longer than poll takes, polled in steps. The
// child's "fd" mode reports whether a descriptor is open. Fenced: CMake builds it on POSIX systems alone.

// The POSIX calls this file makes are declared only for a program that asks for them, before any system header.
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "sys_process_tests.h"

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

// The wait's poll timeout for the milliseconds left (process_posix.c). Declared here rather than in a header: only this
// test reaches it, since a wait of more than twenty-four days cannot be watched end to end.
int sys_posix_poll_ms(uint64_t left);

// Whether a spawn closes, at its start, every descriptor the child would inherit but its streams: macOS does, and glibc
// from 2.34.
#if defined(__APPLE__)
static const bool platform_closes_descriptors = true;
#elif defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 34)
static const bool platform_closes_descriptors = true;
#else
static const bool platform_closes_descriptors = false;
#endif
#else
static const bool platform_closes_descriptors = false;
#endif

static void platform_raw_arguments(dd_test* t)
{
	static const char* const words[] = {"args", "a"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 2);
	sys_process process;
	dd_error error;
	memset(&error, 0, sizeof error);
	options.raw_arguments = dd_string_cstr("\"b c\" d");
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, proc_spawn(t, options, &process, &error));
}

static void platform_no_inherited_descriptors(dd_test* t)
{
	char number[32];
	const char* words[2];
	proc_command command;
	const dd_block* result;
	int inherited;
	if (!platform_closes_descriptors)
	{
		dd_test_skip(t, "this C library cannot close a child's other descriptors at its start");
		return;
	}
	// Opened without close-on-exec, so the child would inherit it unless the spawn closes it.
	inherited = open("/dev/null", O_RDONLY);
	if (!DD_EXPECT(t, inherited >= 0))
	{
		return;
	}
	(void)snprintf(number, sizeof number, "%d", inherited);
	words[0] = "fd";
	words[1] = number;
	result = proc_capture(t, proc_options(t, &command, words, 2), dd_view_u8_make(NULL, 0), SYS_WAIT_INFINITE);
	(void)close(inherited);
	if (result != NULL)
	{
		DD_EXPECT(t, st_eq(sys_capture_out(result), "closed"));
		dd_block_free(result, t->alloc);
	}
}

static void platform_poll_steps(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, 0, sys_posix_poll_ms(0));
	DD_EXPECT_EQ_I64(t, 1500, sys_posix_poll_ms(1500));
	DD_EXPECT_EQ_I64(t, INT_MAX, sys_posix_poll_ms((uint64_t)INT_MAX));
	// One millisecond past INT_MAX is polled for INT_MAX, never for a negative timeout, which waits forever.
	DD_EXPECT_EQ_I64(t, INT_MAX, sys_posix_poll_ms((uint64_t)INT_MAX + 1));
	DD_EXPECT_EQ_I64(t, INT_MAX, sys_posix_poll_ms(UINT64_C(4294967294)));
}

// A folder made through a link is made in the folder the link names, as mkdir -p makes it: where the system's own temporary
// folder is reached through a link (macOS's /var), a chain of folders under it must be made.
static void platform_chain_through_a_link(dd_test* t)
{
	st_path real;
	st_path link;
	st_path deep;
	st_path made;
	const dd_string folder = st_dir(t, &real, "chain_real");
	const dd_string alias = st_path_in(t, &link, "chain_link");
	if (folder.len == 0 || alias.len == 0 || !DD_EXPECT(t, symlink((const char*)folder.p, (const char*)alias.p) == 0))
	{
		return;
	}

	DD_EXPECT_OK(t, sys_dir_create_chain(st_join(t, &deep, alias, "deep/er"), NULL));
	sys_path_state state = {0};
	DD_EXPECT_OK(t, sys_path_state_get(st_join(t, &made, folder, "deep/er"), &state, NULL));
	DD_EXPECT(t, state.presence == SYS_PRESENCE_FOUND && (state.flags & SYS_STATE_DIRECTORY) != 0);

	const dd_string file = st_path_in(t, &real, "chain_file");
	const dd_string file_alias = st_path_in(t, &link, "chain_file_link");
	if (file.len != 0 && file_alias.len != 0 && st_write_text(t, file, "file") &&
	    DD_EXPECT(t, symlink("chain_file", (const char*)file_alias.p) == 0))
	{
		DD_EXPECT_STATUS(t, DD_NOT_DIRECTORY, sys_dir_create_chain(st_join(t, &deep, file_alias, "below"), NULL));
	}
}

// A copy keeps who may read, write and run the file.
static void platform_copy_keeps_the_mode(dd_test* t)
{
	st_path from_path;
	st_path to_path;
	const dd_string from = st_path_in(t, &from_path, "mode_from");
	const dd_string to = st_path_in(t, &to_path, "mode_to");
	if (from.len == 0 || to.len == 0 || !st_write_text(t, from, "private") ||
	    !DD_EXPECT(t, chmod((const char*)from.p, 0710) == 0))
	{
		return;
	}
	sys_transfer_result result;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_OK(t, sys_copy_file(from, to, NULL, &scratch, &result, NULL));
	dd_arena_free(&scratch);
	struct stat st;
	if (DD_EXPECT(t, stat((const char*)to.p, &st) == 0))
	{
		DD_EXPECT_EQ_U64(t, 0710, (uint64_t)(st.st_mode & 0777));
	}
}

bool sys_platform_child(const char* mode, int argc, char** argv, int* code)
{
	if (strcmp(mode, "fd") != 0 || argc < 4)
	{
		return false;
	}
	// Reports whether the descriptor argv[3] is open in this child.
	{
		const bool is_open = fcntl(atoi(argv[3]), F_GETFD) != -1;
		const char* text = is_open ? "open" : "closed";
		(void)sys_stream_write(SYS_STREAM_OUT, st_bytes(text), NULL);
	}
	*code = 0;
	return true;
}

static const dd_test_case platform_cases[] = {
	{"raw_arguments_refused", platform_raw_arguments},
	{"no_inherited_descriptors", platform_no_inherited_descriptors},
	{"poll_steps", platform_poll_steps},
	{"chain_through_a_link", platform_chain_through_a_link},
	{"copy_keeps_the_mode", platform_copy_keeps_the_mode},
};

const dd_test_suite sys_platform_suite = {"platform", platform_cases, sizeof platform_cases / sizeof platform_cases[0]};

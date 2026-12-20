// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the process cases only Windows has: raw command-line text after the arguments, which a program that reads its
// own command line takes. Fenced: CMake builds it on Windows alone.

#include "sys_process_tests.h"

static void platform_raw_arguments(dd_test* t)
{
	static const char* const words[] = {"args", "a"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 2);
	const dd_block* result;
	options.raw_arguments = dd_string_cstr("\"b c\" d");
	result = proc_capture(t, options, dd_view_u8_make(NULL, 0), SYS_WAIT_INFINITE);
	if (result != NULL)
	{
		// The raw text is read as words of its own.
		DD_EXPECT(t, st_eq(sys_capture_out(result), "a|b c|d|"));
		dd_block_free(result, t->alloc);
	}
}

bool sys_platform_child(const char* mode, int argc, char** argv, int* code)
{
	(void)mode;
	(void)argc;
	(void)argv;
	(void)code;
	return false;
}

static const dd_test_case platform_cases[] = {
	{"raw_arguments", platform_raw_arguments},
};

const dd_test_suite sys_platform_suite = {"platform", platform_cases, sizeof platform_cases / sizeof platform_cases[0]};

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the process suites share: a child command of this program's, spawning and capturing it with the test's
// memory, and whether a file is there. The portable cases are in sys_process_tests.c, each system's own in
// sys_platform_win_tests.c and sys_platform_posix_tests.c.

#ifndef SYS_PROCESS_TESTS_H
#define SYS_PROCESS_TESTS_H

#include "sys_tests.h"

#ifdef __cplusplus
extern "C"
{
#endif

// A child that runs one of this program's modes: the program's path, then --sys-child and the mode's words.
typedef struct proc_command
{
	uint8_t program[1024];
	dd_string argv[12];
	size_t argc;
} proc_command;

// The options of a child running words (the mode, then its arguments); the words must outlive the options.
sys_process_options proc_options(dd_test* t, proc_command* c, const char* const* words, size_t count);

// Runs a child to its end and captures it, with the test's memory: the block, to free with dd_block_free and t->alloc, or
// null, with the test failed, when the capture fails.
const dd_block* proc_capture(dd_test* t, sys_process_options options, dd_view_u8 input, uint32_t timeout_ms);

// Spawns a child, with scratch from the test's memory.
dd_status proc_spawn(dd_test* t, sys_process_options options, sys_process* process, dd_error* error);

// Whether the file at path is there, as sys_file_open finds it.
bool proc_file_exists(dd_string path);

// The cases each system adds to the process suite (sys_platform_*_tests.c), and the child modes only it has: true, with
// the exit code in *code, when it is one of its modes.
extern const dd_test_suite sys_platform_suite;
bool sys_platform_child(const char* mode, int argc, char** argv, int* code);

#ifdef __cplusplus
}
#endif

#endif

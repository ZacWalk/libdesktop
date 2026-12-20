// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what sys's test programs share - the modes files are opened with, paths in the run's folder, whole-file writes
// and reads, the program's own path for the children it starts, and the suites of the sys program. The files, app and sys
// programs each link this with sys_test_temp.c.

#ifndef SYS_TESTS_H
#define SYS_TESTS_H

#include "dd_test.h"
#include "libdesktop/sys.h"
#include "sys_test_temp.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The modes the tests open files with: a new file to read and write, an existing one to read, and to read and write.
extern const sys_open_mode st_create_new;
extern const sys_open_mode st_open_read;
extern const sys_open_mode st_open_write;

// A path a test builds, in storage of its own. Long enough for the run's folder and a few names below it.
typedef struct st_path
{
	uint8_t text[768];
} st_path;

// name in the run's folder, written into out. Empty, with the test failed, when it does not fit.
dd_string st_path_in(dd_test* t, st_path* out, const char* name);

// name in folder, written into out. Empty, with the test failed, when it does not fit.
dd_string st_join(dd_test* t, st_path* out, dd_string folder, const char* name);

// A new, empty folder of the test's own in the run's folder, written into out.
dd_string st_dir(dd_test* t, st_path* out, const char* name);

// Writes bytes to a new file at path, which must not be there; false, with the test failed, when it cannot.
bool st_write_new(dd_test* t, dd_string path, dd_view_u8 bytes);

// Writes the text of a C string to a new file at path, as st_write_new does.
bool st_write_text(dd_test* t, dd_string path, const char* text);

// Reads the whole of the file at path into buffer: the bytes read, or empty, with the test failed, when it cannot be read
// or does not fit.
dd_view_u8 st_read_whole(dd_test* t, dd_string path, dd_slice_u8 buffer);

// Whether bytes are exactly the text of a C string.
bool st_eq(dd_view_u8 bytes, const char* text);

// The C string's bytes as a view.
dd_view_u8 st_bytes(const char* text);

// The test program's own path, written into storage, for the children it starts with --sys-child.
dd_string st_self(dd_test* t, dd_slice_u8 storage);

// The suites of the sys program (sys_tests_main.c).
extern const dd_test_suite sys_alone_suite;
extern const dd_test_suite sys_file_suite;
extern const dd_test_suite sys_memory_suite;
extern const dd_test_suite sys_thread_suite;
extern const dd_test_suite sys_process_suite;
extern const dd_test_suite sys_system_suite;
extern const dd_test_suite sys_result_suite;

// What the sys program does when it is started as one of the children the process tests spawn: argv[2] names the mode.
int sys_child_main(int argc, char** argv);

#ifdef __cplusplus
}
#endif

#endif

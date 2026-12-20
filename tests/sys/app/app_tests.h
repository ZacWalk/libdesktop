// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the application services' suites share - names no other run uses, a folder's names sorted, the masking of
// the columns of a log line that vary, bounded waits, this program started with one of its probe flags, and the suites.

#ifndef SYS_APP_TESTS_H
#define SYS_APP_TESTS_H

#include "../sys_tests.h"

#ifdef __cplusplus
extern "C"
{
#endif

// A name no other run uses, libdesktop-sys-app-<what>-<process id>-<random hex>, written into storage.
dd_string app_unique(const char* what, dd_slice_u8 storage);

// Makes the folder an instance's lock and socket go in a private one of the run's own, for the rest of the run, so
// that the instance suite leaves nothing behind and touches nothing of the user's; false, with the test failed, when
// it cannot. Windows keeps an instance in a named mutex and a pipe, and has no such folder.
bool app_instance_folder_prepare(dd_test* t);

// The names of a folder's entries, hidden ones included, sorted by their bytes and joined with ',' in storage. Empty, with
// the test failed, when the folder cannot be listed.
dd_string app_names(dd_test* t, dd_string folder, dd_slice_u8 storage);

// Sets the modification time of the entry, in sys's 100-nanosecond ticks; false, with the test failed, when it cannot.
bool app_set_modified(dd_test* t, dd_string path, int64_t ticks);

// A log line is the thread and the milliseconds, then the context and the message. Those two columns vary from run to run,
// so each is written as a fixed number; every other byte is copied as it is. The masked text is written into storage.
dd_string app_mask_log(dd_string text, dd_slice_u8 storage);

// Polls done(ctx) until it answers true, for at most timeout_ms. False when it did not.
typedef bool app_done_fn(void* ctx);
bool app_wait_for(app_done_fn* done, void* ctx, uint32_t timeout_ms);

// This program, started with one flag: its path and the flag, as sys takes them for a process.
typedef struct app_self
{
	uint8_t storage[1024];
	dd_string words[2];
} app_self;

// The options that start the program with flag: argv is the path and the flag; the rest is the caller's to set.
sys_process_options app_self_options(dd_test* t, app_self* self, const char* flag);

// The probe runs of this program: each is started with one flag, and answers the status it ends with. --write-probe writes
// a line to each stream; --text-probe writes UTF-8 text; --lines-probe writes lines to both streams and exits with 7;
// --sleep-probe writes a line and does not end; --overflow-probe writes a line longer than a pipe holds, then one more
// line, and exits with 0; --flood-probe writes lines until it is ended.
int app_write_probe(void);
int app_text_probe(void);
int app_lines_probe(void);
int app_sleep_probe(void);
int app_overflow_probe(void);
int app_flood_probe(void);

// --write-file-probe <path> <text>: writes text as the file at path, which may be relative to the folder the probe starts
// in, and reads it back; 0 when it reads back the same (app_path_tests.c).
int app_write_file_probe(const char* path, const char* text);

// Runs the options' program through sys_process_run_lines with the test's memory, counting its lines and whether one of
// them was "done", for at most 20 seconds (app_process_tests.c).
dd_status app_lines_count(dd_test* t, sys_process_options options, uint32_t* code, bool* done, size_t* lines,
                          dd_error* error);

// The suites of the app program.
extern const dd_test_suite app_console_suite;
extern const dd_test_suite app_crash_suite;
extern const dd_test_suite app_identity_suite;
extern const dd_test_suite app_info_suite;
extern const dd_test_suite app_instance_suite;
extern const dd_test_suite app_launch_suite;
extern const dd_test_suite app_log_suite;
extern const dd_test_suite app_path_suite;
extern const dd_test_suite app_process_suite;
extern const dd_test_suite app_settings_suite;
extern const dd_test_suite app_tasks_suite;
extern const dd_test_suite app_text_suite;
extern const dd_test_suite app_platform_suite;

#ifdef __cplusplus
}
#endif

#endif

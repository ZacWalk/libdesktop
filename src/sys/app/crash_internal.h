// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the crash reporter's parts share: the writer a report is built with, the state the handlers read, and the
// backends' handlers. Internal to sys.

#ifndef SYS_CRASH_INTERNAL_H
#define SYS_CRASH_INTERNAL_H

#include "libdesktop/sys/crash.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The writer a report is built with: its text goes to a sink in pieces, which is a file descriptor or a handle. Nothing
// here allocates.
typedef struct sys_crash_writer
{
	void (*sink)(void* ctx, dd_view_u8 bytes);
	void* ctx;
	size_t used;
	uint8_t last;
	uint8_t buffer[4096];
} sys_crash_writer;

void sys_crash_writer_init(sys_crash_writer* w, void (*sink)(void* ctx, dd_view_u8 bytes), void* ctx);
void sys_crash_writer_put(sys_crash_writer* w, dd_view_u8 bytes);
void sys_crash_writer_text(sys_crash_writer* w, const char* text);
void sys_crash_writer_decimal(sys_crash_writer* w, uint64_t value);
void sys_crash_writer_signed(sys_crash_writer* w, int64_t value);
void sys_crash_writer_hex(sys_crash_writer* w, uint64_t value, size_t min_digits);
void sys_crash_writer_line_end(sys_crash_writer* w);
void sys_crash_writer_finish(sys_crash_writer* w);

// The sections every report has after its header: the application's text, the work in flight, and the end of the log.
void sys_crash_write_shared(sys_crash_writer* w);

// The state a handler reads: the header the report begins with, the folder and the stem its files are named from, the
// application's notification, and whether a report is written at all. Set at install.
void sys_crash_state_set(dd_string header, dd_string folder, dd_string stem, sys_crash_notify_fn notify,
                         void* notify_ctx, bool writes);
dd_string sys_crash_state_header(void);
dd_string sys_crash_state_folder(void);
dd_string sys_crash_state_stem(void);
bool sys_crash_state_writes(void);
void sys_crash_notify_application(const sys_crash_info* info);
void sys_crash_set_reporting(bool on);
// Whether a reporter is installed, whether or not it writes reports.
bool sys_crash_installed(void);
void sys_crash_set_installed(bool on);

// The broken invariant a trap names (ld_trap), kept for the report of the abort that follows: the hook install sets. The
// first trap keeps it; a later one, on any thread, does not replace it.
void sys_crash_note_check(const char* what, const char* file, int line);
void sys_crash_clear_check(void);
// The report's "check:" line, where the thread that crashed is the one that trapped.
void sys_crash_write_check(sys_crash_writer* w, uint64_t thread);

// The backends: the handlers that write a report when the process crashes, installed and removed with the reporter.
dd_status sys_crash_platform_install(dd_error* error);
void sys_crash_platform_uninstall(void);

// The most frames of the crashed thread's stack a report carries.
enum
{
	SYS_CRASH_FRAMES = 64
};

// The calling thread's stack, walked as a crash's is, from inside this call outward: up to cap addresses into frames, the
// first where the walk began and each after it a return address. Its count; 0 where the system has no walk (POSIX without
// glibc's or Apple's backtrace).
size_t sys_crash_platform_frames(uint64_t* frames, size_t cap);

// A "frame: " line for each of frames, in order, each after a line end: the module that holds it and the offset into it,
// as "name+0x1a2b", where the system says (Windows; Linux, from /proc/self/maps), else the address. A crash's report writes
// its frames as this does, taking no lock and allocating nothing.
void sys_crash_platform_write_frames(sys_crash_writer* w, const uint64_t* frames, size_t count);

// The report's first lines, built at install.
dd_status sys_crash_build_header(const sys_crash_config* config, dd_slice_u8 header, size_t* length);

// The header's lines each system writes its own way, each ended by a line end: the build - the configured one, else the
// program's own where the system names one (Windows: the PDB's), else none - and on Windows the system, the image's key and
// where the program is loaded.
void sys_crash_platform_header(dd_string configured_build_id, ld_string_buf* b);

#endif

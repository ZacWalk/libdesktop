// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: crash capture and crash reports. A reporter writes a report of a crash into the application's data folder from
// a thread it keeps for it, while the thread that crashed waits - on Windows with a minidump beside the report; where that
// thread could not be started, the thread that crashed writes the report itself - and a later start finds it, reads it,
// and sends it or drops it. Sending is the web client's. The report is text: a title, "key: value" lines, and sections,
// "-- name", ended by "-- end". The reporter is one per process, and everything it writes a report with - its text, its
// work table, the end of the log, the signal stack - is static storage reserved at install, so a crash allocates nothing.
// A report read back is packed.

#ifndef LIBDESKTOP_SYS_CRASH_H
#define LIBDESKTOP_SYS_CRASH_H

#include "libdesktop/base.h"
#include "libdesktop/sys/app.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The most text set_text keeps, and the most one piece of work adds; the most work items held at once.
enum
{
	SYS_CRASH_MAX_TEXT = 4096,
	SYS_CRASH_MAX_WORK_TEXT = 1024,
	SYS_CRASH_MAX_WORK = 64
};

// What the application is told of a crash once the report is written: the thread that took it, the report and the
// minidump beside it (empty where there is none, and always with notify_only). It is called on the reporter's thread,
// while the thread that crashed waits a bounded time, so it must not wait on that thread; where no reporter thread could
// be started, it is not called.
typedef struct sys_crash_info
{
	uint32_t thread;
	dd_string report;
	dd_string dump;
} sys_crash_info;

typedef void (*sys_crash_notify_fn)(void* ctx, const sys_crash_info* info);

typedef struct sys_crash_config
{
	sys_app app;      // the application's name and stem: a report's "application:" line, and the names of its reports
	dd_string folder; // the data folder the reports are written to, which is made if it is missing
	dd_string executable; // the running program's path, a report's "executable:" line
	// A report's "build-id:" line. Empty: the program's own where the system names one - on Windows its PDB's GUID and
	// age - else "none".
	dd_string build_id;
	sys_crash_notify_fn notify; // optional
	void* notify_ctx;
	// Set: no report is written - a Store package's crashes reach its publisher through Windows Error Reporting - and a
	// crash is still told to notify. sys_crash_reporting stays false.
	bool notify_only;
} sys_crash_config;

// Installs the reporter: the handlers for the crashes a process can report, and the reporter's thread. One at a time: a
// second install while one is installed does nothing. Where the folder cannot be written it installs nothing, and says so
// in error; a notify_only reporter writes nothing there and needs no folder it can write. The reports an earlier run left
// are tidied (sys_crash_tidy) in scratch, which is given back before the call returns. While it is installed, a broken
// invariant (ld_trap) is named in the report the abort after it writes.
dd_status sys_crash_install(const sys_crash_config* config, dd_arena* scratch, dd_error* error);
// Removes the handlers the reporter installed and ends its thread.
void sys_crash_uninstall(void);
// Whether a reporter that writes reports is installed, so that a crash leaves one.
bool sys_crash_reporting(void);

// The application's own text, kept where a handler reads it: what the report says of the application. More than
// SYS_CRASH_MAX_TEXT bytes is cut, not in the middle of a character.
void sys_crash_set_text(dd_string text);
// A piece of work in flight: its text, kept with the calling thread until it is removed. Answers 0, and keeps nothing,
// when no reporter is installed, when the table is full, or for text that is empty or longer than SYS_CRASH_MAX_WORK_TEXT.
uint32_t sys_crash_add_work(dd_string text);
// Ends the work id names. An id that is 0, or no longer names its work, does nothing.
void sys_crash_remove_work(uint32_t id);

// A piece of work a report holds: its text in the report's block, and the thread it ran on.
typedef struct sys_crash_work_rec
{
	dd_ref text;
	uint32_t thread;
} sys_crash_work_rec;

// The magic and layout version of a report's block, for dd_block_check of one read back from a cache.
enum
{
	SYS_CRASH_MAGIC = 0x53594352, // "SYCR"
	SYS_CRASH_VERSION = 2
};

// A report read from a file, packed: the report's own struct first, with its strings and work in the block. The strings
// are read with dd_block_string; the work with sys_crash_report_work.
typedef struct sys_crash_report
{
	dd_block block;   // SYS_CRASH_MAGIC, SYS_CRASH_VERSION
	uint64_t address; // a fault's address, else 0
	int64_t started;  // UTC seconds when the run started, 0 when unknown
	int64_t time;     // UTC seconds when the run died, 0 when unknown
	dd_ref path;      // the report's file
	dd_ref dump;      // the minidump beside it, empty where there is none
	dd_ref application;
	dd_ref executable;
	dd_ref build_id;
	dd_ref thread_name;
	dd_ref signal_name;
	dd_ref code_name;
	dd_ref text;      // the application's text as it was set
	dd_ref shareable; // the report for a person, without the work, with media paths and the account name left out
	dd_span work;     // sys_crash_work_rec records
	uint32_t process;
	uint32_t thread;
	int32_t signal;
	int32_t code;
	uint32_t complete; // 1 when the report ends with its "-- end" line
	uint32_t zero;     // padding: zero
} sys_crash_report;

// The report's struct, from a block of sys_crash_read; null for a block that is not a report.
const sys_crash_report* sys_crash_report_of(const dd_block* block);
// The work a report holds, and its number in *count.
const sys_crash_work_rec* sys_crash_report_work(const dd_block* block, size_t* count);

// The report files of an application in folder, named <stem>-crash-*.txt: their names, file names only, oldest first,
// into arena, where they live as long as the arena does. A name joins folder with a '/' to make its path.
dd_status sys_crash_pending(dd_string folder, dd_string stem, dd_arena* arena, dd_view_string* names);
// Reads the report at path into a packed block: its own path, and the minidump beside it (the same name with .dmp for
// .txt), which is empty where there is none. The file is read into scratch, which is given back before the call returns.
// A file that is not a report answers DD_MALFORMED. The block goes where pack says: into its buffer, or from its
// allocator, to be freed with dd_block_free; a buffer too small with no allocator answers DD_TOO_SMALL with pack->needed
// set. Writes *out.
dd_status sys_crash_read(dd_string path, dd_arena* scratch, dd_pack* pack, const dd_block** out, dd_error* error);
// Removes a report and the minidump beside it, when the name is one of the application's reports (stem names them).
bool sys_crash_remove(dd_string path, dd_string stem);
// The reporter's own housekeeping in folder: finishes or drops unfinished reports, keeps the sixteen newest reports and
// the minidumps of the four newest. The folder is listed into scratch, which is given back before the call returns.
void sys_crash_tidy(dd_string folder, dd_string stem, dd_arena* scratch);

#ifdef __cplusplus
}
#endif

#endif

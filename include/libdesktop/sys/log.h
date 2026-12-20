// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the log - a text file of lines, one per message, that support reports and crash reports attach. A line is the
// thread, the milliseconds since the log's first line, the context padded to 32 columns and the message, with the account
// name left out of every path in it. The file is rotated at open, flushed line by line, and capped: past the cap only the
// session summaries, whose contexts begin with "perf" or are "main", are written. The log is one block (sys_log_size),
// made before it is used, which also keeps its latest lines for a reader - the agent's log_read - who takes them through
// a cursor into arrays of its own. Writing a line allocates nothing.

#ifndef LIBDESKTOP_SYS_LOG_H
#define LIBDESKTOP_SYS_LOG_H

#include "libdesktop/base.h"
#include "libdesktop/sys/app.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum sys_log_level
{
	// Kept for debugging: passed to the observer alone, never written to the file or kept.
	SYS_LOG_TRACE,
	// A line in the file, kept, and given to the observer.
	SYS_LOG_MESSAGE,
	// As SYS_LOG_MESSAGE, but only the first time each distinct context and message is logged, up to once_capacity of them.
	SYS_LOG_ONCE,
} sys_log_level;

typedef struct sys_log_config
{
	size_t max_bytes;     // the file's text at which only session summaries follow: 4 MiB as the application's log is
	size_t line_bytes;    // the longest line written, the context included; a longer one is cut and marked
	size_t once_capacity; // the distinct messages SYS_LOG_ONCE keeps: 128 as the application's log is
	size_t keep_bytes;    // the latest lines kept in the block for sys_log_read; 0 keeps none
} sys_log_config;

// The observer that hears each line as it is written, its line end included. It is called holding the log's lock, so it
// must be quick and must not log. The line lives for the call.
typedef void (*sys_log_observer_fn)(void* ctx, dd_string line);

typedef struct sys_log sys_log;

// The bytes an instance with this config takes, and the block it is made in, which must be at least that large and
// aligned to 8; 0 for a config that is not one.
size_t sys_log_size(const sys_log_config* config);
// Makes a log in block. The log keeps no pointer to config.
dd_status sys_log_init(dd_slice_u8 block, const sys_log_config* config, sys_log** out);
// Makes a log in one block from alloc, for sys_log_destroy to give back.
dd_status sys_log_create(const sys_log_config* config, const dd_allocator* alloc, sys_log** out);
// Closes the log and gives its block back to alloc, the allocator it was made with. Null is ignored.
void sys_log_destroy(sys_log* log, const dd_allocator* alloc);

// Opens the application's log: <stem>.log in the running program's folder where it is writable, else in the application's
// data folder, the file the last run left moved to <stem>.previous.log first. Lines are written from here on.
dd_status sys_log_open_app(sys_log* log, const sys_app* app, dd_error* error);
// Opens the log at path, moving what is there to previous first (replacing an older previous file).
dd_status sys_log_open(sys_log* log, dd_string path, dd_string previous, dd_error* error);
// Closes the file. Lines written afterwards are kept and observed alone.
void sys_log_close(sys_log* log);
// The path the log is written to, or empty before it is opened. It lives as long as the log, until the next open.
dd_string sys_log_path(const sys_log* log);
// The path the last run's log was moved to when this log opened (<stem>.previous.log beside the log under
// sys_log_open_app), or empty before it is opened and when it was opened with none.
dd_string sys_log_previous_path(const sys_log* log);

void sys_log_set_observer(sys_log* log, sys_log_observer_fn fn, void* ctx);

// Writes a line. It never fails: a log that cannot write keeps going, as the application's has.
void sys_log_write(sys_log* log, sys_log_level level, dd_string context, dd_string message);

// Whether the cap was reached, after which the file holds only session summaries.
bool sys_log_truncated(const sys_log* log);

// The text with the account name left out of every path in it: the folder after \users\, /users/ or /home/ (in any case)
// becomes %user%. Written into storage; DD_TOO_SMALL when it does not fit.
dd_status sys_log_scrub_user(dd_string text, dd_slice_u8 storage, dd_string* out);

// ---- Reading the kept lines ------------------------------------------------------------------------------------------

// Where a reader is in the lines the log keeps: the number of the next line it takes. Zeroed starts at the oldest line
// kept.
typedef struct sys_log_cursor
{
	uint64_t next;
} sys_log_cursor;

// A line read back: its number, from 1 for the log's first line, and its text without its line end, in the caller's
// storage.
typedef struct sys_log_line
{
	uint64_t number;
	dd_string text;
} sys_log_line;

typedef struct sys_log_lines
{
	sys_log_line* p;
	size_t len;
} sys_log_lines;

// Fills lines with the kept lines from the cursor on, oldest first, their text copied into storage: as many as lines
// holds and as fit in storage. *count is how many, 0 when the reader has every line; the cursor moves past them. A
// cursor that fell behind the oldest line kept moves to it first, and *missed (which may be null) is how many lines it
// lost. A line too long for an empty storage answers DD_TOO_SMALL with nothing taken.
dd_status sys_log_read(sys_log* log, sys_log_cursor* cursor, sys_log_lines lines, dd_slice_u8 storage, size_t* count,
                       uint64_t* missed);

#ifdef __cplusplus
}
#endif

#endif

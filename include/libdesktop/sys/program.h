// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: helpers for the programs a process starts: finding one on the search path, quoting an argument for the
// Windows command line, the environment with overrides applied, and splitting a program's output into lines. The
// starting and waiting are sys/process.h's.

#ifndef LIBDESKTOP_SYS_PROGRAM_H
#define LIBDESKTOP_SYS_PROGRAM_H

#include "libdesktop/base.h"
#include "libdesktop/sys/console.h"
#include "libdesktop/sys/process.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Receives a line a child process wrote, on the stream it came on: SYS_STREAM_OUT or SYS_STREAM_ERR. The line is a view that
// lasts only for the call.
typedef void (*sys_child_line_fn)(void* ctx, sys_stream stream, dd_view_u8 line);

// Runs the program in options and hands each line it writes to fn as the line arrives, from either output stream. Its standard
// input is closed at once, and options' in, out and err are replaced. line_storage is shared by the two streams, half to each,
// so a line longer than its half is discarded and counted in *discarded (which may be null). The program is started in
// scratch, which is given back before the call returns. The call waits for the program to end and sets *exit_code to its exit
// code. A program still running after timeout_ms is killed, and the call answers DD_TIMEOUT. Once the program has ended, what
// its streams hold is read, up to 1 MiB more; a descendant that keeps writing past that is not waited for.
dd_status sys_process_run_lines(sys_process_options options, dd_slice_u8 line_storage, sys_child_line_fn fn, void* ctx,
                                uint32_t timeout_ms, dd_arena* scratch, uint32_t* exit_code, size_t* discarded,
                                dd_error* error);

// The path of a program named name, found on the search path (PATH, or on Windows the usual extensions too), written into
// storage. The current folder is not searched. DD_NOT_FOUND when there is none. The search path is read into scratch,
// which is given back before the call returns.
dd_status sys_find_executable(dd_string name, dd_arena* scratch, dd_slice_u8 storage, dd_string* path);

// An argument as the Windows command line parser reads it back: quoted where it has a space, a tab or a quote, with the
// backslashes that precede a quote doubled, in arena.
dd_status sys_quote_command_arg(dd_string arg, dd_arena* arena, dd_string* quoted);
// The arguments of a command line's tail, the part after the program's name, as the Windows parser reads them (the
// C runtime's rules since 2008): space and tab separate them outside quotes; a quote opens or closes a quoted run, and
// two in one stand for one; backslashes are taken as they are unless a quote follows, when they are halved and an odd
// one makes the quote a character. The arguments and their text are in arena; the inverse of sys_quote_command_arg.
dd_status sys_split_command_args(dd_string tail, dd_arena* arena, dd_view_string* args);
// Whether text has a character a shell would read: one of ; & | < > ( ) $ ` \ " ' or a line break.
bool sys_has_shell_metacharacter(dd_string text);

// The calling process's environment with each NAME=VALUE override applied, for a child's sys_process_options: an override
// replaces the variable of its name - on Windows whatever its ASCII case - the last override of a name wins, and one
// naming no variable is added at the end. Each entry is a copy in arena. An override without a name or an equals sign
// is DD_INVALID_ARGUMENT, and a call that fails gives back what it took from the arena.
dd_status sys_environment_with(dd_view_string overrides, dd_arena* arena, dd_view_string* environment);

// Splits bytes into lines: a line ends at \n, a \r before it is dropped, and a line longer than the splitter's storage is
// discarded whole, the count of such lines kept. A line is emitted to fn as a view that lasts only for the call.
typedef void (*sys_line_fn)(void* ctx, dd_view_u8 line);

typedef struct sys_line_splitter
{
	dd_slice_u8 storage; // the longest line it can hold
	size_t len;          // the bytes of the line being read
	bool discarding;     // a line too long is being skipped to its end
	size_t discarded;    // the lines discarded as too long
	bool held_cr; // a carriage return that filled the storage, held until the next byte shows whether a line ends
} sys_line_splitter;

void sys_line_splitter_init(sys_line_splitter* splitter, dd_slice_u8 storage);
void sys_line_feed(sys_line_splitter* splitter, dd_view_u8 chunk, sys_line_fn fn, void* ctx);
// Emits the last line when it has no line end, as the output ended.
void sys_line_flush(sys_line_splitter* splitter, sys_line_fn fn, void* ctx);

#ifdef __cplusplus
}
#endif

#endif

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the console - whether a standard stream is a terminal, UTF-8 text on the Windows console, reading a line of
// standard input, and the interrupt that Ctrl-C raises.

#ifndef LIBDESKTOP_SYS_CONSOLE_H
#define LIBDESKTOP_SYS_CONSOLE_H

#include "libdesktop/base.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum sys_stream
{
	SYS_STREAM_IN,
	SYS_STREAM_OUT,
	SYS_STREAM_ERR,
} sys_stream;

// Whether the standard stream is a terminal (a console on Windows).
bool sys_stream_is_terminal(sys_stream stream);

// Writes bytes to standard output or standard error exactly as they are: nothing is added or changed, so a line ends where
// the caller puts its line feed. Every byte is written or the call fails. DD_NOT_FOUND when the process has no such stream (a
// windowed program with nothing redirected to it), and DD_INVALID_ARGUMENT for SYS_STREAM_IN; nothing is written in either
// case. A write the system refuses answers the system's status with its words. On POSIX a reader that has gone raises
// SIGPIPE, as any write does, unless the process ignores it.
dd_status sys_stream_write(sys_stream stream, dd_view_u8 bytes, dd_error* error);

// Writes UTF-8 text to a standard stream. On a Windows console the text is written as UTF-16, so it shows whatever the
// console's code page is, and that code page is left as it was. Anywhere else, and for a stream that is a file or a pipe,
// the bytes are written as sys_stream_write writes them. The statuses are sys_stream_write's.
dd_status sys_console_write_text(sys_stream stream, dd_string text, dd_error* error);

// Makes the console read and write UTF-8: on Windows, its input and output code pages become 65001, and the previous ones
// are put back by sys_console_restore or when the process exits. POSIX terminals are UTF-8 already and nothing changes.
dd_status sys_console_use_utf8(dd_error* error);

// Puts back the code pages sys_console_use_utf8 replaced. Calling it when nothing was replaced does nothing.
void sys_console_restore(void);

// Reads one line of standard input as UTF-8 into storage, without its line ending, and sets *line to it. *got is false
// at the end of input. A console is read as UTF-16 and converted, so non-ASCII input survives; a line that does not fit
// answers DD_TOO_SMALL, and what was read of that line is lost.
dd_status sys_console_read_line(dd_slice_u8 storage, dd_string* line, bool* got, dd_error* error);

// The routine Ctrl-C calls. It returns true to swallow the interrupt, or false to let the process end as usual. On POSIX
// it runs in a signal handler, so it may only touch state that is safe in one; on Windows it runs on a thread the system
// makes.
typedef bool (*sys_interrupt_fn)(void);

// Installs fn as the interrupt routine (Ctrl-C and Ctrl-Break on Windows, SIGINT elsewhere). A null fn restores the
// default: the process ends.
dd_status sys_interrupt_handler(sys_interrupt_fn fn, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif

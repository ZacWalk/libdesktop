// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: child processes. A program is started with its argument list (argv[0] is the program), an optional working
// folder and environment, and each of its standard streams inherited, piped to the caller or discarded. A piped stream is
// read and written with sys_pipe_read and sys_pipe_write, which are blocking calls, or read asynchronously, several at
// once (sys_read_*); a caller that waits for the exit of a process that writes a lot must read its output meanwhile. A
// process is the caller's memory; what a capture keeps whole is packed (dd_pack).

#ifndef LIBDESKTOP_SYS_PROCESS_H
#define LIBDESKTOP_SYS_PROCESS_H

#include "libdesktop/base.h"
#include "libdesktop/sys/file.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum sys_stdio
{
	// The child uses the caller's stream.
	SYS_STDIO_INHERIT,
	// The caller reads or writes the child's stream through the pipe in sys_process.
	SYS_STDIO_PIPE,
	// The stream is the system's null device: input is empty and output is discarded.
	SYS_STDIO_NULL,
} sys_stdio;

typedef struct sys_process_options
{
	// argv[0] is the program: a path, or a bare name searched for on the system's search path. The rest are arguments, each
	// given to the program as one word, quoted where the system needs it.
	dd_view_string argv;
	// The folder the program starts in. Empty means the caller's.
	dd_string working_dir;
	// The program's whole environment as NAME=VALUE entries. Empty means it inherits the caller's.
	dd_view_string environment;
	sys_stdio in;
	sys_stdio out;
	sys_stdio err;
	// The parent's ends of out and err are opened for asynchronous reads, which the sys_read calls make: overlapped on
	// Windows, non-blocking on POSIX (where sys_read_init makes the end non-blocking). The input end stays blocking.
	bool async_output;
	// Windows: the program starts without a console window of its own. POSIX has no console to hide, so it is ignored.
	bool no_window;
	// The program and the processes it starts form one tree, which sys_process_kill ends whole: on Windows a job object,
	// which ends what remains of the tree when the process is closed too; on POSIX a process group, whose id is the
	// program's.
	bool kill_tree;
	// Windows: text appended to the command line after the arguments, as it is, for a program that reads its own command
	// line, such as cmd.exe. Empty for none. Answers DD_UNSUPPORTED on POSIX, where the arguments are passed exactly.
	dd_string raw_arguments;
} sys_process_options;

// A started process. Zeroed means none. For each stream given SYS_STDIO_PIPE, the caller's end of the pipe is in the
// matching sys_file: in is the child's standard input, which the caller writes; out and err are read. signal is the
// signal that ended a POSIX process, else 0. tree is set for a kill_tree process, and job is its Windows job object.
typedef struct sys_process
{
	uintptr_t handle; // the Windows process handle; 0 on POSIX
	uint32_t id;      // the process id
	bool finished;    // the exit code is known: sys_process_wait has seen the process end
	uint32_t exit_code;
	int32_t signal; // POSIX: the signal that ended the process, else 0
	bool tree;      // started with kill_tree
	uintptr_t job;  // Windows: the job object of a tree, else 0
	sys_file in;
	sys_file out;
	sys_file err;
} sys_process;

// Starts the program. The child inherits only its standard streams: on Windows, the handles it is given; on POSIX, the
// descriptors too where the system can close the others at the start. The argument and environment strings are marshalled
// in scratch, which is given back before the call returns. A program that cannot be found answers DD_NOT_FOUND.
dd_status sys_process_spawn(sys_process_options options, dd_arena* scratch, sys_process* out, dd_error* error);

// The magic and layout version of a capture's block, for dd_block_check of one read back from a cache.
enum
{
	SYS_CAPTURE_MAGIC = 0x53595043, // "SYPC"
	SYS_CAPTURE_VERSION = 1
};

// Runs the program to its end and captures what it writes, as one packed block. input is written to its standard input,
// which is then closed; options' in, out and err are ignored, since input is piped and both output streams are captured,
// on the calling thread, into scratch, which is given back before the call returns. A process still running after
// timeout_ms is killed, and the call answers DD_TIMEOUT. The block goes where pack says, as sys_listing_list's does. Writes
// *out.
dd_status sys_process_capture(sys_process_options options, dd_view_u8 input, uint32_t timeout_ms, dd_arena* scratch,
                              dd_pack* pack, const dd_block** out, dd_error* error);

// The exit code a capture reports (as sys_process_wait defines it), and the bytes the program wrote to each stream; 0
// and empty for a block that is not a capture.
uint32_t sys_capture_exit_code(const dd_block* capture);
dd_view_u8 sys_capture_out(const dd_block* capture);
dd_view_u8 sys_capture_err(const dd_block* capture);

// Waits until the process has ended, for at most timeout_ms (SYS_WAIT_INFINITE for as long as it takes). Answers DD_OK
// with *exit_code set, or DD_TIMEOUT while the process still runs. A process killed by a signal reports 128 plus the
// signal number, as a shell does.
dd_status sys_process_wait(sys_process* process, uint32_t timeout_ms, uint32_t* exit_code, dd_error* error);

// Ends the process, if it has not already ended, and for a kill_tree process everything in its tree. Its exit code is then
// what sys_process_wait reports.
dd_status sys_process_kill(sys_process* process, dd_error* error);

// Releases the process's handles and zeroes it. The pipe ends are closed too, with sys_file_close. A process that has not
// been waited for is not ended by this: the caller waits or kills first.
void sys_process_close(sys_process* process);

// Reads up to out.len bytes from a pipe. Blocks until some are available. *done is 0 once the other end is closed.
dd_status sys_pipe_read(const sys_file* pipe, dd_slice_u8 out, size_t* done, dd_error* error);
// Writes all of data to a pipe, blocking as needed. *done is the count written before any failure.
dd_status sys_pipe_write(const sys_file* pipe, dd_view_u8 data, size_t* done, dd_error* error);

// An asynchronous read of an output pipe, from a process spawned with async_output: several can be waited on together,
// which blocking reads cannot do. The caller keeps the read, its buffer and the pipe until the read has finished, been
// cancelled or been destroyed. A read is begun with sys_read_init, then loops over sys_read_start, sys_read_wait and
// sys_read_finish; sys_read_cancel stops one early. Zeroed means none.
typedef struct sys_read
{
	sys_file pipe;      // the pipe read: a copy of the caller's handle, which the caller keeps open
	dd_slice_u8 buffer; // where the bytes go
	size_t done;        // the bytes the last read gave: 0 once the pipe has ended
	bool pending;       // a read is in progress, which sys_read_wait may report
	uintptr_t state[6]; // the system's own state: nothing on POSIX; an OVERLAPPED and an event on Windows
} sys_read;

// The reads sys_read_wait waits on: a view of pointers to them.
typedef struct sys_read_list
{
	sys_read* const* p;
	size_t len;
} sys_read_list;

// Prepares a read of pipe into buffer, which must not be empty. On POSIX this makes the pipe non-blocking.
dd_status sys_read_init(sys_read* read, const sys_file* pipe, dd_slice_u8 buffer, dd_error* error);
// Ends the read, cancelling a pending one first, and zeroes it.
void sys_read_destroy(sys_read* read);
// Starts the next read. A read that can finish at once does: pending is then false and done holds the bytes.
dd_status sys_read_start(sys_read* read, dd_error* error);
// Waits until one of the pending reads in reads has finished, or until watched (which may be null) has ended, or until
// timeout_ms passes, which answers DD_TIMEOUT. *index is the read's position in reads, or reads.len when the process
// ended; the process is then recorded as finished, with its exit code, as sys_process_wait would record it. A read that
// is ready is reported before the process. At most 64 reads, 63 with a process to watch; more answers DD_LIMIT.
dd_status sys_read_wait(sys_read_list reads, sys_process* watched, uint32_t timeout_ms, size_t* index, dd_error* error);
// Takes the result of a read that sys_read_wait reported: done is the bytes it gave, 0 at the end of the pipe. A read not
// yet complete answers DD_TIMEOUT and stays pending.
dd_status sys_read_finish(sys_read* read, dd_error* error);
// Stops a pending read. The bytes it had already received are kept in done.
dd_status sys_read_cancel(sys_read* read, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif

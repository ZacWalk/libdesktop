// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: files as handles. A sys_file is a small struct held by value or in the caller's memory; it is open when it
// is not zero. Reads and writes are positional, so no handle's position is shared between calls. Opening a folder fails
// on every system, as DOS does not open one as a file. A sys_file is also dd.h's dd_file_reader and dd_file_writer, for a
// library that reads and writes files it never names. Nothing here allocates.

#ifndef LIBDESKTOP_SYS_FILE_H
#define LIBDESKTOP_SYS_FILE_H

#include "libdesktop/base.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/time.h"

#ifdef __cplusplus
extern "C"
{
#endif

// An open file, or a pipe end (process.h). Zeroed means not open. The native value is the Windows HANDLE, or on POSIX
// the descriptor plus one, so that descriptor zero is still open.
typedef struct sys_file
{
	uintptr_t native;
} sys_file;

// What an open asks for, combined with |.
typedef enum sys_access
{
	SYS_ACCESS_READ = 1u << 0,
	SYS_ACCESS_WRITE = 1u << 1,
} sys_access;

// What other opens of the file may do while it is open (Windows enforces these; POSIX does not), combined with |. DOS
// without SHARE lets any number of opens share a file, and a delete or rename proceed while one is open: SYS_SHARE_ALL.
typedef enum sys_share
{
	SYS_SHARE_READ = 1u << 0,
	SYS_SHARE_WRITE = 1u << 1,
	SYS_SHARE_DELETE = 1u << 2,
	SYS_SHARE_ALL = SYS_SHARE_READ | SYS_SHARE_WRITE | SYS_SHARE_DELETE,
} sys_share;

typedef enum sys_disposition
{
	// Opens a file that is there. Fails with DD_NOT_FOUND otherwise.
	SYS_OPEN_EXISTING,
	// Opens a file that is there, or creates an empty one. Never empties a file.
	SYS_OPEN_OR_CREATE,
	// Creates an empty file in place of any that is there, with the attributes the open gives.
	SYS_CREATE_ALWAYS,
	// Creates an empty file. Fails with DD_EXISTS when one is there.
	SYS_CREATE_NEW,
	// Opens a file that is there and empties it. Fails with DD_NOT_FOUND otherwise.
	SYS_TRUNCATE_EXISTING,
} sys_disposition;

// DOS's attribute bits, combined with |. Windows keeps them as its own; POSIX keeps hidden, system and archive in the
// user.DOSATTRIB extended attribute that Wine and Samba use, and read-only as the absence of write permission.
typedef enum sys_attribute
{
	SYS_ATTR_READ_ONLY = 0x01,
	SYS_ATTR_HIDDEN = 0x02,
	SYS_ATTR_SYSTEM = 0x04,
	SYS_ATTR_ARCHIVE = 0x20,
} sys_attribute;

// What an entry is. A link is reported as itself: a symbolic link or a mount point, never what it reaches.
typedef enum sys_kind
{
	SYS_KIND_FILE,
	SYS_KIND_DIRECTORY,
	SYS_KIND_LINK,
	SYS_KIND_OTHER,
} sys_kind;

typedef struct sys_open_mode
{
	uint32_t access; // sys_access
	sys_disposition disposition;
	uint32_t share;      // sys_share
	uint32_t attributes; // sys_attribute, given to a file the open creates; ignored for one it opens
	// A hint that the file is read from front to back: Windows' sequential scan, and read-ahead where the system has it. It
	// changes caching only, never what is read.
	bool sequential;
} sys_open_mode;

typedef struct sys_file_info
{
	uint64_t size; // bytes; 0 for a folder
	sys_kind kind;
	uint32_t attributes; // sys_attribute
	int64_t created;     // UTC in sys's time unit (time.h); SYS_TIME_UNSET where the file system keeps none
	int64_t modified;    // as created
	int64_t accessed;    // as created
} sys_file_info;

// Opens the file at path (UTF-8). Opening a folder fails with DD_IS_DIRECTORY.
dd_status sys_file_open(dd_string path, sys_open_mode mode, sys_file* out, dd_error* error);
// Closes the file and zeroes it. A file that was only read loses nothing; a written one is flushed by sys_file_flush.
void sys_file_close(sys_file* file);
// The file's length in bytes.
dd_status sys_file_size(const sys_file* file, uint64_t* size, dd_error* error);
// Reads up to out.len bytes at offset into out. *done is the count read, which is short only at the end of the file.
dd_status sys_file_read_at(const sys_file* file, uint64_t offset, dd_slice_u8 out, size_t* done, dd_error* error);
// Writes data at offset, extending the file as needed. *done is the count written; on failure it is what was written
// before the failure.
dd_status sys_file_write_at(const sys_file* file, uint64_t offset, dd_view_u8 data, size_t* done, dd_error* error);
// Sets the file's length: bytes past it are dropped, and a longer file reads zeros there.
dd_status sys_file_set_size(const sys_file* file, uint64_t size, dd_error* error);
// Makes the file's written data and metadata durable: they reach the device before the call returns.
dd_status sys_file_flush(const sys_file* file, dd_error* error);
// What the file is, as sys_file_info. Follows nothing: the handle is the file.
dd_status sys_file_get_info(const sys_file* file, sys_file_info* out, dd_error* error);
// The handle's own position, where a read or write without an offset would start: 0 for a file sys opened, and wherever
// another part of the program left a handle that is handed over. Read it before any positional call on a handed-over
// handle: on POSIX the positional calls leave it alone, but on Windows they move it, as the system moves the position of
// any synchronous handle.
dd_status sys_file_position(const sys_file* file, uint64_t* position, dd_error* error);

// Locks the whole of an open file against other processes: exclusive keeps out every other lock, shared only exclusive
// ones. A lock belongs to the open file, so the same program's second open of the file is another holder; closing the
// file releases it. Waits up to wait_ms (SYS_WAIT_INFINITE for ever, 0 not at all) and answers DD_TIMEOUT when the lock
// stays held. Windows' LockFileEx and POSIX's flock bind only opens that lock, and hold on a network folder only as far
// as its server keeps them. A lock on a file that is replaced (sys_path_replace) goes with the old file, so a file that
// is replaced whole is locked through a sibling that is never replaced or deleted, such as its path with ".lock" added:
// sys_file_open with SYS_OPEN_OR_CREATE and SYS_SHARE_ALL, then sys_file_lock. Unlike sys_instance_lock, which is one
// per user and session, the lock is the file's, whoever opens it.
dd_status sys_file_lock(const sys_file* file, bool exclusive, uint32_t wait_ms, dd_error* error);
// Releases the lock sys_file_lock took on file. Closing the file does the same.
void sys_file_unlock(const sys_file* file);

// Reads the whole of the file at path into out, a buffer of its size: *size is the file's length, and out holds that
// many bytes. A buffer too small answers DD_TOO_SMALL with *size the length it needs and nothing read, so a caller asks
// with an empty buffer, then with one that size. A file that shrinks while it is read answers DD_CHANGED, with what out
// holds unspecified; one that grows is read to the length it had.
dd_status sys_file_read_all(dd_string path, dd_slice_u8 out, size_t* size, dd_error* error);

// file as dd.h's reader: size is the file's length (0 where it cannot be read), and read_at reads at an offset, short
// only at the end of the file, a failure DD_IO with the system's words lost. The reader's ctx is file, which must stay
// open, and not move, while the reader is used.
dd_file_reader sys_file_reader(sys_file* file);

// file as dd.h's writer: write_at writes all of data at an offset, resize sets the length, and flush makes what was
// written durable (sys_file_flush). Its ctx is file, as the reader's is.
dd_file_writer sys_file_writer(sys_file* file);

#ifdef __cplusplus
}
#endif

#endif

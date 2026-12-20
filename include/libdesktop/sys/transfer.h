// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the file operations that take a while - copying, moving and deleting files and folder trees - with progress
// reported through dd.h's dd_progress, and cancelled by a token any thread may set. Each call runs on the calling thread
// and returns when it is done; sys starts no thread of its own. Paths are UTF-8, as path.h takes them, so a call's inputs
// are read during the call and nothing is kept past it. Each takes the caller's scratch for its buffers and walks.

#ifndef LIBDESKTOP_SYS_TRANSFER_H
#define LIBDESKTOP_SYS_TRANSFER_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// A request to stop an operation, set by any thread and read between the steps of the operation. Zeroed means none has
// been made, so a token is a value the caller holds for as long as it likes.
typedef struct sys_cancel
{
	uint32_t requested;
} sys_cancel;

// Requests the stop. Null is ignored.
void sys_cancel_request(sys_cancel* cancel);
// Whether the stop was requested; false for null.
bool sys_cancel_requested(const sys_cancel* cancel);

// A dd_progress that reports nothing and asks the work to stop once cancel is requested, for a library's long work that
// another thread may cancel. Its ctx is cancel, which must outlive the work.
dd_progress sys_cancel_progress(sys_cancel* cancel);

// What a transfer is asked to do. Zeroed means: replace a destination that is there, make no folders, let a move copy
// across volumes, report no progress and offer no cancel.
typedef struct sys_transfer_options
{
	// A destination that is there answers DD_EXISTS, and nothing changes.
	bool fail_if_exists;
	// The destination's missing parent folders are made first.
	bool create_folders;
	// A move that would cross volumes answers DD_IO rather than copying and then deleting the source.
	bool rename_only;
	// Null: no progress is reported. Otherwise its report hears the bytes written of the total (0 where it is not known)
	// on the thread that runs the operation, between chunks of data, so it must return quickly; false from it cancels
	// the transfer as the token does.
	const dd_progress* progress;
	// Null: the transfer cannot be cancelled but by progress.
	const sys_cancel* cancel;
} sys_transfer_options;

// What a transfer did. A cancelled transfer answers DD_OK with cancelled set: nothing is left at its destination, and a
// source is never touched until the copy it feeds is complete.
typedef struct sys_transfer_result
{
	// The bytes written to the destination. A move by rename writes none, and a delete writes none.
	uint64_t bytes;
	bool cancelled;
} sys_transfer_result;

// Copies the file at from to to, with options (null: the defaults). The copy is written to a stage beside to and renamed
// over it once complete, so a reader of to sees the old file or the whole new one, never part of one; with
// fail_if_exists, to is created exclusively instead and removed again if the copy fails. The copy keeps the source's
// modification time and attributes. A folder answers DD_IS_DIRECTORY and a missing source DD_NOT_FOUND; a copy of a file
// onto itself answers DD_INVALID_ARGUMENT. Its buffer and the stage's name are in scratch, which is given back before
// the call returns. Writes *out. Reads from and options for the duration of the call.
dd_status sys_copy_file(dd_string from, dd_string to, const sys_transfer_options* options, dd_arena* scratch,
                        sys_transfer_result* out, dd_error* error);

// Moves the file or folder at from to to: a rename, which needs both names on one volume. Where they are on different
// volumes a file is copied, in scratch as sys_copy_file copies it, and the source deleted, unless rename_only is set; a
// folder then answers DD_IO. A destination that is there is replaced by a file only when fail_if_exists is clear.
// Writes *out.
dd_status sys_move_item(dd_string from, dd_string to, const sys_transfer_options* options, dd_arena* scratch,
                        sys_transfer_result* out, dd_error* error);

// How sys_delete_items disposes of an item.
typedef enum sys_delete_mode
{
	// Removed for good: a folder with everything in it.
	SYS_DELETE_PERMANENT,
	// Moved to the Trash (trash.h). A failure is returned, and nothing is removed for good.
	SYS_DELETE_TRASH,
	// Moved to the Trash where the Trash can take it, else removed for good.
	SYS_DELETE_TRASH_OR_PERMANENT,
} sys_delete_mode;

// Disposes of each item in paths, in order: a file or a folder with its contents. The first failure stops the list and is
// returned with its words, and the items after it stay as they were. A cancel is seen between entries: the items before
// it are gone and out->cancelled is set. Progress is not reported. scratch holds the walk of folders being removed, and
// is given back before the call returns. Writes *out.
dd_status sys_delete_items(dd_view_string paths, sys_delete_mode mode, const sys_cancel* cancel, dd_arena* scratch,
                           sys_transfer_result* out, dd_error* error);

// Makes the folder at path, and any missing folder above it. A folder that is there is accepted. A file in the way of
// any part of the path answers DD_NOT_DIRECTORY.
dd_status sys_dir_create_chain(dd_string path, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif

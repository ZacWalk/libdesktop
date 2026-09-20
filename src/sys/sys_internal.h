// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what sys's portable sources share and the backends provide: the packing of results through dd_pack, the drafts
// a backend or a portable interpreter reads into scratch before a result is measured and packed (results.c), the test
// seam of the atomic publish, and the steps each backend answers. The shared vocabulary is dd.h's and base's.

#ifndef SYS_INTERNAL_H
#define SYS_INTERNAL_H

#include "libdesktop/base.h"
#include "libdesktop/sys.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The test seam of the atomic publish (test_hooks.c). sys_test_atomic_forced says whether the failure that a test set with
// sys_test_set_atomic_file_failure is failure. sys_test_fail is the DD_IO that a call the seam fails answers, with words
// a test can read: words is a literal, and error may be null.
bool sys_test_atomic_forced(sys_atomic_test_failure failure);
dd_status sys_test_fail(dd_error* error, const char* words);

// Copies text into storage, NUL-terminated after it, and sets *out to the copy. DD_TOO_SMALL when storage cannot hold the
// text and its terminator; nothing is written then.
dd_status sys_put_text(dd_slice_u8 storage, dd_string text, dd_string* out);

// Packs draft with layout through pack, as dd_pack_make does, with words in error for a result that does not fit, is
// refused or is too large. A layout that writes other than it measured is a bug, and stops the program. pack and out
// must not be null: a null answers DD_INVALID_ARGUMENT.
dd_status sys_pack_result(dd_layout_fn* layout, const void* draft, uint32_t magic, uint32_t version, dd_pack* pack,
                          const dd_block** out, dd_error* error);

// The struct a packed result begins with, or null when block is not one of this magic and version, or is too short to
// hold it. Each kind's accessors read through it.
const void* sys_block_root(const dd_block* block, uint32_t magic, uint32_t version, size_t root_size);

// The refusal of a null scratch arena: DD_INVALID_ARGUMENT, with words.
dd_status sys_no_scratch(dd_error* error);

// Gives the words a call wrote into a local error to the caller's error, which may be null: for a call whose failure is
// the caller's only once a later step decides it is.
void sys_error_copy(dd_error* to, const dd_error* from);

// A name and its value, as the environment holds them. The strings live in scratch memory.
typedef struct sys_draft_var
{
	dd_string name;
	dd_string value;
} sys_draft_var;

typedef struct sys_draft_vars
{
	const sys_draft_var* p;
	size_t len;
} sys_draft_vars;

// One entry of a listing: its name and information, the name in scratch memory.
typedef struct sys_draft_entry
{
	dd_string name;
	sys_file_info info;
} sys_draft_entry;

typedef struct sys_draft_entries
{
	const sys_draft_entry* p;
	size_t len;
} sys_draft_entries;

// The packed results (results.c), packed through pack as sys_pack_result packs.
dd_status sys_pack_listing(sys_draft_entries entries, dd_pack* pack, const dd_block** out, dd_error* error);
dd_status sys_pack_environment(sys_draft_vars vars, dd_pack* pack, const dd_block** out, dd_error* error);
dd_status sys_pack_capture(uint32_t exit_code, dd_view_u8 out, dd_view_u8 err, dd_pack* pack, const dd_block** block,
                           dd_error* error);

// The capture's input (process_win.c, process_posix.c): sys_pipe_feed writes data to the pipe until all of it is written,
// the reader has gone, or *stop is set, and never closes the pipe. It runs on the capture's writer thread. A write the
// system is holding because nobody reads the pipe is ended by sys_pipe_feed_wake, from another thread, once *stop is set;
// a wake that comes before the write starts is lost, so the capture wakes until the writer has returned.
void sys_pipe_feed(const sys_file* pipe, dd_view_u8 data, const uint32_t* stop);
void sys_pipe_feed_wake(const sys_thread* writer);

// The environment as the system keeps it, read into scratch memory (system_win.c, system_posix.c). Entries the system
// keeps for drive working folders are left out. The strings are copies in scratch.
dd_status sys_os_environment(dd_arena* scratch, sys_draft_vars* out, dd_error* error);

// One entry of a listing, the backends' step (path_win.c, path_posix.c) that sys_dir_next calls until the caller's arrays
// are full: the entry's name into name_storage and its information into *entry. *found is false once the entries are used
// up. The entry is taken only when its name fits: DD_TOO_SMALL leaves it for the next call.
dd_status sys_dir_next_one(sys_dir_iter* it, dd_slice_u8 name_storage, sys_dir_entry* entry, bool* found,
                           dd_error* error);

// sys_path_replace when replace is true, else sys_path_rename (path_win.c, path_posix.c), with *cross_volume set when
// the system refused because the two paths are on different volumes (EXDEV, ERROR_NOT_SAME_DEVICE) - the one refusal a
// move may answer with a copy.
dd_status sys_path_move_native(dd_string from, dd_string to, bool replace, bool* cross_volume, dd_error* error);

#endif

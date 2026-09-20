// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the file services' suites share - the small trees they read, whether a path is there and what it is, a
// listing's names sorted and joined, and the suites themselves. Each suite makes its files in the run's folder.

#ifndef SYS_FILES_TESTS_H
#define SYS_FILES_TESTS_H

#include "../sys_tests.h"

#ifdef __cplusplus
extern "C"
{
#endif

// Whether the path names anything, and whether it names a folder: asked of the system, not inferred.
bool files_exists(dd_string path);
bool files_is_directory(dd_string path);

// Whether this is Windows, for the cases whose answers are the system's own.
bool files_on_windows(void);

// A small tree a test reads, in a new folder of the test's own named name: a.txt, sub/b.TXT, sub/deeper/c.txt and d.log,
// with sizes 3, 5, 7 and 2. Its path is written into root; empty, with the test failed, when it cannot be made.
dd_string files_make_tree(dd_test* t, st_path* root, const char* name);

// A folder made at name in folder, written into out; empty, with the test failed, when it cannot be made.
dd_string files_make_folder(dd_test* t, st_path* out, dd_string folder, const char* name);

// The names of a listing's entries, sorted by their bytes and joined with ',', in storage: what a test compares.
dd_string files_names(const dd_block* listing, dd_slice_u8 storage);

// The entry of a listing with the name, or null.
const sys_entry* files_find(const dd_block* listing, const char* name);

// The Trash as each system keeps it (files_platform_*_tests.c): made ready for a test - Linux keeps its Trash under
// $XDG_DATA_HOME, which is set to a folder of the run's own - and an item that was trashed, found there by the name it
// had, and taken out again. False, with the test failed, when it is not there.
bool files_trash_prepare(dd_test* t);
bool files_trash_take(dd_test* t, dd_string item, const char* leaf);

// The suites of the files program.
extern const dd_test_suite files_listing_suite;
extern const dd_test_suite files_transfer_suite;
extern const dd_test_suite files_watch_trash_suite;
extern const dd_test_suite files_system_suite;
extern const dd_test_suite files_platform_suite;

#ifdef __cplusplus
}
#endif

#endif

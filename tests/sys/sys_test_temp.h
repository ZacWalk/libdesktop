// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the files a C test run makes, kept in a folder of the run's own so that no test leaves anything in the
// temporary folder every other program shares, nor touches the user's own. The folder is <prefix>-test-<time>-<n> in the
// system's temporary folder, made when a test first asks for it and removed, with all it holds, after the last test. A
// run that is killed removes nothing, so making a run's folder first removes those that runs of the same prefix left a
// day ago or more. Every libdesktop C test that makes files makes them through this helper.

#ifndef SYS_TEST_TEMP_H
#define SYS_TEST_TEMP_H

#include "dd_test.h"
#include "libdesktop/sys.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Runs the suites as dd_test_main does, with the run's folder named for prefix (such as "libdesktop-sys"), and removes
// the folder after the last test. A folder that cannot be removed fails the run. Call it from main.
int sys_test_temp_main(int argc, char** argv, const dd_test_suite* const* suites, size_t suite_count,
                       const char* prefix);

// The run's folder, made when it is first asked for: NUL-terminated, and valid until the run ends. Empty, with the test
// failed, when it cannot be made.
dd_string sys_test_temp_folder(dd_test* t);

// The path of name in the run's folder, written NUL-terminated into storage. Empty, with the test failed, when the folder
// cannot be made or the path does not fit.
dd_string sys_test_temp_path(dd_test* t, const char* name, dd_slice_u8 storage);

// A new, empty folder of the test's own in the run's folder, <name>-<n>, so that what it lists is only what the test made:
// its path, written NUL-terminated into storage. Empty, with the test failed, when it cannot be made.
dd_string sys_test_temp_dir(dd_test* t, const char* name, dd_slice_u8 storage);

// Writes bytes as the whole of the file at path, creating or replacing it; false, with the test failed, when it cannot.
bool sys_test_temp_write(dd_test* t, dd_string path, dd_view_u8 bytes);

// Removes the file or folder at path and all it holds, depth first, without following a link. A path that is not there is
// DD_OK. A read-only file is made writable to be removed. The walk's memory comes from alloc and is given back.
dd_status sys_test_remove_tree(dd_string path, const dd_allocator* alloc, dd_error* error);

#ifdef __cplusplus
}
#endif

#endif

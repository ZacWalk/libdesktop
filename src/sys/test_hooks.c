// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the test seam of the atomic publish (path.h). One failure is set for the whole process, and each stage and commit
// call of a publish asks whether it is the one. Nothing fails until a test sets one, and a call costs one atomic load.

#include "sys_internal.h"

#include "libdesktop/sys/atomic.h"

#include <string.h>

static uint32_t g_atomic_failure = SYS_ATOMIC_TEST_NONE;

void sys_test_set_atomic_file_failure(const sys_atomic_test_failure failure)
{
	sys_atomic_store_u32(&g_atomic_failure, (uint32_t)failure);
}

bool sys_test_atomic_forced(const sys_atomic_test_failure failure)
{
	return failure != SYS_ATOMIC_TEST_NONE && sys_atomic_load_u32(&g_atomic_failure) == (uint32_t)failure;
}

dd_status sys_test_fail(dd_error* error, const char* words)
{
	return dd_fail(error, DD_IO, dd_string_cstr(words));
}

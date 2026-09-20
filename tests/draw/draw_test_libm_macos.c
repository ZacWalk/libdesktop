// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the C library of the grade suites' goldens on macOS: none has been made with Apple's, so the suites that
// need one skip. A fenced file, which CMake builds for the macOS backend alone.

#include "draw_tests.h"

#include <stddef.h>

const char* draw_test_libm_digest(void)
{
	return NULL;
}

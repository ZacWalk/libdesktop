// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the suites of base and of the dd.h it stands on, and the program that runs them.

#ifndef LIBDESKTOP_TESTS_BASE_TESTS_H
#define LIBDESKTOP_TESTS_BASE_TESTS_H

#include "dd_test.h"
#include "libdesktop/base.h"

extern const dd_test_suite base_value_suite;
extern const dd_test_suite base_view_suite;
extern const dd_test_suite base_arena_suite;
extern const dd_test_suite base_pack_suite;
extern const dd_test_suite base_file_suite;
extern const dd_test_suite base_geometry_suite;

#endif

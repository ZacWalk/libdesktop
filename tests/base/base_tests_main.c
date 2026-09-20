// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: base's test program: it links libdesktop::base alone, which proves that base and dd.h stand alone as C17.

#include "base_tests.h"

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {
		&base_value_suite, &base_view_suite, &base_arena_suite,
		&base_pack_suite,  &base_file_suite, &base_geometry_suite,
	};
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"

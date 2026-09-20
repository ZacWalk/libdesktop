// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: draw's test program: every suite of the layer that needs no system, and the golden suites, which a name
// pattern selects - "draw.*" for the first, "golden.*" with --data for the second. It links libdesktop::draw alone.

#include "draw_tests.h"

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {
		&draw_kernel_suite,        &draw_surface_suite,       &draw_grade_suite,          &draw_canvas_suite,
		&draw_list_suite,          &draw_textures_suite,      &draw_raster_suite,         &draw_text_suite,
		&draw_bench_suite,         &draw_kernel_golden_suite, &draw_surface_golden_suite, &draw_grade_golden_suite,
		&draw_canvas_golden_suite, &draw_raster_golden_suite,
	};
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"

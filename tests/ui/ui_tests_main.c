// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: ui's test program: the core's suites and each family's, gathered into one run of dd_test_main.

#include "ui_tests.h"

enum
{
	UI_TESTS_MAX_SUITES = 256
};

typedef const dd_test_suite* const* family_fn(size_t* count);

int main(int argc, char** argv)
{
	static const dd_test_suite* const core[] = {
		&ui_core_window_suite,   &ui_core_layout_suite,     &ui_core_events_suite,  &ui_core_input_suite,
		&ui_core_commands_suite, &ui_core_bind_suite,       &ui_core_paint_suite,   &ui_core_snapshot_suite,
		&ui_core_agent_suite,    &ui_core_diffractor_suite, &ui_core_generic_suite,
	};
	static family_fn* const families[] = {
		ui_family_plain_suites,
		ui_family_collections_suites,
		ui_family_documents_suites,
		ui_family_pictures_suites,
	};
	static const dd_test_suite* all[UI_TESTS_MAX_SUITES];
	size_t n = 0;
	size_t i;
	for (i = 0; i < sizeof core / sizeof core[0]; ++i)
	{
		all[n] = core[i];
		n += 1;
	}
	for (i = 0; i < sizeof families / sizeof families[0]; ++i)
	{
		size_t count = 0;
		const dd_test_suite* const* list = families[i](&count);
		size_t k;
		for (k = 0; k < count && n < UI_TESTS_MAX_SUITES; ++k)
		{
			all[n] = list[k];
			n += 1;
		}
	}
	return dd_test_main(argc, argv, all, n);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"

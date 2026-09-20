// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: an application's EMBED files, as libdesktop_add_app builds them (cmake/embed_resources.cmake): registered
// with sys's resource registry before main runs - by MSVC's C initialisers, a constructor elsewhere - with nothing in
// the program calling for them, and read back by name byte for byte as the files they came from, which --data names.

#include "dd_test.h"

#include "libdesktop/sys/resources.h"

#include <string.h>

static void test_the_files_are_registered_before_main(dd_test* t)
{
	static const char* const names[] = {"embedded.txt", "embedded.bin"};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		const dd_view_u8 file = dd_test_fixture(t, names[i]);
		const dd_view_u8 embedded = sys_resource_bytes(dd_string_cstr(names[i]));
		DD_EXPECT(t, file.len != 0);
		DD_EXPECT_BYTES(t, file, embedded);
	}
}

static void test_the_text_is_terminated(dd_test* t)
{
	const dd_string text = sys_resource_text(dd_string_cstr("embedded.txt"));
	if (DD_EXPECT(t, text.len != 0))
	{
		/* The generator writes a NUL after the bytes it counts. */
		DD_EXPECT_EQ_U64(t, 0, text.p[text.len]);
		DD_EXPECT_EQ_U64(t, text.len, strlen((const char*)text.p));
	}
}

static void test_a_name_not_embedded_is_empty(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, 0, sys_resource_bytes(dd_string_cstr("not-embedded.txt")).len);
	DD_EXPECT_EQ_U64(t, 0, sys_resource_bytes(dd_string_cstr("embedded")).len);
}

static const dd_test_case embed_cases[] = {
	{"registered_before_main", test_the_files_are_registered_before_main},
	{"text_terminated", test_the_text_is_terminated},
	{"not_embedded", test_a_name_not_embedded_is_empty},
};

static const dd_test_suite embed_suite = {"platform_embed", embed_cases, sizeof embed_cases / sizeof embed_cases[0]};

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {&embed_suite};
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"

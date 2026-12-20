// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's identity on disk: its stem, whether a folder takes a file, and a file replaced through a
// staged file beside it, which leaves none behind.

#include "app_tests.h"

// app_internal.h is sys's own, so the one helper of app.c a test needs is declared here as it is defined there.
dd_status sys_app_write_file_atomic(dd_string path, dd_view_u8 data, dd_error* error);

static void identity_stem(dd_test* t)
{
	uint8_t storage[64];
	dd_string stem = {NULL, 0};
	DD_EXPECT_OK(t, sys_app_stem(dd_string_cstr("\xC3\x89"
	                                            "CLAIR Dev 2"),
	                             dd_slice_u8_make(storage, sizeof storage), &stem));
	// ASCII capitals are lowered and other bytes kept.
	DD_EXPECT_STR(t,
	              "\xC3\x89"
	              "clair dev 2",
	              stem);
	// A stem that does not fit, with its terminator, is too small.
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_app_stem(dd_string_cstr("abc"), dd_slice_u8_make(storage, 3), &stem));
}

static void identity_folder_writable(dd_test* t)
{
	uint8_t before[1024];
	uint8_t after[1024];
	st_path p;
	const dd_string folder = st_dir(t, &p, "writable");
	st_path mp;
	dd_string names_before;
	if (folder.len == 0)
	{
		return;
	}
	names_before = app_names(t, folder, dd_slice_u8_make(before, sizeof before));
	DD_EXPECT(t, sys_app_folder_writable(folder));
	// The probe leaves no file behind.
	DD_EXPECT(t, dd_string_eq(names_before, app_names(t, folder, dd_slice_u8_make(after, sizeof after))));
	DD_EXPECT(t, !sys_app_folder_writable(st_path_in(t, &mp, "no-such-folder")));
}

static void identity_atomic_replace(dd_test* t)
{
	static const char data[] = "second, which is longer";
	uint8_t names[256];
	uint8_t back[64];
	st_path fp;
	st_path pp;
	const dd_string folder = st_dir(t, &fp, "atomic");
	const dd_string path = st_join(t, &pp, folder, "settings.ini");
	dd_error error;
	memset(&error, 0, sizeof error);
	if (folder.len == 0 || !st_write_text(t, path, "first"))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_app_write_file_atomic(path, st_bytes(data), &error));
	DD_EXPECT(t, st_eq(st_read_whole(t, path, dd_slice_u8_make(back, sizeof back)), data));
	// No staged file is left beside it.
	DD_EXPECT_STR(t, "settings.ini", app_names(t, folder, dd_slice_u8_make(names, sizeof names)));
}

static void identity_atomic_without_folder(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "missing/none.ini");
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT(t, sys_app_write_file_atomic(path, st_bytes("unwritten"), &error) != DD_OK);
	DD_EXPECT(t, sys_path_info(path, &(sys_file_info){0}, NULL) != DD_OK);
}

static const dd_test_case identity_cases[] = {
	{"stem", identity_stem},
	{"folder_writable", identity_folder_writable},
	{"atomic_replace", identity_atomic_replace},
	{"atomic_without_folder", identity_atomic_without_folder},
};

const dd_test_suite app_identity_suite = {"identity", identity_cases, sizeof identity_cases / sizeof identity_cases[0]};

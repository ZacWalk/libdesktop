// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application services' cases the POSIX systems answer their own way: the family, the name, the last error
// of the calling thread and the process id, each held to what the system itself says; and a shell that ends at once
// while a descendant it started keeps writing to the same output, which the caller must not wait for; and the settings
// stores that are Windows' alone, unsupported. Fenced: CMake builds it on POSIX systems alone.

// getpid is declared only for a program that asks for POSIX, before any system header.
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "app_tests.h"

#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

// Linux keeps an instance in the user's runtime folder, which XDG_RUNTIME_DIR names, when it is private; macOS in the
// user's temporary folder, which the system names whatever the variable says.
bool app_instance_folder_prepare(dd_test* t)
{
	static bool prepared = false;
	if (prepared)
	{
		return true;
	}
	uint8_t storage[512];
	const dd_string folder = sys_test_temp_dir(t, "runtime", dd_slice_u8_make(storage, sizeof storage));
	if (folder.len == 0)
	{
		return false;
	}
	prepared = DD_EXPECT(t, chmod((const char*)folder.p, 0700) == 0 &&
	                            setenv("XDG_RUNTIME_DIR", (const char*)folder.p, 1) == 0);
	return prepared;
}

static void platform_identity(dd_test* t)
{
	const sys_environment_facts facts = sys_environment_facts_now();
#if defined(__APPLE__)
	DD_EXPECT(t, facts.family == SYS_FAMILY_MAC);
#else
	DD_EXPECT(t, facts.family == SYS_FAMILY_LINUX);
#endif
#if defined(__x86_64__)
	DD_EXPECT(t, facts.process == SYS_ARCH_X64);
#endif
}

static void platform_os_name(dd_test* t)
{
#if defined(__APPLE__)
	DD_EXPECT_STR(t, "macOS", sys_os_name());
#else
	DD_EXPECT_STR(t, "Linux", sys_os_name());
#endif
}

static void platform_last_error(dd_test* t)
{
	uint8_t storage[256];
	uint8_t expected_storage[256];
	dd_string last = {NULL, 0};
	dd_string expected = {NULL, 0};
	errno = ENOENT;
	DD_EXPECT_OK(t, sys_last_error_text(dd_slice_u8_make(storage, sizeof storage), &last));
	DD_EXPECT_OK(t, sys_error_text(ENOENT, dd_slice_u8_make(expected_storage, sizeof expected_storage), &expected));
	// The words are those for the error that was last set.
	DD_EXPECT(t, dd_string_eq(expected, last));
}

static void platform_process_id(dd_test* t)
{
	DD_EXPECT(t, sys_process_id() != 0 && sys_process_id() == (uint32_t)getpid());
}

// The shell ends at once; yes, which it started, keeps writing until its write fails.
static void platform_descendant_still_writing(dd_test* t)
{
	dd_string words[3];
	sys_process_options options;
	uint32_t code = 1;
	bool done = false;
	size_t lines = 0;
	uint64_t before;
	dd_error error;
	memset(&options, 0, sizeof options);
	memset(&error, 0, sizeof error);
	words[0] = dd_string_cstr("/bin/sh");
	words[1] = dd_string_cstr("-c");
	// Queue the marker before the descendant can fill the pipe and block the shell.
	words[2] = dd_string_cstr("echo done; yes flood &");
	options.argv.p = words;
	options.argv.len = 3;
	before = sys_monotonic_ns();
	DD_EXPECT_OK(t, app_lines_count(t, options, &code, &done, &lines, &error));
	DD_EXPECT_EQ_U64(t, 0, code);
	DD_EXPECT(t, done);
	// The call returns once the output after the exit is read.
	DD_EXPECT(t, sys_monotonic_ns() - before < UINT64_C(10000000000));
}

// The registry and the profile API are Windows' alone: their stores are unsupported here.
static void platform_settings_native_unsupported(dd_test* t)
{
	const sys_settings_config config = {64, 8192, t->alloc};
	const size_t size = sys_settings_size(&config);
	uint8_t* block = (uint8_t*)dd_alloc(t->alloc, size);
	sys_settings* settings = NULL;
	st_path p;
	if (!DD_EXPECT(t, block != NULL))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
	                 sys_settings_open_registry(dd_slice_u8_make(block, size), &config,
	                                            dd_string_cstr("Software\\libdesktop-sys-app-test"), &settings, NULL));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
	                 sys_settings_open_profile(dd_slice_u8_make(block, size), &config, st_path_in(t, &p, "profile.ini"),
	                                           &settings, NULL));
	dd_free(t->alloc, block, size);
}

static const dd_test_case platform_cases[] = {
	{"identity", platform_identity},
	{"os_name", platform_os_name},
	{"last_error", platform_last_error},
	{"process_id", platform_process_id},
	{"descendant_still_writing", platform_descendant_still_writing},
	{"settings_native_unsupported", platform_settings_native_unsupported},
};

const dd_test_suite app_platform_suite = {"platform", platform_cases, sizeof platform_cases / sizeof platform_cases[0]};

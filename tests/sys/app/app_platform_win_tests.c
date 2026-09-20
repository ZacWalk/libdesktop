// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application services' cases Windows answers its own way: its family and release, its name, the last error
// of the calling thread, and the process id, each held to what Windows itself says; and the settings stores Windows alone
// has, a registry key the test makes and deletes, and a profile file with its byte order mark; and a batch file started
// with arguments cmd.exe would otherwise read, and an instance pipe whose name another process took first. Fenced: CMake
// builds it on Windows alone.

#include "app_tests.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <stdio.h>

bool app_instance_folder_prepare(dd_test* t)
{
	(void)t;
	return true;
}

static void platform_identity(dd_test* t)
{
	const sys_environment_facts facts = sys_environment_facts_now();
	DD_EXPECT(t, facts.family == SYS_FAMILY_WINDOWS);
	// The release is one Windows 10 or later has.
	DD_EXPECT(t, facts.release == SYS_RELEASE_WINDOWS_10 || facts.release == SYS_RELEASE_WINDOWS_11 ||
	                 facts.release == SYS_RELEASE_WINDOWS_LATER);
#if defined(_M_X64)
	DD_EXPECT(t, facts.process == SYS_ARCH_X64);
#endif
}

static void platform_os_name(dd_test* t)
{
	DD_EXPECT_STR(t, "Windows", sys_os_name());
}

static void platform_last_error(dd_test* t)
{
	uint8_t storage[256];
	uint8_t expected_storage[256];
	dd_string last = {NULL, 0};
	dd_string expected = {NULL, 0};
	SetLastError(ERROR_FILE_NOT_FOUND);
	DD_EXPECT_OK(t, sys_last_error_text(dd_slice_u8_make(storage, sizeof storage), &last));
	DD_EXPECT_OK(t, sys_error_text(ERROR_FILE_NOT_FOUND, dd_slice_u8_make(expected_storage, sizeof expected_storage),
	                               &expected));
	// The words are those for the error that was last set.
	DD_EXPECT(t, dd_string_eq(expected, last));
}

static void platform_process_id(dd_test* t)
{
	DD_EXPECT(t, sys_process_id() != 0 && sys_process_id() == (uint32_t)GetCurrentProcessId());
}

// The registry key the settings test makes, under HKEY_CURRENT_USER, and its section's subkey: named for the process, and
// deleted before the test starts, in case a run left it, and when it ends.
typedef struct platform_key
{
	char name[96];
	wchar_t key[96];
	wchar_t section[112];
} platform_key;

static bool platform_key_make(platform_key* k)
{
	static const wchar_t suffix[] = L"\\reg";
	const int n = snprintf(k->name, sizeof k->name, "Software\\libdesktop-sys-app-test-%lu",
	                       (unsigned long)sys_process_id());
	if (n <= 0 || (size_t)n >= sizeof k->name)
	{
		return false;
	}
	for (int i = 0; i <= n; ++i)
	{
		k->key[i] = (wchar_t)(unsigned char)k->name[i];
		k->section[i] = k->key[i];
	}
	memcpy(k->section + n, suffix, sizeof suffix);
	return true;
}

static char platform_long[3001];

// A text longer than the registry store reads on its stack, read by a store without an allocator: the size it asks for
// is enough, and the text reads back whole.
static void platform_long_text(dd_test* t, const platform_key* k)
{
	const sys_settings_config config = {64, 8192, NULL};
	const size_t size = sys_settings_size(&config);
	uint8_t* block = (uint8_t*)dd_alloc(t->alloc, size);
	uint8_t* storage = (uint8_t*)dd_alloc(t->alloc, 16384);
	sys_settings* settings = NULL;
	dd_string text = {NULL, 0};
	size_t needed = 0;
	if (DD_EXPECT(t, block != NULL && storage != NULL) &&
	    DD_EXPECT_OK(t, sys_settings_open_registry(dd_slice_u8_make(block, size), &config, dd_string_cstr(k->name),
	                                               &settings, NULL)))
	{
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 sys_settings_get_text(settings, dd_string_cstr("reg"), dd_string_cstr("long"),
		                                       dd_slice_u8_make(storage, sizeof platform_long - 1), &text, &needed));
		DD_EXPECT(t, needed >= sizeof platform_long - 1 && needed <= 16384);
		if (needed <= 16384)
		{
			DD_EXPECT_OK(t, sys_settings_get_text(settings, dd_string_cstr("reg"), dd_string_cstr("long"),
			                                      dd_slice_u8_make(storage, needed), &text, NULL));
			DD_EXPECT_BYTES(t, dd_view_u8_make((const uint8_t*)platform_long, sizeof platform_long - 1),
			                dd_view_u8_make(text.p, text.len));
		}
	}
	dd_free(t->alloc, storage, 16384);
	dd_free(t->alloc, block, size);
}

static void platform_settings_registry(dd_test* t)
{
	memset(platform_long, 'L', sizeof platform_long - 1);
	static const uint8_t blob[] = {1, 2, 3};
	const sys_settings_config config = {64, 8192, t->alloc};
	const size_t size = sys_settings_size(&config);
	uint8_t* block = (uint8_t*)dd_alloc(t->alloc, size);
	uint8_t storage[64];
	uint8_t buffer[8];
	platform_key k;
	sys_settings* settings = NULL;
	DWORD held = 0;
	DWORD held_size = sizeof held;
	uint32_t count = 0;
	uint64_t wide = 0;
	dd_string text = {NULL, 0};
	dd_view_u8 bytes = {NULL, 0};
	if (!DD_EXPECT(t, block != NULL && platform_key_make(&k)))
	{
		dd_free(t->alloc, block, size);
		return;
	}
	(void)RegDeleteTreeW(HKEY_CURRENT_USER, k.key);
	if (DD_EXPECT_OK(t, sys_settings_open_registry(dd_slice_u8_make(block, size), &config, dd_string_cstr(k.name),
	                                               &settings, NULL)))
	{
		// A key that is missing is made; each type is written, a number as a DWORD in the section's subkey.
		DD_EXPECT(t, sys_settings_root_created(settings));
		DD_EXPECT(t, sys_settings_set_u32(settings, dd_string_cstr("reg"), dd_string_cstr("count"), 42));
		DD_EXPECT(t, sys_settings_set_text(settings, dd_string_cstr("reg"), dd_string_cstr("name"),
		                                   dd_string_cstr("Zac")));
		DD_EXPECT(t, sys_settings_set_u64(settings, dd_string_cstr("reg"), dd_string_cstr("wide"), UINT64_C(1) << 40));
		DD_EXPECT(t, sys_settings_set_bytes(settings, dd_string_cstr("reg"), dd_string_cstr("blob"),
		                                    dd_view_u8_make(blob, sizeof blob)));
		DD_EXPECT(t, RegGetValueW(HKEY_CURRENT_USER, k.section, L"count", RRF_RT_REG_DWORD, NULL, &held, &held_size) ==
		                     ERROR_SUCCESS &&
		                 held == 42);
	}
	if (DD_EXPECT_OK(t, sys_settings_open_registry(dd_slice_u8_make(block, size), &config, dd_string_cstr(k.name),
	                                               &settings, NULL)))
	{
		// A key that exists is not a new root, and each value reads back.
		DD_EXPECT(t, !sys_settings_root_created(settings));
		DD_EXPECT(t, sys_settings_get_u32(settings, dd_string_cstr("reg"), dd_string_cstr("count"), &count) &&
		                 count == 42);
		DD_EXPECT_OK(t, sys_settings_get_text(settings, dd_string_cstr("reg"), dd_string_cstr("name"),
		                                      dd_slice_u8_make(storage, sizeof storage), &text, NULL));
		DD_EXPECT_STR(t, "Zac", text);
		DD_EXPECT(t, sys_settings_get_u64(settings, dd_string_cstr("reg"), dd_string_cstr("wide"), &wide) &&
		                 wide == UINT64_C(1) << 40);
		DD_EXPECT_OK(t, sys_settings_get_bytes(settings, dd_string_cstr("reg"), dd_string_cstr("blob"),
		                                       dd_slice_u8_make(buffer, sizeof buffer), &bytes, NULL));
		DD_EXPECT_BYTES(t, dd_view_u8_make(blob, sizeof blob), bytes);
		DD_EXPECT(t, sys_settings_set_text(settings, dd_string_cstr("reg"), dd_string_cstr("long"),
		                                   dd_string_make((const uint8_t*)platform_long, sizeof platform_long - 1)));
	}
	platform_long_text(t, &k);
	(void)RegDeleteTreeW(HKEY_CURRENT_USER, k.key);
	dd_free(t->alloc, block, size);
}

static void platform_settings_profile(dd_test* t)
{
	static const uint8_t blob[] = {0, 1, 2, 0xfe, 0xff};
	static const char movie[] = "C:\\\xE6\x9D\xB1\xE4\xBA\xAC\\photo one.mp4";
	const sys_settings_config config = {64, 8192, t->alloc};
	const size_t size = sys_settings_size(&config);
	uint8_t* block = (uint8_t*)dd_alloc(t->alloc, size);
	uint8_t* file = (uint8_t*)dd_alloc(t->alloc, 4096);
	uint8_t storage[128];
	uint8_t buffer[16];
	st_path p;
	const dd_string path = st_path_in(t, &p, "profile.ini");
	sys_settings* settings = NULL;
	uint32_t count = 0;
	dd_string text = {NULL, 0};
	dd_view_u8 bytes = {NULL, 0};
	if (!DD_EXPECT(t, block != NULL && file != NULL))
	{
		dd_free(t->alloc, block, size);
		dd_free(t->alloc, file, 4096);
		return;
	}
	if (DD_EXPECT_OK(t, sys_settings_open_profile(dd_slice_u8_make(block, size), &config, path, &settings, NULL)))
	{
		// A profile file that is missing is made; a Unicode path, a line break, a number and bytes are written.
		DD_EXPECT(t, sys_settings_root_created(settings));
		DD_EXPECT(t, sys_settings_set_text(settings, dd_string_cstr("paths"), dd_string_cstr("movie"),
		                                   dd_string_cstr(movie)));
		DD_EXPECT(t, sys_settings_set_text(settings, dd_string_cstr("paths"), dd_string_cstr("note"),
		                                   dd_string_cstr("first\nsecond")));
		DD_EXPECT(t, sys_settings_set_u32(settings, dd_string_cstr("profile"), dd_string_cstr("count"), 11));
		DD_EXPECT(t, sys_settings_set_bytes(settings, dd_string_cstr("profile"), dd_string_cstr("blob"),
		                                    dd_view_u8_make(blob, sizeof blob)));
	}
	// A new profile file starts with the Unicode byte order mark.
	bytes = st_read_whole(t, path, dd_slice_u8_make(file, 4096));
	DD_EXPECT(t, bytes.len >= 2 && bytes.p[0] == 0xff && bytes.p[1] == 0xfe);
	if (DD_EXPECT_OK(t, sys_settings_open_profile(dd_slice_u8_make(block, size), &config, path, &settings, NULL)))
	{
		// An existing profile is not a new root, and each value reads back; one never written is not found.
		DD_EXPECT(t, !sys_settings_root_created(settings));
		DD_EXPECT_OK(t, sys_settings_get_text(settings, dd_string_cstr("paths"), dd_string_cstr("movie"),
		                                      dd_slice_u8_make(storage, sizeof storage), &text, NULL));
		DD_EXPECT_STR(t, movie, text);
		DD_EXPECT_OK(t, sys_settings_get_text(settings, dd_string_cstr("paths"), dd_string_cstr("note"),
		                                      dd_slice_u8_make(storage, sizeof storage), &text, NULL));
		DD_EXPECT_STR(t, "first\nsecond", text);
		DD_EXPECT(t, sys_settings_get_u32(settings, dd_string_cstr("profile"), dd_string_cstr("count"), &count) &&
		                 count == 11);
		DD_EXPECT_OK(t, sys_settings_get_bytes(settings, dd_string_cstr("profile"), dd_string_cstr("blob"),
		                                       dd_slice_u8_make(buffer, sizeof buffer), &bytes, NULL));
		DD_EXPECT_EQ_U64(t, sizeof blob, bytes.len);
		DD_EXPECT_STATUS(t, DD_NOT_FOUND,
		                 sys_settings_get_text(settings, dd_string_cstr("paths"), dd_string_cstr("absent"),
		                                       dd_slice_u8_make(storage, 8), &text, NULL));
	}
	dd_free(t->alloc, file, 4096);
	dd_free(t->alloc, block, size);
}

// Whether text holds the bytes of part.
static bool platform_holds(dd_view_u8 text, const char* part)
{
	const size_t n = strlen(part);
	for (size_t i = 0; n <= text.len && i <= text.len - n; ++i)
	{
		if (memcmp(text.p + i, part, n) == 0)
		{
			return true;
		}
	}
	return false;
}

static void platform_launch_batch(dd_test* t)
{
	st_path folder_path;
	st_path script_path;
	st_path out_path;
	st_path pwned_path;
	uint8_t out[512];
	sys_file_info info;
	dd_arena arena;
	const dd_string folder = st_dir(t, &folder_path, "batch");
	const dd_string script = st_join(t, &script_path, folder, "echo.cmd");
	const dd_string written = st_join(t, &out_path, folder, "out.txt");
	const dd_string pwned = st_join(t, &pwned_path, folder, "pwned.txt");
	const dd_string args[] = {dd_string_cstr("a&echo pwned>pwned.txt"), dd_string_cstr("50%PATH%"),
	                          dd_string_cstr("^&|<>")};
	const dd_string broken[] = {dd_string_cstr("one\r\necho pwned>pwned.txt")};
	if (!st_write_text(t, script, "@echo off\r\n>\"%~dp0out.txt\" echo %*\r\n"))
	{
		return;
	}
	dd_arena_init_growable(&arena, t->alloc, 0);
	// An argument with a line break could end cmd.exe's command, so it is refused, and nothing starts.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_launch(script, (dd_view_string){broken, 1}, folder, &arena, NULL));
	// Each argument reaches the batch file as it was given: cmd.exe runs no command and expands no variable in one.
	if (DD_EXPECT_OK(t, sys_launch(script, (dd_view_string){args, 3}, folder, &arena, NULL)))
	{
		bool done = false;
		for (int i = 0; i < 100 && !done; ++i)
		{
			sys_sleep_ms(50);
			done = sys_path_info(written, &info, NULL) == DD_OK && info.size != 0;
		}
		sys_sleep_ms(100);
		const dd_view_u8 text = st_read_whole(t, written, dd_slice_u8_make(out, sizeof out));
		DD_EXPECT(t, platform_holds(text, "a&echo pwned>pwned.txt"));
		DD_EXPECT(t, platform_holds(text, "50%PATH%"));
		DD_EXPECT(t, platform_holds(text, "^&|<>"));
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_path_info(pwned, &info, NULL));
	}
	// cmd.exe would read a command line's tail, so a batch file takes its arguments one by one.
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, sys_launch_command_line(script, dd_string_cstr("x"), folder, &arena, NULL));
	dd_arena_free(&arena);
}

static bool platform_take_request(void* ctx, dd_view_string args)
{
	(void)ctx;
	(void)args;
	return true;
}

static void platform_instance_squatted(dd_test* t)
{
	wchar_t user[256];
	wchar_t pipe[512];
	char name[64];
	DWORD length = sizeof user / sizeof user[0];
	sys_instance_receiver receiver;
	memset(&receiver, 0, sizeof receiver);
	const int n = snprintf(name, sizeof name, "libdesktop-squat-%lu", GetCurrentProcessId());
	if (!DD_EXPECT(t, n > 0 && GetUserNameW(user, &length)) ||
	    !DD_EXPECT(t, swprintf(pipe, sizeof pipe / sizeof pipe[0], L"\\\\.\\pipe\\libdesktop.request.%ls.%hs", user,
	                           name) > 0))
	{
		return;
	}
	// Another process that takes the pipe's name first is not served under it: the receiver is refused.
	const HANDLE squatter = CreateNamedPipeW(pipe, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 64, 64,
	                                         0, NULL);
	if (!DD_EXPECT(t, squatter != INVALID_HANDLE_VALUE))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_EXISTS,
	                 sys_instance_receive(dd_string_cstr(name), platform_take_request, NULL, t->alloc, &receiver,
	                                      NULL));
	sys_instance_receiver_stop(&receiver);
	CloseHandle(squatter);
}

static const dd_test_case platform_cases[] = {
	{"identity", platform_identity},
	{"os_name", platform_os_name},
	{"last_error", platform_last_error},
	{"process_id", platform_process_id},
	{"settings_registry", platform_settings_registry},
	{"settings_profile", platform_settings_profile},
	{"launch_batch", platform_launch_batch},
	{"instance_squatted", platform_instance_squatted},
};

const dd_test_suite app_platform_suite = {"platform", platform_cases, sizeof platform_cases / sizeof platform_cases[0]};

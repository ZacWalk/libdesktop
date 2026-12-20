// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the system says of itself and of the process: the packed identity, the version in words, the arguments,
// the memory in use, the user, and errors in words. Each read is fresh, so the checks say what the system says now. What
// each system answers its own way - its name, its family, its last error and its process id - is in the platform suite.

#include "app_tests.h"

// The code both systems give for a file that is not there: ERROR_FILE_NOT_FOUND, and ENOENT on the POSIX systems.
static const uint32_t info_file_not_found = 2;

static void info_pack_identity(dd_test* t)
{
	sys_environment_facts facts;
	sys_environment_facts back;
	sys_environment_facts windows;
	sys_environment_facts read;
	memset(&facts, 0, sizeof facts);
	memset(&back, 0, sizeof back);
	memset(&windows, 0, sizeof windows);
	memset(&read, 0, sizeof read);
	facts.family = SYS_FAMILY_OTHER;
	facts.release = SYS_RELEASE_OTHER;
	facts.process = SYS_ARCH_OTHER;
	facts.machine = SYS_ARCH_RISCV64;
	facts.package = SYS_PACKAGE_OTHER;
	DD_EXPECT(t, sys_environment_unpack(sys_environment_pack(&facts), &back));
	DD_EXPECT(t, back.family == facts.family && back.release == facts.release && back.process == facts.process &&
	                 back.machine == facts.machine && back.package == facts.package);
	windows.family = SYS_FAMILY_WINDOWS;
	windows.release = SYS_RELEASE_WINDOWS_11;
	windows.process = SYS_ARCH_X64;
	windows.machine = SYS_ARCH_ARM64;
	windows.package = SYS_PACKAGE_INSTALLER;
	DD_EXPECT(t, sys_environment_unpack(sys_environment_pack(&windows), &read));
	DD_EXPECT(t, read.family == SYS_FAMILY_WINDOWS && read.release == SYS_RELEASE_WINDOWS_11 &&
	                 read.process == SYS_ARCH_X64 && read.machine == SYS_ARCH_ARM64 &&
	                 read.package == SYS_PACKAGE_INSTALLER);
}

static void info_refuse_unknown_layout(dd_test* t)
{
	sys_environment_facts facts;
	sys_environment_facts out;
	uint64_t packed;
	memset(&facts, 0, sizeof facts);
	memset(&out, 0, sizeof out);
	facts.family = SYS_FAMILY_LINUX;
	packed = sys_environment_pack(&facts);
	DD_EXPECT(t, sys_environment_unpack(packed, &out));
	// A layout version this reader does not know is refused, and so is a bit past the last field.
	DD_EXPECT(t, !sys_environment_unpack((packed & ~UINT64_C(0xf)) | 2, &out));
	DD_EXPECT(t, !sys_environment_unpack(packed | (UINT64_C(1) << 27), &out));
}

static void info_version_words(dd_test* t)
{
	uint8_t storage[64];
	dd_string version = {NULL, 0};
	bool dotted = false;
	DD_EXPECT_OK(t, sys_os_version(dd_slice_u8_make(storage, sizeof storage), &version));
	// A version with a major and a minor part, such as 10.0 or 6.8.
	for (size_t i = 0; i < version.len; ++i)
	{
		dotted = dotted || version.p[i] == '.';
	}
	DD_EXPECT(t, version.len != 0 && dotted);
}

static void info_command_line(dd_test* t)
{
	dd_arena arena;
	dd_view_string args = {NULL, 0};
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT_OK(t, sys_command_line(&arena, &args));
	// The program's own name comes first.
	DD_EXPECT(t, args.len >= 1 && args.p[0].len > 0);
	dd_arena_free(&arena);
}

static void info_working_set(dd_test* t)
{
	sys_memory_usage usage;
	memset(&usage, 0, sizeof usage);
	// Where the system reports its memory, the working set is positive.
	DD_EXPECT(t, !sys_memory_usage_now(&usage) || usage.working_set > 0);
}

static void info_user_name(dd_test* t)
{
	uint8_t storage[256];
	dd_string name = {NULL, 0};
	DD_EXPECT_OK(t, sys_user_name(dd_slice_u8_make(storage, sizeof storage), &name));
	DD_EXPECT(t, name.len > 0);
}

static void info_error_words(dd_test* t)
{
	uint8_t storage[256];
	dd_string words = {NULL, 0};
	DD_EXPECT_OK(t, sys_error_text(info_file_not_found, dd_slice_u8_make(storage, sizeof storage), &words));
	// Words, without a trailing line break.
	DD_EXPECT(t, words.len != 0 && words.p[words.len - 1] != '\n' && words.p[words.len - 1] != '\r');
	// An error with no words is described by its number.
	DD_EXPECT_OK(t, sys_error_text(0x7fff0001u, dd_slice_u8_make(storage, sizeof storage), &words));
	DD_EXPECT(t, words.len != 0);
}

static const dd_test_case info_cases[] = {
	{"pack_identity", info_pack_identity}, {"refuse_unknown_layout", info_refuse_unknown_layout},
	{"version_words", info_version_words}, {"command_line", info_command_line},
	{"working_set", info_working_set},     {"user_name", info_user_name},
	{"error_words", info_error_words},
};

const dd_test_suite app_info_suite = {"info", info_cases, sizeof info_cases / sizeof info_cases[0]};

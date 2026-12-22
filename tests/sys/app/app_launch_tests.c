// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: handing things to the system - the console planned for each system, and the refusals of a call that would hand
// a program or an address to the system. No program is started here: the planning is tested with a finder of the test's
// own, and the calls that would open something are tested only where their arguments are refused.

#include "app_tests.h"

// A finder that locates the names it holds, as bin/<name>, and records each name it is asked for, joined with '|'.
typedef struct launch_finder
{
	const char* const* found;
	size_t found_count;
	uint8_t asked[256];
	size_t asked_len;
} launch_finder;

static dd_status launch_find(void* ctx, dd_string name, dd_slice_u8 storage, dd_string* path)
{
	launch_finder* f = (launch_finder*)ctx;
	if (f->asked_len != 0 && f->asked_len < sizeof f->asked)
	{
		f->asked[f->asked_len++] = '|';
	}
	for (size_t i = 0; i < name.len && f->asked_len < sizeof f->asked; ++i)
	{
		f->asked[f->asked_len++] = name.p[i];
	}
	for (size_t i = 0; i < f->found_count; ++i)
	{
		if (!dd_string_eq(dd_string_cstr(f->found[i]), name))
		{
			continue;
		}
		if (4 + name.len > storage.len)
		{
			return DD_TOO_SMALL;
		}
		memcpy(storage.p, "bin/", 4);
		memcpy(storage.p + 4, name.p, name.len);
		*path = dd_string_make(storage.p, 4 + name.len);
		return DD_OK;
	}
	return DD_NOT_FOUND;
}

// A plan, its program, its arguments joined with '|', and its folder.
typedef struct launch_planned
{
	bool found;
	uint8_t program[128];
	size_t program_len;
	uint8_t arguments[256];
	size_t arguments_len;
	uint8_t folder[128];
	size_t folder_len;
} launch_planned;

static void launch_copy(uint8_t* out, size_t* len, size_t cap, dd_string text)
{
	for (size_t i = 0; i < text.len && *len < cap; ++i)
	{
		out[(*len)++] = text.p[i];
	}
}

static void launch_plan(dd_test* t, sys_host host, const char* folder, const char* command, launch_finder* f,
                        const char* preferred, launch_planned* out)
{
	dd_arena arena;
	sys_terminal_plan plan;
	bool found = false;
	memset(out, 0, sizeof *out);
	memset(&plan, 0, sizeof plan);
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT_OK(t, sys_plan_terminal(host, dd_string_cstr(folder), dd_string_cstr(command), dd_string_cstr("Build"),
	                                  launch_find, f, dd_string_cstr(preferred), &arena, &plan, &found));
	out->found = found;
	if (found)
	{
		launch_copy(out->program, &out->program_len, sizeof out->program, plan.program);
		for (size_t i = 0; i < plan.arguments.len; ++i)
		{
			if (i != 0 && out->arguments_len < sizeof out->arguments)
			{
				out->arguments[out->arguments_len++] = '|';
			}
			launch_copy(out->arguments, &out->arguments_len, sizeof out->arguments, plan.arguments.p[i]);
		}
		launch_copy(out->folder, &out->folder_len, sizeof out->folder, plan.working_dir);
	}
	dd_arena_free(&arena);
}

static void launch_finder_init(launch_finder* f, const char* const* found, size_t count)
{
	memset(f, 0, sizeof *f);
	f->found = found;
	f->found_count = count;
}

static const char launch_folder[] = "C:\\work folder";

static void launch_windows_terminal_first(dd_test* t)
{
	static const char* const found[] = {"wt.exe", "pwsh.exe", "powershell.exe"};
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, found, 3);
	launch_plan(t, SYS_HOST_WINDOWS, launch_folder, "make all", &f, "", &plan);
	DD_EXPECT(t, plan.found);
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.program, plan.program_len), "bin/wt.exe"));
	// Windows Terminal runs the shell after "--", with the console kept open after the command ends.
	DD_EXPECT(t,
	          st_eq(dd_view_u8_make(plan.arguments, plan.arguments_len), "--|bin/pwsh.exe|-NoExit|-Command|make all"));
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.folder, plan.folder_len), launch_folder));
}

static void launch_windows_prefers_powershell_7(dd_test* t)
{
	static const char* const found[] = {"powershell.exe", "pwsh.exe"};
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, found, 2);
	launch_plan(t, SYS_HOST_WINDOWS, launch_folder, "", &f, "", &plan);
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.program, plan.program_len), "bin/pwsh.exe"));
	DD_EXPECT_EQ_U64(t, 0, plan.arguments_len);
}

static void launch_windows_falls_back(dd_test* t)
{
	static const char* const found[] = {"powershell.exe"};
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, found, 1);
	launch_plan(t, SYS_HOST_WINDOWS, launch_folder, "build", &f, "", &plan);
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.program, plan.program_len), "bin/powershell.exe"));
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.arguments, plan.arguments_len), "-NoExit|-Command|build"));
	// Each program is asked for in the order planned.
	DD_EXPECT(t, st_eq(dd_view_u8_make(f.asked, f.asked_len), "wt.exe|pwsh.exe|powershell.exe"));
}

static void launch_windows_none(dd_test* t)
{
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, NULL, 0);
	launch_plan(t, SYS_HOST_WINDOWS, launch_folder, "build", &f, "", &plan);
	DD_EXPECT(t, !plan.found);
}

static void launch_macos_opener(dd_test* t)
{
	static const char* const found[] = {"open"};
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, found, 1);
	launch_plan(t, SYS_HOST_MACOS, "/Users/someone/project", "make", &f, "", &plan);
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.program, plan.program_len), "bin/open"));
	// The application and the folder; the command is not run in it.
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.arguments, plan.arguments_len), "-a|Terminal|/Users/someone/project"));
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.folder, plan.folder_len), "/Users/someone/project"));
}

static void launch_macos_none(dd_test* t)
{
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, NULL, 0);
	launch_plan(t, SYS_HOST_MACOS, launch_folder, "make", &f, "", &plan);
	DD_EXPECT(t, !plan.found);
}

static void launch_linux_preferred(dd_test* t)
{
	static const char* const found[] = {"kitty", "xterm"};
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, found, 2);
	launch_plan(t, SYS_HOST_LINUX, "/home/someone/project", "make", &f, "kitty", &plan);
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.program, plan.program_len), "bin/kitty"));
	// A command runs in the shell, which then stays open; the list is not asked.
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.arguments, plan.arguments_len), "--|sh|-c|make; exec \"${SHELL:-sh}\""));
	DD_EXPECT(t, st_eq(dd_view_u8_make(f.asked, f.asked_len), "kitty"));
}

static void launch_linux_falls_back(dd_test* t)
{
	static const char* const found[] = {"gnome-terminal", "xterm"};
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, found, 2);
	launch_plan(t, SYS_HOST_LINUX, "/home/someone", "", &f, "no-such-terminal", &plan);
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.program, plan.program_len), "bin/gnome-terminal"));
	DD_EXPECT_EQ_U64(t, 0, plan.arguments_len);
	// The user's terminal is asked for first, then the list in its order.
	DD_EXPECT(t, st_eq(dd_view_u8_make(f.asked, f.asked_len), "no-such-terminal|x-terminal-emulator|gnome-terminal"));
}

static void launch_linux_x_terminal_emulator(dd_test* t)
{
	static const char* const found[] = {"xterm", "konsole", "x-terminal-emulator"};
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, found, 3);
	launch_plan(t, SYS_HOST_LINUX, "/home/someone", "", &f, "", &plan);
	DD_EXPECT(t, st_eq(dd_view_u8_make(plan.program, plan.program_len), "bin/x-terminal-emulator"));
}

static void launch_linux_none(dd_test* t)
{
	launch_finder f;
	launch_planned plan;
	launch_finder_init(&f, NULL, 0);
	launch_plan(t, SYS_HOST_LINUX, "/home/someone", "make", &f, "", &plan);
	DD_EXPECT(t, !plan.found);
}

static void launch_plan_needs_finder(dd_test* t)
{
	dd_arena arena;
	sys_terminal_plan plan;
	bool found = true;
	memset(&plan, 0, sizeof plan);
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_plan_terminal(SYS_HOST_LINUX, dd_string_cstr(launch_folder), dd_string_make(NULL, 0),
	                                   dd_string_make(NULL, 0), NULL, NULL, dd_string_make(NULL, 0), &arena, &plan,
	                                   &found));
	DD_EXPECT(t, !found);
	// Nowhere to say whether a console was found is refused too, before anything is written.
	launch_finder f;
	launch_finder_init(&f, NULL, 0);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_plan_terminal(SYS_HOST_LINUX, dd_string_cstr(launch_folder), dd_string_make(NULL, 0),
	                                   dd_string_make(NULL, 0), launch_find, &f, dd_string_make(NULL, 0), &arena, &plan,
	                                   NULL));
	DD_EXPECT_EQ_U64(t, 0, f.asked_len);
	dd_arena_free(&arena);
}

static void launch_refusals(dd_test* t)
{
	const dd_view_string none = {NULL, 0};
	dd_arena scratch;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_launch(dd_string_make(NULL, 0), none, dd_string_make(NULL, 0), &scratch, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_open_path(dd_string_make(NULL, 0), &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_reveal_path(dd_string_make(NULL, 0), &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_open_url(dd_string_cstr("no-scheme-here"), &error));
	// A scheme of a single letter is not a scheme.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_open_url(dd_string_cstr("x:"), &error));
	// A launch builds its command line in scratch, which it must be given.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_launch(dd_string_cstr("program"), none, dd_string_make(NULL, 0), NULL, &error));
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
}

static const dd_test_case launch_cases[] = {
	{"windows_terminal_first", launch_windows_terminal_first},
	{"windows_prefers_powershell_7", launch_windows_prefers_powershell_7},
	{"windows_falls_back", launch_windows_falls_back},
	{"windows_none", launch_windows_none},
	{"macos_opener", launch_macos_opener},
	{"macos_none", launch_macos_none},
	{"linux_preferred", launch_linux_preferred},
	{"linux_falls_back", launch_linux_falls_back},
	{"linux_x_terminal_emulator", launch_linux_x_terminal_emulator},
	{"linux_none", launch_linux_none},
	{"plan_needs_finder", launch_plan_needs_finder},
	{"refusals", launch_refusals},
};

const dd_test_suite app_launch_suite = {"launch", launch_cases, sizeof launch_cases / sizeof launch_cases[0]};

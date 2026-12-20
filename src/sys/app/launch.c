// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the console to open (launch.h): which program each system's console is, with its arguments and the folder it
// starts in, planned from the programs a finder locates. Starting it is sys_launch, the backends'.

#include "app_internal.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/program.h"

static bool has_text(dd_string text)
{
	return text.len != 0;
}

// The arguments of a console run in its shell: a command, and the console kept open after it ends.
static dd_status shell_arguments(sys_host host, dd_string command, dd_arena* arena, dd_view_string* args)
{
	const size_t n = has_text(command) ? 3 : 0;
	dd_string* items = dd_arena_array(arena, n != 0 ? n : 1, sizeof(dd_string), 8);
	if (items == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (n == 0)
	{
		*args = (dd_view_string){items, 0};
		return DD_OK;
	}
	if (host == SYS_HOST_WINDOWS)
	{
		items[0] = dd_string_cstr("-NoExit");
		items[1] = dd_string_cstr("-Command");
		items[2] = command;
	}
	else
	{
		items[0] = dd_string_cstr("-c");
		items[1] = command;
		items[2] = dd_string_cstr("exec \"${SHELL:-sh}\"");
	}
	*args = (dd_view_string){items, n};
	return DD_OK;
}

static dd_status copy_text(dd_arena* arena, dd_string text, dd_string* out)
{
	uint8_t* copy = dd_arena_alloc_uninit(arena, text.len != 0 ? text.len : 1, 1);
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (text.len != 0)
	{
		memcpy(copy, text.p, text.len);
	}
	*out = (dd_string){copy, text.len};
	return DD_OK;
}

// The first of the candidates the finder locates, as the console program: its arguments, and the folder it starts in.
static dd_status plan_first(sys_host host, dd_string folder, dd_string command, sys_find_fn find, void* ctx,
                            dd_arena* arena, const char* const* names, size_t count, bool with_shell,
                            sys_terminal_plan* plan, bool* found)
{
	for (size_t i = 0; i < count; ++i)
	{
		uint8_t storage[4096];
		dd_string path = {NULL, 0};
		if (find(ctx, dd_string_cstr(names[i]), (dd_slice_u8){storage, sizeof storage}, &path) != DD_OK)
		{
			continue;
		}
		dd_string owned = {NULL, 0};
		dd_status status = copy_text(arena, path, &owned);
		if (status != DD_OK)
		{
			return status;
		}

		dd_view_string args = {NULL, 0};
		if (with_shell && has_text(command))
		{
			status = shell_arguments(host, command, arena, &args);
			if (status != DD_OK)
			{
				return status;
			}
		}
		else
		{
			args = (dd_view_string){dd_arena_array(arena, 1, sizeof(dd_string), 8), 0};
			if (args.p == NULL)
			{
				return DD_NO_MEMORY;
			}
		}

		dd_string working = {NULL, 0};
		status = copy_text(arena, folder, &working);
		if (status != DD_OK)
		{
			return status;
		}
		*plan = (sys_terminal_plan){owned, args, working};
		*found = true;
		return DD_OK;
	}
	return DD_OK;
}

// Terminal on macOS: the system's opener, given the application and the folder to open in it. A command is not run in it.
static dd_status plan_macos(dd_string folder, sys_find_fn find, void* ctx, dd_arena* arena, sys_terminal_plan* plan,
                            bool* found)
{
	uint8_t storage[4096];
	dd_string opener = {NULL, 0};
	if (find(ctx, dd_string_cstr("open"), (dd_slice_u8){storage, sizeof storage}, &opener) != DD_OK)
	{
		return DD_OK;
	}
	dd_string program = {NULL, 0};
	dd_status status = copy_text(arena, opener, &program);
	if (status != DD_OK)
	{
		return status;
	}
	dd_string* items = dd_arena_array(arena, 3, sizeof(dd_string), 8);
	if (items == NULL)
	{
		return DD_NO_MEMORY;
	}
	items[0] = dd_string_cstr("-a");
	items[1] = dd_string_cstr("Terminal");
	status = copy_text(arena, folder, &items[2]);
	if (status != DD_OK)
	{
		return status;
	}
	dd_string working = {NULL, 0};
	status = copy_text(arena, folder, &working);
	if (status != DD_OK)
	{
		return status;
	}
	*plan = (sys_terminal_plan){program, (dd_view_string){items, 3}, working};
	*found = true;
	return DD_OK;
}

dd_status sys_plan_terminal(sys_host host, dd_string folder, dd_string command, dd_string title, sys_find_fn find,
                            void* find_ctx, dd_string preferred, dd_arena* arena, sys_terminal_plan* plan, bool* found)
{
	(void)title;
	if (found == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	*found = false;
	if (find == NULL || arena == NULL || plan == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	if (host == SYS_HOST_WINDOWS)
	{
		static const char* const windows_names[] = {"wt.exe", "pwsh.exe", "powershell.exe"};
		return plan_first(host, folder, command, find, find_ctx, arena, windows_names, 3, true, plan, found);
	}
	if (host == SYS_HOST_MACOS)
	{
		return plan_macos(folder, find, find_ctx, arena, plan, found);
	}

	// Linux: the user's $TERMINAL first, when it is set, then the usual consoles.
	if (preferred.len != 0)
	{
		dd_string path = {NULL, 0};
		uint8_t storage[4096];
		if (find(find_ctx, preferred, (dd_slice_u8){storage, sizeof storage}, &path) == DD_OK)
		{
			dd_string owned = {NULL, 0};
			dd_status status = copy_text(arena, path, &owned);
			if (status != DD_OK)
			{
				return status;
			}
			dd_view_string args = {NULL, 0};
			if (has_text(command))
			{
				status = shell_arguments(host, command, arena, &args);
				if (status != DD_OK)
				{
					return status;
				}
			}
			dd_string working = {NULL, 0};
			status = copy_text(arena, folder, &working);
			if (status != DD_OK)
			{
				return status;
			}
			*plan = (sys_terminal_plan){owned, args, working};
			*found = true;
			return DD_OK;
		}
	}
	static const char* const linux_names[] =
		{"x-terminal-emulator", "gnome-terminal", "konsole", "xfce4-terminal", "kitty",
	     "alacritty",           "wezterm",        "foot",    "xterm"};
	return plan_first(host, folder, command, find, find_ctx, arena, linux_names, 9, true, plan, found);
}

// Finds a program for the plan with the search path, ctx the scratch arena. The finder the open call uses.
static dd_status find_on_path(void* ctx, dd_string name, dd_slice_u8 storage, dd_string* path)
{
	return sys_find_executable(name, (dd_arena*)ctx, storage, path);
}

dd_status sys_open_terminal(dd_string folder, dd_string command, dd_string title, dd_arena* scratch, dd_error* error)
{
	const sys_host host = sys_launch_system_host();
	uint8_t terminal_text[1024];
	sys_terminal_plan plan;
	bool found = false;
	dd_string preferred = {NULL, 0};
	dd_string terminal = {NULL, 0};
	dd_arena_mark mark;
	dd_status status;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	if (host == SYS_HOST_LINUX &&
	    sys_env_get(dd_string_cstr("TERMINAL"), dd_slice_of(terminal_text, sizeof terminal_text), &terminal, NULL,
	                NULL) == DD_OK)
	{
		preferred = terminal;
	}
	mark = dd_arena_save(scratch);
	status = sys_plan_terminal(host, folder, command, title, find_on_path, scratch, preferred, scratch, &plan, &found);
	if (status == DD_OK && !found)
	{
		status = dd_fail(error, DD_NOT_FOUND, dd_string_cstr("no console program is installed"));
	}
	if (status == DD_OK)
	{
		status = sys_launch(plan.program, plan.arguments, plan.working_dir, scratch, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

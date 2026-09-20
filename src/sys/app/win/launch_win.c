// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: handing things to Windows (launch.h): the shell opens a file, folder or address with its handler; Explorer selects
// an item; a program starts detached, with its arguments quoted for the command line parser. The opens return as soon as the
// shell has taken them.

#include "app_win.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/program.h"

#include <shellapi.h>

enum
{
	SYS_LAUNCH_WIDE_MAX = 4096
};

// The shell's answer: above 32 is success, and the small numbers name the failure.
static dd_status shell_status(HINSTANCE result, dd_error* error)
{
	const INT_PTR code = (INT_PTR)result;
	if (code > 32)
	{
		return DD_OK;
	}
	if (code == SE_ERR_FNF || code == SE_ERR_PNF)
	{
		return app_win_fail(ERROR_FILE_NOT_FOUND, error);
	}
	if (code == SE_ERR_ACCESSDENIED)
	{
		return app_win_fail(ERROR_ACCESS_DENIED, error);
	}
	return app_win_fail(GetLastError() != ERROR_SUCCESS ? GetLastError() : ERROR_GEN_FAILURE, error);
}

// Opens target, already as the shell takes it, with parameters, converted in a frame of their own so that neither frame
// holds both.
static dd_status shell_open_with(const wchar_t* target, dd_string parameters, dd_error* error)
{
	wchar_t arguments[SYS_LAUNCH_WIDE_MAX];
	if (parameters.len != 0 && !app_win_wide(parameters, arguments, sizeof arguments / sizeof arguments[0]))
	{
		return DD_INVALID_ARGUMENT;
	}
	const HINSTANCE result = ShellExecuteW(NULL, L"open", target, parameters.len != 0 ? arguments : NULL, NULL,
	                                       SW_SHOWNORMAL);
	return shell_status(result, error);
}

static dd_status shell_open(dd_string target, dd_string parameters, dd_error* error)
{
	wchar_t wide[SYS_LAUNCH_WIDE_MAX];
	if (!app_win_wide(target, wide, sizeof wide / sizeof wide[0]))
	{
		return DD_INVALID_ARGUMENT;
	}
	return shell_open_with(wide, parameters, error);
}

dd_status sys_open_path(dd_string path, dd_error* error)
{
	if (path.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	return shell_open(path, (dd_string){NULL, 0}, error);
}

dd_status sys_open_url(dd_string url, dd_error* error)
{
	// An address opens with a scheme of two letters or more, so that a path is not taken for one.
	size_t colon = 0;
	while (colon < url.len && url.p[colon] != ':')
	{
		++colon;
	}
	if (colon < 2 || colon == url.len)
	{
		return DD_INVALID_ARGUMENT;
	}
	return shell_open(url, (dd_string){NULL, 0}, error);
}

dd_status sys_reveal_path(dd_string path, dd_error* error)
{
	if (path.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	// explorer.exe /select,"path": the item is selected in its folder's window.
	uint8_t parameters[SYS_LAUNCH_WIDE_MAX];
	ld_string_buf b = ld_string_buf_make((dd_slice_u8){parameters, sizeof parameters});
	ld_string_buf_add(&b, dd_string_cstr("/select,\""));
	ld_string_buf_add(&b, path);
	ld_string_buf_add(&b, dd_string_cstr("\""));
	if (b.truncated)
	{
		return DD_INVALID_ARGUMENT;
	}
	return shell_open(dd_string_cstr("explorer.exe"), ld_string_buf_text(&b), error);
}

// UTF-8 text as NUL-terminated UTF-16 in scratch; null when it is not valid UTF-8 or the scratch refuses it.
static wchar_t* launch_wide(dd_string text, dd_arena* scratch)
{
	int units = 0;
	wchar_t* wide;
	if (text.len > INT32_MAX)
	{
		return NULL;
	}
	if (text.len != 0)
	{
		units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)text.p, (int)text.len, NULL, 0);
		if (units <= 0)
		{
			return NULL;
		}
	}
	wide = (wchar_t*)dd_arena_array(scratch, (size_t)units + 1, sizeof(wchar_t), _Alignof(wchar_t));
	if (wide == NULL)
	{
		return NULL;
	}
	if (units != 0)
	{
		(void)MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCCH)text.p, (int)text.len, wide, units);
	}
	wide[units] = 0;
	return wide;
}

// The command line: the program and each argument quoted for the parser, separated by spaces, in scratch.
static dd_status launch_command_line(dd_string program, dd_view_string args, dd_arena* scratch, dd_string* line)
{
	dd_string* quoted = (dd_string*)dd_arena_array(scratch, args.len + 1, sizeof(dd_string), _Alignof(dd_string));
	size_t total = 0;
	uint8_t* text;
	size_t at = 0;
	dd_status status = quoted != NULL ? sys_quote_command_arg(program, scratch, &quoted[0]) : DD_NO_MEMORY;
	for (size_t i = 0; status == DD_OK && i < args.len; ++i)
	{
		status = sys_quote_command_arg(args.p[i], scratch, &quoted[i + 1]);
	}
	for (size_t i = 0; status == DD_OK && i <= args.len; ++i)
	{
		if (!dd_add_size(total, quoted[i].len + 1, &total))
		{
			status = DD_TOO_LARGE;
		}
	}
	text = status == DD_OK ? (uint8_t*)dd_arena_alloc_uninit(scratch, total, 1) : NULL;
	if (status == DD_OK && text == NULL)
	{
		status = DD_NO_MEMORY;
	}
	for (size_t i = 0; status == DD_OK && i <= args.len; ++i)
	{
		if (i != 0)
		{
			text[at++] = ' ';
		}
		if (quoted[i].len != 0)
		{
			memcpy(text + at, quoted[i].p, quoted[i].len);
		}
		at += quoted[i].len;
	}
	if (status == DD_OK)
	{
		*line = dd_string_make(text, at);
	}
	return status;
}

dd_status sys_launch(dd_string program, dd_view_string args, dd_string working_dir, dd_arena* scratch, dd_error* error)
{
	dd_string line = {NULL, 0};
	wchar_t* command = NULL;
	wchar_t* directory = NULL;
	dd_arena_mark mark;
	dd_status status;
	if (program.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	status = launch_command_line(program, args, scratch, &line);
	if (status == DD_OK)
	{
		// CreateProcess takes a command line of at most 32767 units, which it may write to.
		command = launch_wide(line, scratch);
		if (command == NULL || wcslen(command) >= 32767)
		{
			status = DD_INVALID_ARGUMENT;
		}
	}
	if (status == DD_OK && working_dir.len != 0)
	{
		directory = launch_wide(working_dir, scratch);
		if (directory == NULL)
		{
			status = DD_INVALID_ARGUMENT;
		}
	}
	if (status == DD_OK)
	{
		STARTUPINFOW startup;
		PROCESS_INFORMATION info;
		memset(&startup, 0, sizeof startup);
		memset(&info, 0, sizeof info);
		startup.cb = sizeof startup;
		if (!CreateProcessW(NULL, command, NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP, NULL, directory, &startup,
		                    &info))
		{
			status = app_win_fail(GetLastError(), error);
		}
		else
		{
			// Nothing waits for the program: its handles are closed, and it runs on.
			CloseHandle(info.hThread);
			CloseHandle(info.hProcess);
		}
	}
	dd_arena_restore(scratch, mark);
	return status;
}

sys_host sys_launch_system_host(void)
{
	return SYS_HOST_WINDOWS;
}

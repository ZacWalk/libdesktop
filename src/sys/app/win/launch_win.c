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
	sys_win_path wide_path;
	const dd_status path_status = sys_win_path_make(path, &wide_path, error);
	if (path_status != DD_OK)
	{
		return path_status;
	}
	if (GetFileAttributesW(wide_path.text) == INVALID_FILE_ATTRIBUTES)
	{
		return app_win_fail(GetLastError(), error);
	}
	// explorer.exe /select,"path": the item is selected in its folder's window; explorer requires backslashes.
	uint8_t parameters[SYS_LAUNCH_WIDE_MAX];
	ld_string_buf b = ld_string_buf_make((dd_slice_u8){parameters, sizeof parameters});
	ld_string_buf_add(&b, dd_string_cstr("/select,\""));
	for (size_t i = 0; i < path.len; ++i)
	{
		const uint8_t c = path.p[i] == '/' ? (uint8_t)'\\' : path.p[i];
		ld_string_buf_add(&b, dd_string_make(&c, 1));
	}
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

// Whether name, as Windows reads a file's name with its trailing dots and spaces dropped, ends in .bat or .cmd.
static bool names_batch(const wchar_t* name, size_t len)
{
	while (len != 0 && (name[len - 1] == L'.' || name[len - 1] == L' '))
	{
		--len;
	}
	return len >= 4 && (_wcsnicmp(name + len - 4, L".bat", 4) == 0 || _wcsnicmp(name + len - 4, L".cmd", 4) == 0);
}

// Whether the program CreateProcess would start is a batch file, which Windows hands to cmd.exe: by its name, or by the
// file the search path finds for it.
static bool is_batch(const wchar_t* program)
{
	wchar_t found[MAX_PATH];
	if (names_batch(program, wcslen(program)))
	{
		return true;
	}
	const DWORD n = SearchPathW(NULL, program, L".exe", MAX_PATH, found, NULL);
	return n != 0 && n < MAX_PATH && names_batch(found, n);
}

// Whether c, in a batch file's argument, is one cmd.exe could read as anything but itself, so the argument is quoted:
// every ASCII character but the letters, the digits and a few known to be plain, and the control characters.
static bool batch_needs_quotes(uint8_t c)
{
	static const char plain[] = "#$*+-./:?@\\_";
	if (c >= 0x80)
	{
		return false;
	}
	if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
	{
		return false;
	}
	return memchr(plain, c, sizeof plain - 1) == NULL;
}

// The command line that runs a batch file through cmd.exe with each argument kept from it: autorun and delayed expansion
// off, and the whole command in one more pair of quotes, which /c takes off. An argument with a character cmd.exe reads is
// quoted, a quote in one doubled, and % made %%cd:~,% (the empty substring of a variable that is always there) so that no
// variable is expanded. A line break could end the command, so an argument with one is refused, as is a batch file whose
// name holds a character cmd.exe reads even in quotes. In scratch.
static dd_status batch_command_line(dd_string program, dd_view_string args, dd_arena* scratch, dd_string* line)
{
	static const char lead[] = "cmd.exe /e:ON /v:OFF /d /c \"\"";
	static const char percent[] = "%%cd:~,%";
	size_t total = sizeof lead + program.len + 2;
	if (program.len == 0 || program.p[program.len - 1] == '\\' || memchr(program.p, '"', program.len) != NULL ||
	    memchr(program.p, '^', program.len) != NULL || memchr(program.p, '%', program.len) != NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (size_t i = 0; i < args.len; ++i)
	{
		const dd_string arg = args.p[i];
		// A space, the quotes, and trailing backslashes doubled before the closing quote.
		size_t room = 3 + arg.len;
		for (size_t k = 0; k < arg.len; ++k)
		{
			const uint8_t c = arg.p[k];
			if (c == '\r' || c == '\n' || c == 0)
			{
				return DD_INVALID_ARGUMENT;
			}
			// A quote takes its preceding backslashes doubled, and itself doubled; a % takes the substring.
			room += c == '"' ? arg.len + 2 : c == '%' ? sizeof percent - 1 : 1;
		}
		if (!dd_add_size(total, room + arg.len, &total))
		{
			return DD_TOO_LARGE;
		}
	}
	uint8_t* text = (uint8_t*)dd_arena_alloc_uninit(scratch, total, 1);
	size_t n = 0;
	if (text == NULL)
	{
		return DD_NO_MEMORY;
	}
	memcpy(text, lead, sizeof lead - 1);
	n = sizeof lead - 1;
	memcpy(text + n, program.p, program.len);
	n += program.len;
	text[n++] = '"';
	for (size_t i = 0; i < args.len; ++i)
	{
		const dd_string arg = args.p[i];
		bool quote = arg.len == 0 || arg.p[arg.len - 1] == '\\';
		for (size_t k = 0; k < arg.len && !quote; ++k)
		{
			quote = batch_needs_quotes(arg.p[k]);
		}
		text[n++] = ' ';
		if (quote)
		{
			text[n++] = '"';
		}
		size_t backslashes = 0;
		for (size_t k = 0; k < arg.len; ++k)
		{
			const uint8_t c = arg.p[k];
			if (c == '\\')
			{
				++backslashes;
			}
			else
			{
				if (c == '"')
				{
					for (size_t b = 0; b < backslashes; ++b)
					{
						text[n++] = '\\';
					}
					text[n++] = '"';
				}
				else if (c == '%')
				{
					memcpy(text + n, percent, sizeof percent - 2);
					n += sizeof percent - 2;
				}
				backslashes = 0;
			}
			text[n++] = c;
		}
		if (quote)
		{
			for (size_t b = 0; b < backslashes; ++b)
			{
				text[n++] = '\\';
			}
			text[n++] = '"';
		}
	}
	text[n++] = '"';
	*line = dd_string_make(text, n);
	return DD_OK;
}

// Starts the command line detached, application being the program to run when it is not the line's first name.
static dd_status start_line(const wchar_t* application, dd_string line, dd_string working_dir, dd_arena* scratch,
                            dd_error* error)
{
	wchar_t* directory = NULL;
	// CreateProcess takes a command line of at most 32767 units, which it may write to.
	wchar_t* command = memchr(line.p, 0, line.len) == NULL ? launch_wide(line, scratch) : NULL;
	if (command == NULL || wcslen(command) >= 32767)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (working_dir.len != 0)
	{
		directory = launch_wide(working_dir, scratch);
		if (directory == NULL)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	STARTUPINFOW startup;
	PROCESS_INFORMATION info;
	memset(&startup, 0, sizeof startup);
	memset(&info, 0, sizeof info);
	startup.cb = sizeof startup;
	if (!CreateProcessW(application, command, NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP, NULL, directory, &startup,
	                    &info))
	{
		return app_win_fail(GetLastError(), error);
	}
	// Nothing waits for the program: its handles are closed, and it runs on.
	CloseHandle(info.hThread);
	CloseHandle(info.hProcess);
	return DD_OK;
}

// The path of cmd.exe in the system folder, so that no cmd.exe in the working folder or on the search path is run.
static bool cmd_path(wchar_t* out, size_t cap)
{
	static const wchar_t name[] = L"\\cmd.exe";
	const UINT n = GetSystemDirectoryW(out, (UINT)cap);
	if (n == 0 || (size_t)n + sizeof name / sizeof name[0] > cap)
	{
		return false;
	}
	memcpy(out + n, name, sizeof name);
	return true;
}

dd_status sys_launch(dd_string program, dd_view_string args, dd_string working_dir, dd_arena* scratch, dd_error* error)
{
	dd_string line = {NULL, 0};
	wchar_t cmd[MAX_PATH];
	const wchar_t* application = NULL;
	dd_arena_mark mark;
	dd_status status = DD_OK;
	if (program.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	const wchar_t* wide_program = launch_wide(program, scratch);
	if (wide_program == NULL)
	{
		status = DD_INVALID_ARGUMENT;
	}
	else if (is_batch(wide_program))
	{
		status = cmd_path(cmd, sizeof cmd / sizeof cmd[0]) ? batch_command_line(program, args, scratch, &line)
		                                                   : app_win_fail(GetLastError(), error);
		application = cmd;
		if (status == DD_INVALID_ARGUMENT)
		{
			(void)dd_fail(error, status,
			              dd_string_cstr("a batch file's name or argument holds a character cmd.exe would read"));
		}
	}
	else
	{
		status = launch_command_line(program, args, scratch, &line);
	}
	if (status == DD_OK)
	{
		status = start_line(application, line, working_dir, scratch, error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status sys_launch_command_line(dd_string program, dd_string tail, dd_string working_dir, dd_arena* scratch,
                                  dd_error* error)
{
	dd_string quoted = {NULL, 0};
	dd_arena_mark mark;
	dd_status status = DD_OK;
	if (program.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	mark = dd_arena_save(scratch);
	const wchar_t* wide_program = launch_wide(program, scratch);
	if (wide_program == NULL)
	{
		status = DD_INVALID_ARGUMENT;
	}
	else if (is_batch(wide_program))
	{
		status = dd_fail(error, DD_UNSUPPORTED,
		                 dd_string_cstr("cmd.exe reads a batch file's command line; give it its arguments one by one"));
	}
	else
	{
		status = sys_quote_command_arg(program, scratch, &quoted);
	}
	uint8_t* text = NULL;
	size_t total = 0;
	if (status == DD_OK && !dd_add_size(quoted.len + 1, tail.len, &total))
	{
		status = DD_TOO_LARGE;
	}
	if (status == DD_OK)
	{
		text = (uint8_t*)dd_arena_alloc_uninit(scratch, total, 1);
		status = text != NULL ? DD_OK : DD_NO_MEMORY;
	}
	if (status == DD_OK)
	{
		memcpy(text, quoted.p, quoted.len);
		text[quoted.len] = ' ';
		if (tail.len != 0)
		{
			memcpy(text + quoted.len + 1, tail.p, tail.len);
		}
		status = start_line(NULL, dd_string_make(text, tail.len != 0 ? total : quoted.len), working_dir, scratch,
		                    error);
	}
	dd_arena_restore(scratch, mark);
	return status;
}
sys_host sys_launch_system_host(void)
{
	return SYS_HOST_WINDOWS;
}

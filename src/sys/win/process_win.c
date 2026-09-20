// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows child processes - each argument quoted into the command line as CommandLineToArgvW reads it, the
// standard streams inherited, piped or discarded through handles that only the child inherits, and the wait for and kill
// of the process.

#include "sys_win.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/process.h"
#include "libdesktop/sys/system.h"

#include <inttypes.h>
#include <stdio.h>

// The longest command line CreateProcess takes, in UTF-16 units including the terminator.
enum
{
	SYS_WIN_MAX_COMMAND = 32768,
	// The most one write of the capture's input asks for, so its stop is looked at between writes.
	SYS_WIN_FEED_CHUNK = 64 * 1024
};

static bool sys_win_needs_quotes(const wchar_t* text, const size_t units)
{
	if (units == 0)
	{
		return true;
	}
	for (size_t i = 0; i < units; ++i)
	{
		if (text[i] == L' ' || text[i] == L'\t' || text[i] == L'"')
		{
			return true;
		}
	}
	return false;
}

// Writes one argument as CommandLineToArgvW reads it back: the argument is wrapped in quotes when it needs them, and a
// backslash run before a quote is doubled, with the quote itself escaped. With out null, only counts the units.
static size_t sys_win_quote(const wchar_t* text, const size_t units, wchar_t* out)
{
	const bool quote = sys_win_needs_quotes(text, units);
	size_t written = 0;
	size_t backslashes = 0;
	if (quote)
	{
		if (out != NULL)
		{
			out[written] = L'"';
		}
		++written;
	}
	for (size_t i = 0; i < units; ++i)
	{
		if (text[i] == L'\\')
		{
			++backslashes;
			continue;
		}
		const size_t doubled = text[i] == L'"' ? backslashes * 2 + 1 : backslashes;
		for (size_t k = 0; k < doubled; ++k)
		{
			if (out != NULL)
			{
				out[written] = L'\\';
			}
			++written;
		}
		backslashes = 0;
		if (out != NULL)
		{
			out[written] = text[i];
		}
		++written;
	}
	// A backslash run at the end is doubled only where a closing quote follows it.
	const size_t trailing = quote ? backslashes * 2 : backslashes;
	for (size_t k = 0; k < trailing; ++k)
	{
		if (out != NULL)
		{
			out[written] = L'\\';
		}
		++written;
	}
	if (quote)
	{
		if (out != NULL)
		{
			out[written] = L'"';
		}
		++written;
	}
	return written;
}

// Converts UTF-8 to a NUL-terminated UTF-16 copy in scratch memory; *units counts the units without the terminator.
static dd_status sys_win_wide_in(dd_arena* scratch, const dd_string text, wchar_t** out, size_t* units)
{
	*out = NULL;
	*units = 0;
	if (text.len > INT32_MAX || (text.len != 0 && memchr(text.p, 0, text.len) != NULL))
	{
		return DD_INVALID_ARGUMENT;
	}
	int counted = 0;
	if (text.len != 0)
	{
		counted = MultiByteToWideChar(CP_UTF8, 0, (LPCCH)text.p, (int)text.len, NULL, 0);
		if (counted <= 0)
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	wchar_t* wide = dd_arena_array(scratch, (size_t)counted + 1, sizeof(wchar_t), _Alignof(wchar_t));
	if (wide == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (counted > 0 && MultiByteToWideChar(CP_UTF8, 0, (LPCCH)text.p, (int)text.len, wide, counted) != counted)
	{
		return DD_INVALID_ARGUMENT;
	}
	wide[counted] = L'\0';
	*out = wide;
	*units = (size_t)counted;
	return DD_OK;
}

// A pipe for an output the caller reads asynchronously: a named pipe whose read end is overlapped, so sys_read_wait can
// wait on it with others. Its name is random, so that no other program can take it first. The write end is opened on
// the name, inheriting as inherit says.
static dd_status sys_win_async_pipe(SECURITY_ATTRIBUTES* inherit, HANDLE* read_end, HANDLE* write_end, dd_error* error)
{
	uint8_t random[8];
	const dd_status status = sys_random_bytes((dd_slice_u8){random, sizeof random}, error);
	if (status != DD_OK)
	{
		return status;
	}
	uint64_t token = 0;
	for (size_t i = 0; i < sizeof random; ++i)
	{
		token = (token << 8) | random[i];
	}

	// The name is ASCII, made narrow and widened unit by unit.
	char narrow[64];
	wchar_t name[64];
	const int made = snprintf(narrow, sizeof narrow, "\\\\.\\pipe\\sys-%" PRIu32 "-%016" PRIx64,
	                          (uint32_t)GetCurrentProcessId(), token);
	if (made <= 0 || (size_t)made >= sizeof narrow)
	{
		return dd_fail(error, DD_IO, dd_string_cstr("The pipe could not be named."));
	}
	for (size_t i = 0; i <= (size_t)made; ++i)
	{
		name[i] = (wchar_t)(uint8_t)narrow[i];
	}
	const HANDLE server = CreateNamedPipeW(name,
	                                       PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
	                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
	                                       1, 65536, 65536, 0, NULL);
	if (server == INVALID_HANDLE_VALUE)
	{
		return sys_win_fail(error, GetLastError());
	}
	const HANDLE client = CreateFileW(name, GENERIC_WRITE, 0, inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (client == INVALID_HANDLE_VALUE)
	{
		const uint32_t code = GetLastError();
		CloseHandle(server);
		return sys_win_fail(error, code);
	}
	*read_end = server;
	*write_end = client;
	return DD_OK;
}

// Opens the handle the child inherits for one standard stream: a duplicate of the caller's own, a pipe end, or the null
// device. parent receives the caller's end of a pipe, and is null otherwise. async makes an output pipe one the caller
// reads asynchronously.
static dd_status sys_win_child_stream(const sys_stdio mode, const bool input, const bool async,
                                      SECURITY_ATTRIBUTES* inherit, HANDLE* child, HANDLE* parent,
                                      const uint32_t standard, dd_error* error)
{
	*child = NULL;
	*parent = NULL;
	switch (mode)
	{
	case SYS_STDIO_INHERIT:
	{
		const HANDLE source = GetStdHandle((uint32_t)standard);
		if (source == NULL || source == INVALID_HANDLE_VALUE)
		{
			return DD_OK;
		}
		if (!DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), child, 0, TRUE, DUPLICATE_SAME_ACCESS))
		{
			*child = NULL;
		}
		return DD_OK;
	}
	case SYS_STDIO_PIPE:
	{
		HANDLE read_end = NULL;
		HANDLE write_end = NULL;
		if (async)
		{
			const dd_status status = sys_win_async_pipe(inherit, &read_end, &write_end, error);
			if (status != DD_OK)
			{
				return status;
			}
		}
		else if (!CreatePipe(&read_end, &write_end, inherit, 0))
		{
			return sys_win_fail(error, GetLastError());
		}
		// The child's end is the one it inherits; ours must not be inherited, or the child would hold it open.
		if (input)
		{
			*child = read_end;
			*parent = write_end;
		}
		else
		{
			*child = write_end;
			*parent = read_end;
		}
		(void)SetHandleInformation(*parent, HANDLE_FLAG_INHERIT, 0);
		return DD_OK;
	}
	case SYS_STDIO_NULL:
	{
		const uint32_t access = input ? GENERIC_READ : GENERIC_WRITE;
		*child = CreateFileW(L"NUL", (uint32_t)access, FILE_SHARE_READ | FILE_SHARE_WRITE, inherit, OPEN_EXISTING, 0,
		                     NULL);
		if (*child == INVALID_HANDLE_VALUE)
		{
			return sys_win_fail(error, GetLastError());
		}
		return DD_OK;
	}
	}
	return DD_INVALID_ARGUMENT;
}

// A job object that ends every process in it when its last handle closes, so that a tree is never left behind.
static dd_status sys_win_job_make(HANDLE* job, dd_error* error)
{
	*job = CreateJobObjectW(NULL, NULL);
	if (*job == NULL)
	{
		return sys_win_fail(error, GetLastError());
	}
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
	memset(&limits, 0, sizeof limits);
	limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	if (!SetInformationJobObject(*job, JobObjectExtendedLimitInformation, &limits, sizeof limits))
	{
		const uint32_t code = GetLastError();
		CloseHandle(*job);
		*job = NULL;
		return sys_win_fail(error, code);
	}
	return DD_OK;
}

// Puts a process created suspended into its job, then lets it run, so that it runs nothing outside the job. A process that
// cannot join is ended, and its handles released.
static dd_status sys_win_start_in_job(HANDLE job, PROCESS_INFORMATION* info, dd_error* error)
{
	if (AssignProcessToJobObject(job, info->hProcess) && ResumeThread(info->hThread) != UINT32_MAX)
	{
		return DD_OK;
	}
	const uint32_t code = GetLastError();
	(void)TerminateProcess(info->hProcess, 1);
	CloseHandle(info->hThread);
	CloseHandle(info->hProcess);
	return sys_win_fail(error, code);
}

dd_status sys_process_spawn(const sys_process_options options, dd_arena* scratch, sys_process* out, dd_error* error)
{
	if (options.argv.len == 0 || options.argv.p == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}

	dd_arena* arena = scratch;
	const dd_arena_mark mark = dd_arena_save(arena);

	dd_status status = DD_OK;
	SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
	HANDLE child[3] = {NULL, NULL, NULL};
	HANDLE parent[3] = {NULL, NULL, NULL};
	const sys_stdio modes[3] = {options.in, options.out, options.err};
	const uint32_t standard[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
	bool duplicated[3] = {false, false, false};
	// The working folder, in scratch rather than in this frame.
	sys_win_path* cwd = NULL;
	PROCESS_INFORMATION process_info;
	memset(&process_info, 0, sizeof process_info);
	LPPROC_THREAD_ATTRIBUTE_LIST attributes = NULL;
	bool created = false;

	// The command line: every argument quoted, separated by spaces.
	const size_t argc = options.argv.len;
	wchar_t** args = dd_arena_array(arena, argc, sizeof(wchar_t*), _Alignof(wchar_t*));
	size_t* lengths = dd_arena_array(arena, argc, sizeof(size_t), _Alignof(size_t));
	if (args == NULL || lengths == NULL)
	{
		status = DD_NO_MEMORY;
	}
	size_t command_units = 1;
	for (size_t i = 0; status == DD_OK && i < argc; ++i)
	{
		status = sys_win_wide_in(arena, options.argv.p[i], &args[i], &lengths[i]);
		if (status == DD_OK)
		{
			command_units += sys_win_quote(args[i], lengths[i], NULL) + (i > 0 ? 1 : 0);
		}
	}
	wchar_t* command = NULL;
	// The raw text follows the arguments after a space, as it is.
	wchar_t* raw = NULL;
	size_t raw_units = 0;
	if (status == DD_OK && options.raw_arguments.len != 0)
	{
		status = sys_win_wide_in(arena, options.raw_arguments, &raw, &raw_units);
		command_units += raw_units + 1;
	}
	if (status == DD_OK && command_units > SYS_WIN_MAX_COMMAND)
	{
		status = DD_INVALID_ARGUMENT;
	}
	if (status == DD_OK)
	{
		command = dd_arena_array(arena, command_units, sizeof(wchar_t), _Alignof(wchar_t));
		if (command == NULL)
		{
			status = DD_NO_MEMORY;
		}
	}
	if (status == DD_OK)
	{
		size_t at = 0;
		for (size_t i = 0; i < argc; ++i)
		{
			if (i > 0)
			{
				command[at++] = L' ';
			}
			at += sys_win_quote(args[i], lengths[i], command + at);
		}
		if (raw_units != 0)
		{
			command[at++] = L' ';
			memcpy(command + at, raw, raw_units * sizeof(wchar_t));
			at += raw_units;
		}
		command[at] = L'\0';
	}

	// The environment block: each NAME=VALUE, NUL-terminated, and one more NUL after the last.
	wchar_t* environment = NULL;
	if (status == DD_OK && options.environment.len != 0)
	{
		size_t total = 1;
		wchar_t** entries = dd_arena_array(arena, options.environment.len, sizeof(wchar_t*), _Alignof(wchar_t*));
		size_t* entry_lengths = dd_arena_array(arena, options.environment.len, sizeof(size_t), _Alignof(size_t));
		if (entries == NULL || entry_lengths == NULL)
		{
			status = DD_NO_MEMORY;
		}
		for (size_t i = 0; status == DD_OK && i < options.environment.len; ++i)
		{
			status = sys_win_wide_in(arena, options.environment.p[i], &entries[i], &entry_lengths[i]);
			if (status == DD_OK && !dd_add_size(total, entry_lengths[i] + 1, &total))
			{
				status = DD_TOO_LARGE;
			}
		}
		if (status == DD_OK)
		{
			environment = dd_arena_array(arena, total, sizeof(wchar_t), _Alignof(wchar_t));
			if (environment == NULL)
			{
				status = DD_NO_MEMORY;
			}
			else
			{
				size_t at = 0;
				for (size_t i = 0; i < options.environment.len; ++i)
				{
					memcpy(environment + at, entries[i], (entry_lengths[i] + 1) * sizeof(wchar_t));
					at += entry_lengths[i] + 1;
				}
				environment[at] = L'\0';
			}
		}
	}

	if (status == DD_OK && options.working_dir.len != 0)
	{
		cwd = dd_arena_alloc_uninit(arena, sizeof *cwd, _Alignof(sys_win_path));
		status = cwd != NULL ? sys_win_path_make(options.working_dir, cwd, error) : DD_NO_MEMORY;
	}

	// The three standard streams, each one the child inherits.
	for (size_t i = 0; status == DD_OK && i < 3; ++i)
	{
		const sys_stdio mode = modes[i];
		status = sys_win_child_stream(mode, i == 0, i != 0 && options.async_output, &inherit, &child[i], &parent[i],
		                              standard[i], error);
		duplicated[i] = mode == SYS_STDIO_INHERIT && child[i] != NULL;
	}

	// Only the child's own handles are inherited; everything else the caller holds stays its own.
	HANDLE listed[3];
	uint32_t listed_count = 0;
	for (size_t i = 0; status == DD_OK && i < 3; ++i)
	{
		if (child[i] == NULL)
		{
			continue;
		}
		bool seen = false;
		for (uint32_t k = 0; k < listed_count; ++k)
		{
			seen = seen || listed[k] == child[i];
		}
		if (!seen)
		{
			listed[listed_count++] = child[i];
		}
	}

	STARTUPINFOEXW startup;
	memset(&startup, 0, sizeof startup);
	startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	startup.StartupInfo.hStdInput = child[0];
	startup.StartupInfo.hStdOutput = child[1];
	startup.StartupInfo.hStdError = child[2];
	uint32_t flags = CREATE_UNICODE_ENVIRONMENT;
	if (options.no_window)
	{
		flags |= CREATE_NO_WINDOW;
	}
	// A tree's program starts suspended, so that it is in its job before it runs anything of its own.
	if (options.kill_tree)
	{
		flags |= CREATE_SUSPENDED;
	}
	startup.StartupInfo.cb = sizeof(STARTUPINFOW);
	HANDLE job = NULL;
	if (status == DD_OK && options.kill_tree)
	{
		status = sys_win_job_make(&job, error);
	}

	if (status == DD_OK && listed_count > 0)
	{
		SIZE_T size = 0;
		(void)InitializeProcThreadAttributeList(NULL, 1, 0, &size);
		attributes = dd_arena_alloc(arena, size, sizeof(void*));
		if (attributes == NULL)
		{
			status = DD_NO_MEMORY;
		}
		else if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size) ||
		         !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, listed,
		                                    listed_count * sizeof(HANDLE), NULL, NULL))
		{
			status = sys_win_fail(error, GetLastError());
		}
		else
		{
			startup.lpAttributeList = attributes;
			startup.StartupInfo.cb = sizeof(STARTUPINFOEXW);
			flags |= EXTENDED_STARTUPINFO_PRESENT;
		}
	}

	if (status == DD_OK)
	{
		// With no handle listed nothing is inherited: TRUE without a list would hand the child every inheritable handle.
		if (CreateProcessW(NULL, command, NULL, NULL, listed_count > 0 ? TRUE : FALSE, (uint32_t)flags, environment,
		                   cwd != NULL ? cwd->text : NULL, &startup.StartupInfo, &process_info))
		{
			created = true;
		}
		else
		{
			status = sys_win_fail(error, GetLastError());
		}
	}
	if (created && job != NULL)
	{
		status = sys_win_start_in_job(job, &process_info, error);
		created = status == DD_OK;
	}

	// The child has its own copies of its ends now, so the caller's are released whether or not it started.
	for (size_t i = 0; i < 3; ++i)
	{
		if (child[i] != NULL && (modes[i] != SYS_STDIO_INHERIT || duplicated[i]))
		{
			CloseHandle(child[i]);
		}
	}
	if (attributes != NULL)
	{
		DeleteProcThreadAttributeList(attributes);
	}

	if (created)
	{
		CloseHandle(process_info.hThread);
		memset(out, 0, sizeof *out);
		out->handle = (uintptr_t)process_info.hProcess;
		out->id = (uint32_t)process_info.dwProcessId;
		out->tree = options.kill_tree;
		out->job = (uintptr_t)job;
		if (modes[0] == SYS_STDIO_PIPE)
		{
			out->in.native = (uintptr_t)parent[0];
		}
		if (modes[1] == SYS_STDIO_PIPE)
		{
			out->out.native = (uintptr_t)parent[1];
		}
		if (modes[2] == SYS_STDIO_PIPE)
		{
			out->err.native = (uintptr_t)parent[2];
		}
	}
	else
	{
		if (job != NULL)
		{
			CloseHandle(job);
		}
		for (size_t i = 0; i < 3; ++i)
		{
			if (parent[i] != NULL)
			{
				CloseHandle(parent[i]);
			}
		}
	}

	dd_arena_restore(arena, mark);
	return created ? DD_OK : status;
}

dd_status sys_process_wait(sys_process* process, const uint32_t timeout_ms, uint32_t* exit_code, dd_error* error)
{
	if (!process->finished)
	{
		if (process->handle == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		const uint32_t result = WaitForSingleObject((HANDLE)process->handle, (uint32_t)timeout_ms);
		if (result == WAIT_TIMEOUT)
		{
			return DD_TIMEOUT;
		}
		if (result != WAIT_OBJECT_0)
		{
			return sys_win_fail(error, GetLastError());
		}
		DWORD code = 0;
		if (!GetExitCodeProcess((HANDLE)process->handle, &code))
		{
			return sys_win_fail(error, GetLastError());
		}
		process->exit_code = (uint32_t)code;
		process->finished = true;
	}
	if (exit_code != NULL)
	{
		*exit_code = process->exit_code;
	}
	return DD_OK;
}

dd_status sys_process_kill(sys_process* process, dd_error* error)
{
	if (process->finished || process->handle == 0)
	{
		return DD_OK;
	}
	const HANDLE handle = (HANDLE)process->handle;
	// A tree is ended through its job, which ends every process in it.
	const BOOL killed = process->job != 0 ? TerminateJobObject((HANDLE)process->job, 1) : TerminateProcess(handle, 1);
	if (!killed)
	{
		// A process that has just ended refuses termination; that is the outcome asked for.
		const uint32_t code = GetLastError();
		if (WaitForSingleObject(handle, 0) == WAIT_OBJECT_0)
		{
			return DD_OK;
		}
		return sys_win_fail(error, code);
	}
	return DD_OK;
}

void sys_process_close(sys_process* process)
{
	if (process->handle != 0)
	{
		CloseHandle((HANDLE)process->handle);
	}
	// Closing the last handle of a tree's job ends whatever of the tree still runs.
	if (process->job != 0)
	{
		CloseHandle((HANDLE)process->job);
	}
	sys_file_close(&process->in);
	sys_file_close(&process->out);
	sys_file_close(&process->err);
	memset(process, 0, sizeof *process);
}

dd_status sys_pipe_read(const sys_file* pipe, dd_slice_u8 out, size_t* done, dd_error* error)
{
	*done = 0;
	if (pipe->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (out.len == 0)
	{
		return DD_OK;
	}
	const uint32_t want = out.len > 0x7fffffffu ? 0x7fffffffu : (uint32_t)out.len;
	DWORD got = 0;
	if (!ReadFile((HANDLE)pipe->native, out.p, (uint32_t)want, &got, NULL))
	{
		const uint32_t code = GetLastError();
		// The other end has closed: the stream has ended, which is an empty read rather than a failure.
		if (code == ERROR_BROKEN_PIPE || code == ERROR_HANDLE_EOF)
		{
			return DD_OK;
		}
		return sys_win_fail(error, code);
	}
	const uint32_t transferred = got;
	*done = transferred;
	return DD_OK;
}

dd_status sys_pipe_write(const sys_file* pipe, dd_view_u8 data, size_t* done, dd_error* error)
{
	*done = 0;
	if (pipe->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t total = 0;
	while (total < data.len)
	{
		const size_t left = data.len - total;
		const uint32_t chunk = left > 0x7fffffffu ? 0x7fffffffu : (uint32_t)left;
		DWORD put = 0;
		if (!WriteFile((HANDLE)pipe->native, data.p + total, (uint32_t)chunk, &put, NULL))
		{
			*done = total;
			return sys_win_fail(error, GetLastError());
		}
		const uint32_t written = put;
		if (written == 0)
		{
			*done = total;
			return DD_IO;
		}
		total += written;
		*done = total;
	}
	return DD_OK;
}

void sys_pipe_feed(const sys_file* pipe, dd_view_u8 data, const uint32_t* stop)
{
	size_t total = 0;
	while (pipe->native != 0 && total < data.len && sys_atomic_load_u32(stop) == 0)
	{
		const size_t left = data.len - total;
		const DWORD chunk = left > SYS_WIN_FEED_CHUNK ? SYS_WIN_FEED_CHUNK : (DWORD)left;
		DWORD put = 0;
		// A write the reader leaves waiting is failed by sys_pipe_feed_wake's CancelSynchronousIo.
		if (!WriteFile((HANDLE)pipe->native, data.p + total, chunk, &put, NULL) || put == 0)
		{
			return;
		}
		total += put;
	}
}

void sys_pipe_feed_wake(const sys_thread* writer)
{
	if (writer->native != 0)
	{
		(void)CancelSynchronousIo((HANDLE)writer->native);
	}
}

// The state of an asynchronous read, kept in the sys_read's state words: the overlapped structure the read completes into,
// and the event the system signals when it does.
typedef struct sys_win_read_state
{
	OVERLAPPED overlapped;
	HANDLE event;
} sys_win_read_state;

_Static_assert(sizeof(sys_win_read_state) <= sizeof(((sys_read*)0)->state), "a read's state must fit its state words");

static sys_win_read_state* sys_win_read_state_of(sys_read* read)
{
	return (sys_win_read_state*)(void*)read->state;
}

dd_status sys_read_init(sys_read* read, const sys_file* pipe, dd_slice_u8 buffer, dd_error* error)
{
	memset(read, 0, sizeof *read);
	if (pipe->native == 0 || buffer.p == NULL || buffer.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	sys_win_read_state* state = sys_win_read_state_of(read);
	state->event = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (state->event == NULL)
	{
		return sys_win_fail(error, GetLastError());
	}
	read->pipe = *pipe;
	read->buffer = buffer;
	return DD_OK;
}

void sys_read_destroy(sys_read* read)
{
	if (read->pending)
	{
		(void)sys_read_cancel(read, NULL);
	}
	const sys_win_read_state* state = sys_win_read_state_of(read);
	if (state->event != NULL)
	{
		CloseHandle(state->event);
	}
	memset(read, 0, sizeof *read);
}

dd_status sys_read_start(sys_read* read, dd_error* error)
{
	read->done = 0;
	read->pending = false;
	sys_win_read_state* state = sys_win_read_state_of(read);
	if (state->event == NULL || read->pipe.native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	ResetEvent(state->event);
	memset(&state->overlapped, 0, sizeof state->overlapped);
	state->overlapped.hEvent = state->event;
	const uint32_t want = read->buffer.len > 0x7fffffffu ? 0x7fffffffu : (uint32_t)read->buffer.len;
	DWORD got = 0;
	if (ReadFile((HANDLE)read->pipe.native, read->buffer.p, (uint32_t)want, &got, &state->overlapped))
	{
		const uint32_t transferred = got;
		read->done = transferred;
		return DD_OK;
	}
	const uint32_t code = GetLastError();
	if (code == ERROR_IO_PENDING)
	{
		read->pending = true;
		return DD_OK;
	}
	// The other end has closed: the stream has ended, which is an empty read rather than a failure.
	if (code == ERROR_BROKEN_PIPE || code == ERROR_HANDLE_EOF)
	{
		return DD_OK;
	}
	return sys_win_fail(error, code);
}

dd_status sys_read_wait(sys_read_list list, sys_process* watched, uint32_t timeout_ms, size_t* index, dd_error* error)
{
	sys_read* const* reads = list.p;
	const size_t count = list.len;
	*index = count;
	const bool watching = watched != NULL && !watched->finished && watched->handle != 0;
	if (count + (watching ? 1 : 0) > MAXIMUM_WAIT_OBJECTS)
	{
		return DD_LIMIT;
	}

	// The pending reads' events, then the process: a read that is ready is reported before the process ends.
	HANDLE handles[MAXIMUM_WAIT_OBJECTS];
	size_t slots[MAXIMUM_WAIT_OBJECTS];
	uint32_t waiting = 0;
	for (size_t i = 0; i < count; ++i)
	{
		if (!reads[i]->pending)
		{
			continue;
		}
		handles[waiting] = sys_win_read_state_of(reads[i])->event;
		slots[waiting++] = i;
	}
	if (watching)
	{
		handles[waiting] = (HANDLE)watched->handle;
		slots[waiting++] = count;
	}
	if (waiting == 0)
	{
		return DD_INVALID_ARGUMENT;
	}

	const uint32_t result = WaitForMultipleObjects((uint32_t)waiting, handles, FALSE,
	                                               (uint32_t)(timeout_ms == SYS_WAIT_INFINITE ? INFINITE : timeout_ms));
	if (result == WAIT_TIMEOUT)
	{
		return DD_TIMEOUT;
	}
	if (result >= WAIT_OBJECT_0 + waiting)
	{
		return sys_win_fail(error, GetLastError());
	}
	*index = slots[result - WAIT_OBJECT_0];
	if (watching && *index == count)
	{
		DWORD code = 0;
		if (GetExitCodeProcess((HANDLE)watched->handle, &code))
		{
			watched->exit_code = (uint32_t)code;
			watched->finished = true;
		}
	}
	return DD_OK;
}

dd_status sys_read_finish(sys_read* read, dd_error* error)
{
	if (!read->pending)
	{
		return DD_OK;
	}
	DWORD got = 0;
	if (GetOverlappedResult((HANDLE)read->pipe.native, &sys_win_read_state_of(read)->overlapped, &got, FALSE))
	{
		const uint32_t transferred = got;
		read->done = transferred;
		read->pending = false;
		return DD_OK;
	}
	const uint32_t code = GetLastError();
	if (code == ERROR_IO_INCOMPLETE)
	{
		return DD_TIMEOUT;
	}
	read->pending = false;
	read->done = 0;
	if (code == ERROR_BROKEN_PIPE || code == ERROR_HANDLE_EOF)
	{
		return DD_OK;
	}
	return sys_win_fail(error, code);
}

dd_status sys_read_cancel(sys_read* read, dd_error* error)
{
	if (!read->pending)
	{
		return DD_OK;
	}
	HANDLE pipe = (HANDLE)read->pipe.native;
	OVERLAPPED* overlapped = &sys_win_read_state_of(read)->overlapped;
	if (!CancelIoEx(pipe, overlapped))
	{
		// A read that has completed has nothing to cancel; its result is taken below.
		const uint32_t code = GetLastError();
		if (code != ERROR_NOT_FOUND)
		{
			return sys_win_fail(error, code);
		}
	}
	// Waiting for the cancel to take effect leaves the overlapped structure free. A read that completed first keeps its bytes.
	DWORD got = 0;
	const BOOL completed = GetOverlappedResult(pipe, overlapped, &got, TRUE);
	const uint32_t transferred = got;
	read->done = completed ? transferred : 0;
	read->pending = false;
	return DD_OK;
}

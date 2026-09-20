// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the agent's pipes on Windows. The process's standard input and output are claimed for the protocol: the
// client's lines come through a pipe the platform's reader thread blocks on - fed by a thread of this file's that reads
// the real standard input, so that releasing the claim can end a read that is waiting - and the protocol is written to
// a duplicate of the real standard output, while whatever else prints goes to standard error. It is fenced: it calls
// the system.

#include "win_internal.h"

#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <string.h>

typedef struct stdio_state
{
	bool claimed;
	HANDLE input;      /* a duplicate of the real standard input, read by the helper */
	HANDLE pipe_read;  /* what the platform's reader gets */
	HANDLE pipe_write; /* the helper's end */
	HANDLE helper;
	HANDLE saved_output; /* the real standard output, put back at release */
	HANDLE null_error;   /* standard error when the process had none */
	int saved_fd;
	bool replaced_error;
} stdio_state;

static stdio_state agent_stdio;

static HANDLE duplicate(HANDLE h)
{
	if (h == NULL || h == INVALID_HANDLE_VALUE)
	{
		return INVALID_HANDLE_VALUE;
	}
	HANDLE process = GetCurrentProcess();
	HANDLE result = INVALID_HANDLE_VALUE;
	return DuplicateHandle(process, h, process, &result, 0, FALSE, DUPLICATE_SAME_ACCESS) ? result
	                                                                                      : INVALID_HANDLE_VALUE;
}

static DWORD WINAPI input_helper(LPVOID arg)
{
	(void)arg;
	BYTE chunk[4096];
	for (;;)
	{
		DWORD got = 0;
		if (!ReadFile(agent_stdio.input, chunk, sizeof chunk, &got, NULL) || got == 0)
		{
			break;
		}
		DWORD off = 0;
		bool failed = false;
		while (off < got)
		{
			DWORD wrote = 0;
			if (!WriteFile(agent_stdio.pipe_write, chunk + off, got - off, &wrote, NULL) || wrote == 0)
			{
				failed = true;
				break;
			}
			off += wrote;
		}
		if (failed)
		{
			break;
		}
	}
	/* The reader sees the end of its input. */
	CloseHandle(agent_stdio.pipe_write);
	agent_stdio.pipe_write = NULL;
	return 0;
}

dd_status pf_native_stdio_claim(sys_file* in, sys_file* out)
{
	stdio_state* s = &agent_stdio;
	if (s->claimed)
	{
		return DD_EXISTS;
	}
	memset(s, 0, sizeof *s);
	s->saved_fd = -1;
	/* Without an input - a tool called once, which only writes - nothing is read, and a process with none is no worse
	   for it. */
	const bool reads = in != NULL;
	HANDLE real_in = GetStdHandle(STD_INPUT_HANDLE);
	HANDLE real_out = GetStdHandle(STD_OUTPUT_HANDLE);
	HANDLE out_dup = duplicate(real_out);
	s->input = reads ? duplicate(real_in) : INVALID_HANDLE_VALUE;
	if ((reads && s->input == INVALID_HANDLE_VALUE) || out_dup == INVALID_HANDLE_VALUE)
	{
		if (s->input != INVALID_HANDLE_VALUE)
		{
			CloseHandle(s->input);
		}
		if (out_dup != INVALID_HANDLE_VALUE)
		{
			CloseHandle(out_dup);
		}
		memset(s, 0, sizeof *s);
		return DD_IO;
	}
	if (reads)
	{
		if (!CreatePipe(&s->pipe_read, &s->pipe_write, NULL, 64 * 1024))
		{
			CloseHandle(s->input);
			CloseHandle(out_dup);
			memset(s, 0, sizeof *s);
			return DD_IO;
		}
		s->helper = CreateThread(NULL, 0, input_helper, NULL, 0, NULL);
		if (s->helper == NULL)
		{
			CloseHandle(s->pipe_read);
			CloseHandle(s->pipe_write);
			CloseHandle(s->input);
			CloseHandle(out_dup);
			memset(s, 0, sizeof *s);
			return DD_IO;
		}
	}

	/* Only the protocol reaches the client's end of standard output: what else writes there - the C runtime's stream,
	   and the system's handle - goes to standard error from now on, or nowhere where there is none. */
	HANDLE error = GetStdHandle(STD_ERROR_HANDLE);
	if (error == NULL || error == INVALID_HANDLE_VALUE)
	{
		error = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		s->null_error = error;
		SetStdHandle(STD_ERROR_HANDLE, error);
		s->replaced_error = true;
	}
	s->saved_output = real_out;
	SetStdHandle(STD_OUTPUT_HANDLE, error);
	fflush(stdout);
	FILE* reopened = NULL;
	if (_fileno(stdout) < 0)
	{
		freopen_s(&reopened, "NUL", "w", stdout);
	}
	const int out_fd = _fileno(stdout);
	if (out_fd >= 0)
	{
		s->saved_fd = _dup(out_fd);
		HANDLE error_dup = duplicate(error);
		const int error_fd = error_dup != INVALID_HANDLE_VALUE ? _open_osfhandle((intptr_t)error_dup, _O_TEXT) : -1;
		/* Replacing the descriptor closes the handle the runtime held; the protocol keeps its own. */
		if (error_fd >= 0)
		{
			_dup2(error_fd, out_fd);
			_close(error_fd);
		}
		else if (error_dup != INVALID_HANDLE_VALUE)
		{
			CloseHandle(error_dup);
		}
	}
	setvbuf(stdout, NULL, _IONBF, 0);

	s->claimed = true;
	if (in != NULL)
	{
		in->native = (uintptr_t)s->pipe_read;
	}
	out->native = (uintptr_t)out_dup;
	return DD_OK;
}

void pf_native_stdio_release(void)
{
	stdio_state* s = &agent_stdio;
	if (!s->claimed)
	{
		return;
	}
	/* A read that is waiting is cancelled until the helper is gone: it may be between two reads when it is asked. */
	bool gone = s->helper == NULL;
	for (int attempt = 0; attempt < 100 && !gone; ++attempt)
	{
		CancelSynchronousIo(s->helper);
		gone = WaitForSingleObject(s->helper, 20) == WAIT_OBJECT_0;
	}
	if (gone && s->helper != NULL)
	{
		CloseHandle(s->helper);
		CloseHandle(s->input);
	}
	/* Standard output is the process's again. */
	SetStdHandle(STD_OUTPUT_HANDLE, s->saved_output);
	if (s->saved_fd >= 0)
	{
		const int out_fd = _fileno(stdout);
		if (out_fd >= 0)
		{
			_dup2(s->saved_fd, out_fd);
		}
		_close(s->saved_fd);
	}
	if (s->replaced_error)
	{
		SetStdHandle(STD_ERROR_HANDLE, NULL);
		if (s->null_error != NULL)
		{
			CloseHandle(s->null_error);
		}
	}
	memset(s, 0, sizeof *s);
}

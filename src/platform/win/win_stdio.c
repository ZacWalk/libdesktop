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

typedef struct stdio_helper_ctx
{
	LONG refs; /* 2 initially: 1 for stdio_state, 1 for input_helper */
	uint32_t stopping;
	HANDLE input;      /* a duplicate of the real standard input, read by the helper */
	HANDLE pipe_write; /* owned atomically via InterlockedExchangePointer; closed once */
} stdio_helper_ctx;

typedef struct stdio_state
{
	bool claimed;
	stdio_helper_ctx* ctx;
	HANDLE pipe_read; /* what the platform's reader gets */
	HANDLE helper;
	HANDLE saved_output; /* the real standard output, put back at release */
	HANDLE null_error;   /* standard error when the process had none */
	int saved_fd;
	bool replaced_error;
} stdio_state;

static stdio_state agent_stdio;

static void helper_ctx_release(stdio_helper_ctx* ctx)
{
	if (ctx == NULL || InterlockedDecrement(&ctx->refs) != 0)
	{
		return;
	}
	HANDLE pw = (HANDLE)InterlockedExchangePointer((PVOID*)&ctx->pipe_write, NULL);
	if (pw != NULL)
	{
		CloseHandle(pw);
	}
	if (ctx->input != NULL && ctx->input != INVALID_HANDLE_VALUE)
	{
		CloseHandle(ctx->input);
	}
	HeapFree(GetProcessHeap(), 0, ctx);
}

static void helper_close_pipe_write(stdio_helper_ctx* ctx)
{
	HANDLE pw = (HANDLE)InterlockedExchangePointer((PVOID*)&ctx->pipe_write, NULL);
	if (pw != NULL)
	{
		CloseHandle(pw);
	}
}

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
	stdio_helper_ctx* ctx = (stdio_helper_ctx*)arg;
	BYTE chunk[4096];
	while (sys_atomic_load_u32(&ctx->stopping) == 0)
	{
		DWORD got = 0;
		if (!ReadFile(ctx->input, chunk, sizeof chunk, &got, NULL) || got == 0 ||
		    sys_atomic_load_u32(&ctx->stopping) != 0)
		{
			break;
		}
		HANDLE pw = ctx->pipe_write;
		if (pw == NULL)
		{
			break;
		}
		DWORD off = 0;
		bool failed = false;
		while (off < got && sys_atomic_load_u32(&ctx->stopping) == 0)
		{
			DWORD wrote = 0;
			if (!WriteFile(pw, chunk + off, got - off, &wrote, NULL) || wrote == 0)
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
	helper_close_pipe_write(ctx);
	helper_ctx_release(ctx);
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
	HANDLE input_dup = reads ? duplicate(real_in) : INVALID_HANDLE_VALUE;
	if ((reads && input_dup == INVALID_HANDLE_VALUE) || out_dup == INVALID_HANDLE_VALUE)
	{
		if (input_dup != INVALID_HANDLE_VALUE)
		{
			CloseHandle(input_dup);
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
		HANDLE pipe_write = NULL;
		if (!CreatePipe(&s->pipe_read, &pipe_write, NULL, 64 * 1024))
		{
			CloseHandle(input_dup);
			CloseHandle(out_dup);
			memset(s, 0, sizeof *s);
			return DD_IO;
		}
		stdio_helper_ctx* ctx = (stdio_helper_ctx*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *ctx);
		if (ctx == NULL)
		{
			CloseHandle(s->pipe_read);
			CloseHandle(pipe_write);
			CloseHandle(input_dup);
			CloseHandle(out_dup);
			memset(s, 0, sizeof *s);
			return DD_NO_MEMORY;
		}
		ctx->refs = 2;
		ctx->input = input_dup;
		ctx->pipe_write = pipe_write;
		s->ctx = ctx;
		s->helper = CreateThread(NULL, 0, input_helper, ctx, 0, NULL);
		if (s->helper == NULL)
		{
			ctx->refs = 1;
			helper_ctx_release(ctx);
			CloseHandle(s->pipe_read);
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
	if (s->ctx != NULL)
	{
		sys_atomic_store_u32(&s->ctx->stopping, 1);
	}
	/* A read that is waiting is cancelled until the helper is gone: it may be between two reads when it is asked. */
	bool gone = s->helper == NULL;
	for (int attempt = 0; attempt < 100 && !gone; ++attempt)
	{
		CancelSynchronousIo(s->helper);
		gone = WaitForSingleObject(s->helper, 20) == WAIT_OBJECT_0;
	}
	if (s->ctx != NULL)
	{
		/* Always close the pipe's write end so reader_main receives EOF and never deadlocks on join. */
		helper_close_pipe_write(s->ctx);
		helper_ctx_release(s->ctx);
		s->ctx = NULL;
	}
	if (s->helper != NULL)
	{
		CloseHandle(s->helper);
		s->helper = NULL;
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

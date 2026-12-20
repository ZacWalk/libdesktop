// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a single instance on Windows (instance.h). The lock is a named mutex in the session's namespace; the requests
// travel over a named pipe that the first instance serves on a loop of its own, one connection at a time, and answers each
// with a byte. Both names carry the user's name, so two users of one machine do not meet.

#include "app_win.h"

#include <inttypes.h>
#include <stdio.h>

enum
{
	SYS_INSTANCE_PIPE_SLEEP_MS = 50,
	SYS_INSTANCE_PIPE_BUFFER = 65536
};

// The session's mutex for a name: the lock, and the instance's identity.
static bool mutex_name(dd_string name, wchar_t* out, size_t cap)
{
	char text[256];
	const int n = snprintf(text, sizeof text, "Local\\libdesktop.instance.%.*s", (int)name.len, (const char*)name.p);
	return n > 0 && (size_t)n < sizeof text && app_win_wide((dd_string){(const uint8_t*)text, (size_t)n}, out, cap);
}

// The pipe a receiver serves: per user, so two users of one machine do not share a name.
static bool pipe_name(dd_string name, wchar_t* out, size_t cap)
{
	wchar_t user[256];
	DWORD length = sizeof user / sizeof user[0];
	if (!GetUserNameW(user, &length))
	{
		return false;
	}
	char text[512];
	char user_text[256];
	dd_string user_utf8 = {NULL, 0};
	uint8_t user_buffer[256];
	if (app_win_text(user, length != 0 ? length - 1 : 0, (dd_slice_u8){user_buffer, sizeof user_buffer}, &user_utf8) !=
	    DD_OK)
	{
		return false;
	}
	memcpy(user_text, user_utf8.p, user_utf8.len);
	user_text[user_utf8.len] = 0;
	const int n = snprintf(text, sizeof text, "\\\\.\\pipe\\libdesktop.request.%s.%.*s", user_text, (int)name.len,
	                       (const char*)name.p);
	return n > 0 && (size_t)n < sizeof text && app_win_wide((dd_string){(const uint8_t*)text, (size_t)n}, out, cap);
}

dd_status sys_instance_lock_acquire(dd_string name, sys_instance_lock* lock, bool* already_running, dd_error* error)
{
	*lock = (sys_instance_lock){0, 0};
	*already_running = false;
	if (!sys_instance_name_valid(name))
	{
		return DD_INVALID_ARGUMENT;
	}

	wchar_t wide[512];
	if (!mutex_name(name, wide, sizeof wide / sizeof wide[0]))
	{
		return DD_INVALID_ARGUMENT;
	}
	SetLastError(ERROR_SUCCESS);
	const HANDLE mutex = CreateMutexW(NULL, FALSE, wide);
	const DWORD code = GetLastError();
	if (mutex == NULL)
	{
		return app_win_fail(code, error);
	}
	if (code == ERROR_ALREADY_EXISTS)
	{
		CloseHandle(mutex);
		*already_running = true;
		return DD_OK;
	}
	lock->native = (uintptr_t)mutex;
	return DD_OK;
}

void sys_instance_unlock(sys_instance_lock* lock)
{
	if (lock->native != 0)
	{
		CloseHandle((HANDLE)lock->native);
	}
	*lock = (sys_instance_lock){0, 0};
}

// ---- Receiving -------------------------------------------------------------------------------------------------------

// Makes a listening instance of the named pipe, which a client may connect to at once.
static HANDLE create_pipe(const wchar_t* name)
{
	return CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
	                        PIPE_UNLIMITED_INSTANCES, SYS_INSTANCE_PIPE_BUFFER, SYS_INSTANCE_PIPE_BUFFER, 0, NULL);
}

static bool pipe_io(void* ctx, dd_slice_u8 bytes)
{
	HANDLE pipe = (HANDLE)ctx;
	size_t done = 0;
	while (done < bytes.len)
	{
		DWORD got = 0;
		const size_t left = bytes.len - done;
		const DWORD take = left > 0x7fffffffu ? 0x7fffffffu : (DWORD)left;
		if (!ReadFile(pipe, bytes.p + done, take, &got, NULL) || got == 0)
		{
			return false;
		}
		done += got;
	}
	return true;
}

// Serves one connection: the request is read, handed to the handler, and answered with a byte.
static void serve_connection(sys_instance_receiver* r, HANDLE pipe)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, r->alloc, 16 * 1024);
	dd_view_string args = {NULL, 0};
	const dd_status status = sys_instance_read_request(pipe_io, pipe, &arena, &args);
	bool accepted = false;
	if (status == DD_OK)
	{
		accepted = r->handler(r->ctx, args);
	}
	const uint8_t reply = sys_instance_reply_byte(accepted);
	DWORD written = 0;
	(void)WriteFile(pipe, &reply, 1, &written, NULL);
	FlushFileBuffers(pipe);
	dd_arena_free(&arena);
}

static void receive_main(sys_loop* loop, void* ctx)
{
	sys_instance_receiver* r = (sys_instance_receiver*)ctx;
	// sys_instance_receive made the first instance, so a client that comes at once finds it listening.
	HANDLE pipe = (HANDLE)r->listener;
	r->listener = 0;
	wchar_t name[512];
	if (!pipe_name((dd_string){r->name, r->name_len}, name, sizeof name / sizeof name[0]))
	{
		if (pipe != NULL)
		{
			CloseHandle(pipe);
		}
		return;
	}

	while (!sys_loop_stopping(loop))
	{
		if (pipe == NULL)
		{
			pipe = create_pipe(name);
			if (pipe == INVALID_HANDLE_VALUE)
			{
				pipe = NULL;
				sys_sleep_ms(SYS_INSTANCE_PIPE_SLEEP_MS);
				continue;
			}
		}
		const BOOL connected = ConnectNamedPipe(pipe, NULL) || GetLastError() == ERROR_PIPE_CONNECTED;
		if (connected && !sys_loop_stopping(loop))
		{
			serve_connection(r, pipe);
		}
		DisconnectNamedPipe(pipe);
		CloseHandle(pipe);
		pipe = NULL;
	}
	if (pipe != NULL)
	{
		CloseHandle(pipe);
	}
}

dd_status sys_instance_receive(dd_string name, sys_instance_handler handler, void* ctx, const dd_allocator* alloc,
                               sys_instance_receiver* receiver, dd_error* error)
{
	if (receiver == NULL || handler == NULL || alloc == NULL || receiver->started)
	{
		return DD_INVALID_ARGUMENT;
	}
	bool already = false;
	sys_instance_lock lock = {0, 0};
	const dd_status status = sys_instance_lock_acquire(name, &lock, &already, error);
	if (status != DD_OK)
	{
		return status;
	}
	if (already)
	{
		return DD_EXISTS;
	}

	*receiver = (sys_instance_receiver){0};
	receiver->lock = lock;
	receiver->handler = handler;
	receiver->ctx = ctx;
	receiver->alloc = alloc;
	receiver->name_len = name.len;
	memcpy(receiver->name, name.p, name.len);

	wchar_t pipe[512];
	if (!pipe_name(name, pipe, sizeof pipe / sizeof pipe[0]))
	{
		sys_instance_unlock(&receiver->lock);
		*receiver = (sys_instance_receiver){0};
		return DD_INVALID_ARGUMENT;
	}
	const HANDLE listener = create_pipe(pipe);
	if (listener == INVALID_HANDLE_VALUE)
	{
		const DWORD code = GetLastError();
		sys_instance_unlock(&receiver->lock);
		*receiver = (sys_instance_receiver){0};
		return app_win_fail(code, error);
	}
	receiver->listener = (uintptr_t)listener;
	const dd_status started = sys_loop_start(&receiver->loop, receive_main, receiver, error);
	if (started != DD_OK)
	{
		CloseHandle(listener);
		sys_instance_unlock(&receiver->lock);
		*receiver = (sys_instance_receiver){0};
		return started;
	}
	receiver->started = true;
	return DD_OK;
}

void sys_instance_receiver_stop(sys_instance_receiver* receiver)
{
	if (!receiver->started)
	{
		return;
	}
	sys_loop_request_stop(&receiver->loop);
	// The server waits in ConnectNamedPipe: a connection of its own, which it then ends, wakes it to see the stop.
	wchar_t name[512];
	if (pipe_name((dd_string){receiver->name, receiver->name_len}, name, sizeof name / sizeof name[0]))
	{
		const HANDLE wake = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
		if (wake != INVALID_HANDLE_VALUE)
		{
			CloseHandle(wake);
		}
	}
	sys_loop_stop(&receiver->loop);
	sys_instance_unlock(&receiver->lock);
	receiver->started = false;
}

// ---- Sending ---------------------------------------------------------------------------------------------------------

// The receiver's answer, waited for at most timeout_ms. A read on a named pipe here has no timeout, so the pipe is polled
// until the answer's byte is there.
static sys_instance_reply await_answer(HANDLE pipe, uint32_t timeout_ms)
{
	const ULONGLONG deadline = GetTickCount64() + timeout_ms;
	for (;;)
	{
		DWORD available = 0;
		if (!PeekNamedPipe(pipe, NULL, 0, NULL, &available, NULL))
		{
			return SYS_INSTANCE_FAILED;
		}
		if (available != 0)
		{
			uint8_t answer = 0;
			return pipe_io(pipe, dd_slice_of(&answer, 1)) ? sys_instance_reply_of(answer) : SYS_INSTANCE_FAILED;
		}
		if (GetTickCount64() >= deadline)
		{
			return SYS_INSTANCE_TIMED_OUT;
		}
		sys_sleep_ms(1);
	}
}

// Connects to the receiver's pipe and passes the request, waiting for the answer.
static sys_instance_reply send_request(const wchar_t* pipe, dd_view_u8 request, uint32_t timeout_ms);

sys_instance_reply sys_instance_send(dd_string name, dd_view_string args, uint32_t timeout_ms, dd_arena* scratch,
                                     dd_error* error)
{
	wchar_t pipe[512];
	dd_view_u8 request = {NULL, 0};
	dd_arena_mark mark;
	sys_instance_reply reply;
	if (!sys_instance_name_valid(name) || scratch == NULL)
	{
		return SYS_INSTANCE_FAILED;
	}
	if (!pipe_name(name, pipe, sizeof pipe / sizeof pipe[0]))
	{
		return SYS_INSTANCE_FAILED;
	}
	mark = dd_arena_save(scratch);
	if (sys_instance_encode(args, scratch, &request) != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the arguments cannot be passed"));
		return SYS_INSTANCE_FAILED;
	}
	reply = send_request(pipe, request, timeout_ms);
	dd_arena_restore(scratch, mark);
	return reply;
}

static sys_instance_reply send_request(const wchar_t* pipe, dd_view_u8 request, uint32_t timeout_ms)
{

	const ULONGLONG deadline = GetTickCount64() + timeout_ms;
	HANDLE handle = INVALID_HANDLE_VALUE;
	for (;;)
	{
		handle = CreateFileW(pipe, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
		if (handle != INVALID_HANDLE_VALUE)
		{
			break;
		}
		const DWORD code = GetLastError();
		if (code == ERROR_FILE_NOT_FOUND)
		{
			return SYS_INSTANCE_NOT_RUNNING;
		}
		if (code != ERROR_PIPE_BUSY || GetTickCount64() >= deadline)
		{
			return code == ERROR_PIPE_BUSY ? SYS_INSTANCE_TIMED_OUT : SYS_INSTANCE_FAILED;
		}
		(void)WaitNamedPipeW(pipe, 10);
	}

	DWORD mode = PIPE_READMODE_BYTE;
	(void)SetNamedPipeHandleState(handle, &mode, NULL, NULL);
	sys_instance_reply reply = SYS_INSTANCE_FAILED;
	DWORD written = 0;
	if (WriteFile(handle, request.p, (DWORD)request.len, &written, NULL) && written == request.len)
	{
		reply = await_answer(handle, timeout_ms);
	}
	CloseHandle(handle);
	return reply;
}

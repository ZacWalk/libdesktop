// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a single instance on Windows (instance.h). The lock is a named mutex in the session's namespace; the requests
// travel over a named pipe that the first instance serves on a loop of its own, one connection at a time, and answers each
// with a byte. Both names carry the user's name, so two users of one machine do not meet. Pipe names are shared by every
// session, so the receiver makes the pipe's first instance (failing when another process holds the name), owned by the
// user and open to the user alone, and keeps an instance of it open while it runs; a sender talks only to a pipe the
// user owns.

#include "app_win.h"

#include <inttypes.h>
#include <stdio.h>

enum
{
	SYS_INSTANCE_PIPE_SLEEP_MS = 50,
	SYS_INSTANCE_PIPE_TRANSFER_MS = 2000,
	SYS_INSTANCE_PIPE_BUFFER = 65536,
	// How long a receiver waits for an instance that holds the lock but no longer serves the pipe to let go of it.
	SYS_INSTANCE_HANDOVER_MS = 1000,
	SYS_INSTANCE_HANDOVER_STEP_MS = 20
};

// The user's security identifier, for the pipe's owner and its one access entry.
typedef struct win_user
{
	union
	{
		TOKEN_USER token;
		uint8_t bytes[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
	} u;
} win_user;

static bool current_user(win_user* user)
{
	HANDLE token = NULL;
	DWORD got = 0;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
	{
		return false;
	}
	const BOOL ok = GetTokenInformation(token, TokenUser, user->u.bytes, sizeof user->u.bytes, &got);
	CloseHandle(token);
	return ok != FALSE;
}

// The pipe's security: owned by the user and open to the user alone, built in the caller's storage.
typedef struct win_pipe_security
{
	win_user user;
	SECURITY_DESCRIPTOR descriptor;
	union
	{
		ACL acl;
		uint8_t bytes[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE];
	} dacl;
	SECURITY_ATTRIBUTES attributes;
} win_pipe_security;

static bool pipe_security(win_pipe_security* s)
{
	PSID sid = NULL;
	if (!current_user(&s->user))
	{
		return false;
	}
	sid = s->user.u.token.User.Sid;
	if (!InitializeAcl(&s->dacl.acl, sizeof s->dacl.bytes, ACL_REVISION) ||
	    !AddAccessAllowedAce(&s->dacl.acl, ACL_REVISION, GENERIC_ALL, sid) ||
	    !InitializeSecurityDescriptor(&s->descriptor, SECURITY_DESCRIPTOR_REVISION) ||
	    !SetSecurityDescriptorOwner(&s->descriptor, sid, FALSE) ||
	    !SetSecurityDescriptorDacl(&s->descriptor, TRUE, &s->dacl.acl, FALSE))
	{
		return false;
	}
	s->attributes.nLength = sizeof s->attributes;
	s->attributes.lpSecurityDescriptor = &s->descriptor;
	s->attributes.bInheritHandle = FALSE;
	return true;
}

// Whether the user owns the pipe at the other end of handle: a pipe another user made under this user's name is not
// spoken to.
static bool pipe_owned_by_user(HANDLE handle)
{
	union
	{
		SECURITY_DESCRIPTOR_RELATIVE descriptor;
		uint8_t bytes[sizeof(SECURITY_DESCRIPTOR_RELATIVE) + SECURITY_MAX_SID_SIZE + 64];
	} owner;
	win_user user;
	DWORD needed = 0;
	PSID sid = NULL;
	BOOL defaulted = FALSE;
	return current_user(&user) &&
	       GetKernelObjectSecurity(handle, OWNER_SECURITY_INFORMATION, &owner.descriptor, sizeof owner.bytes,
	                               &needed) &&
	       GetSecurityDescriptorOwner(&owner.descriptor, &sid, &defaulted) && sid != NULL &&
	       EqualSid(sid, user.u.token.User.Sid);
}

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

typedef struct win_pipe_io
{
	HANDLE pipe;
	HANDLE io_event;
	HANDLE stop_event; // manual-reset stop event on the server; NULL on the client
	ULONGLONG deadline;
	bool infinite;
	bool timed_out;
	DWORD error_code;
} win_pipe_io;

// Remaining milliseconds until deadline, or INFINITE when infinite is set.
static DWORD pipe_remaining_ms(const win_pipe_io* io)
{
	if (io->infinite)
	{
		return INFINITE;
	}
	const ULONGLONG now = GetTickCount64();
	if (now >= io->deadline)
	{
		return 0;
	}
	const ULONGLONG left = io->deadline - now;
	return left >= (ULONGLONG)INFINITE ? (INFINITE - 1) : (DWORD)left;
}

// Waits for an overlapped I/O operation to complete before deadline or stop_event, cancelling it if it does not.
static bool pipe_await_overlapped(win_pipe_io* io, OVERLAPPED* ov, DWORD* transferred)
{
	const DWORD wait_ms = pipe_remaining_ms(io);
	if (!io->infinite && wait_ms == 0)
	{
		(void)CancelIoEx(io->pipe, ov);
		DWORD unused = 0;
		(void)GetOverlappedResult(io->pipe, ov, &unused, TRUE);
		io->timed_out = true;
		return false;
	}
	DWORD waited;
	if (io->stop_event != NULL)
	{
		HANDLE waits[2] = {io->io_event, io->stop_event};
		waited = WaitForMultipleObjects(2, waits, FALSE, wait_ms);
	}
	else
	{
		waited = WaitForSingleObject(io->io_event, wait_ms);
	}
	if (waited == WAIT_OBJECT_0)
	{
		if (GetOverlappedResult(io->pipe, ov, transferred, FALSE) != FALSE)
		{
			return true;
		}
		io->error_code = GetLastError();
		return false;
	}
	(void)CancelIoEx(io->pipe, ov);
	DWORD unused = 0;
	(void)GetOverlappedResult(io->pipe, ov, &unused, TRUE);
	if (waited == WAIT_TIMEOUT)
	{
		io->timed_out = true;
	}
	return false;
}

// Makes a listening instance of the named pipe, local-only and overlapped so stop can cancel ConnectNamedPipe cleanly.
// The first instance fails when the name is already taken, so no other process's pipe is served under it.
static HANDLE create_pipe(const wchar_t* name, bool first)
{
	win_pipe_security security;
	if (!pipe_security(&security))
	{
		return INVALID_HANDLE_VALUE;
	}
	return CreateNamedPipeW(name,
	                        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
	                        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
	                        PIPE_UNLIMITED_INSTANCES, SYS_INSTANCE_PIPE_BUFFER, SYS_INSTANCE_PIPE_BUFFER, 0,
	                        &security.attributes);
}

static bool pipe_io(void* ctx, dd_slice_u8 bytes)
{
	win_pipe_io* io = (win_pipe_io*)ctx;
	size_t done = 0;
	while (done < bytes.len)
	{
		OVERLAPPED ov;
		memset(&ov, 0, sizeof ov);
		ResetEvent(io->io_event);
		ov.hEvent = io->io_event;
		DWORD got = 0;
		const size_t left = bytes.len - done;
		const DWORD take = left > 0x7fffffffu ? 0x7fffffffu : (DWORD)left;
		if (ReadFile(io->pipe, bytes.p + done, take, &got, &ov) == FALSE)
		{
			const DWORD err = GetLastError();
			if (err != ERROR_IO_PENDING)
			{
				io->error_code = err;
				return false;
			}
			if (!pipe_await_overlapped(io, &ov, &got))
			{
				return false;
			}
		}
		if (got == 0)
		{
			return false;
		}
		done += got;
	}
	return true;
}

static bool pipe_write_all(win_pipe_io* io, const uint8_t* data, size_t len)
{
	size_t done = 0;
	while (done < len)
	{
		OVERLAPPED ov;
		memset(&ov, 0, sizeof ov);
		ResetEvent(io->io_event);
		ov.hEvent = io->io_event;
		DWORD written = 0;
		const size_t left = len - done;
		const DWORD take = left > 0x7fffffffu ? 0x7fffffffu : (DWORD)left;
		if (WriteFile(io->pipe, data + done, take, &written, &ov) == FALSE)
		{
			const DWORD err = GetLastError();
			if (err != ERROR_IO_PENDING)
			{
				io->error_code = err;
				return false;
			}
			if (!pipe_await_overlapped(io, &ov, &written))
			{
				return false;
			}
		}
		if (written == 0)
		{
			return false;
		}
		done += written;
	}
	return true;
}

// Serves one connection: the request is read, handed to the handler, and answered with a byte.
static void serve_connection(sys_instance_receiver* r, HANDLE pipe, HANDLE io_event, HANDLE stop_event)
{
	win_pipe_io io;
	memset(&io, 0, sizeof io);
	io.pipe = pipe;
	io.io_event = io_event;
	io.stop_event = stop_event;
	io.deadline = GetTickCount64() + SYS_INSTANCE_PIPE_TRANSFER_MS;

	dd_arena arena;
	dd_arena_init_growable(&arena, r->alloc, 16 * 1024);
	dd_view_string args = {NULL, 0};
	const dd_status status = sys_instance_read_request(pipe_io, &io, &arena, &args);
	bool accepted = false;
	if (status == DD_OK)
	{
		accepted = r->handler(r->ctx, args);
	}
	const uint8_t reply = sys_instance_reply_byte(accepted);
	io.deadline = GetTickCount64() + SYS_INSTANCE_PIPE_TRANSFER_MS;
	io.timed_out = false;
	io.error_code = 0;
	if (pipe_write_all(&io, &reply, 1))
	{
		// Closing the pipe would drop a reply the client has not read, so the client's own close is waited for, which ends
		// this read. FlushFileBuffers would wait for that with no limit, and a stop could not end it.
		uint8_t end;
		(void)pipe_io(&io, (dd_slice_u8){&end, 1});
	}
	dd_arena_free(&arena);
}

static void receive_main(sys_loop* loop, void* ctx)
{
	sys_instance_receiver* r = (sys_instance_receiver*)ctx;
	// sys_instance_receive made the first instance and stop_event, so a client that comes at once finds it listening.
	HANDLE pipe = (HANDLE)r->listener;
	HANDLE stop_event = (HANDLE)r->lock.second;
	r->listener = 0;
	wchar_t name[512];
	HANDLE io_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (io_event == NULL || !pipe_name((dd_string){r->name, r->name_len}, name, sizeof name / sizeof name[0]))
	{
		if (io_event != NULL)
		{
			CloseHandle(io_event);
		}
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
			// No instance is open, so the name may have been taken meanwhile: this one must be the first again.
			pipe = create_pipe(name, true);
			if (pipe == INVALID_HANDLE_VALUE)
			{
				pipe = NULL;
				WaitForSingleObject(stop_event, SYS_INSTANCE_PIPE_SLEEP_MS);
				continue;
			}
		}

		OVERLAPPED ov;
		memset(&ov, 0, sizeof ov);
		ResetEvent(io_event);
		ov.hEvent = io_event;
		bool connected = false;
		if (ConnectNamedPipe(pipe, &ov) != FALSE)
		{
			connected = true;
		}
		else
		{
			const DWORD err = GetLastError();
			if (err == ERROR_PIPE_CONNECTED)
			{
				connected = true;
			}
			else if (err == ERROR_IO_PENDING)
			{
				HANDLE waits[2] = {io_event, stop_event};
				const DWORD waited = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
				if (waited == WAIT_OBJECT_0)
				{
					DWORD transferred = 0;
					connected = GetOverlappedResult(pipe, &ov, &transferred, FALSE) != FALSE;
				}
				else
				{
					(void)CancelIoEx(pipe, &ov);
					DWORD transferred = 0;
					(void)GetOverlappedResult(pipe, &ov, &transferred, TRUE);
				}
			}
		}

		if (connected && !sys_loop_stopping(loop))
		{
			serve_connection(r, pipe, io_event, stop_event);
		}
		// The next instance is made before this one closes, so the name is never free for another process to take.
		HANDLE next = sys_loop_stopping(loop) ? INVALID_HANDLE_VALUE : create_pipe(name, false);
		DisconnectNamedPipe(pipe);
		CloseHandle(pipe);
		pipe = next != INVALID_HANDLE_VALUE ? next : NULL;
	}
	if (pipe != NULL)
	{
		CloseHandle(pipe);
	}
	CloseHandle(io_event);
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
	wchar_t pipe[512];
	dd_status status = sys_instance_lock_acquire(name, &lock, &already, error);
	if (status == DD_OK && !pipe_name(name, pipe, sizeof pipe / sizeof pipe[0]))
	{
		sys_instance_unlock(&lock);
		return DD_INVALID_ARGUMENT;
	}
	// An instance that holds the lock but serves no pipe is shutting down (or just starting): it is given a moment to let
	// go, so a launch in that window becomes the receiver rather than running alone.
	for (ULONGLONG waited = 0; status == DD_OK && already && waited < SYS_INSTANCE_HANDOVER_MS;
	     waited += SYS_INSTANCE_HANDOVER_STEP_MS)
	{
		if (WaitNamedPipeW(pipe, 0) || GetLastError() != ERROR_FILE_NOT_FOUND)
		{
			break;
		}
		sys_sleep_ms(SYS_INSTANCE_HANDOVER_STEP_MS);
		status = sys_instance_lock_acquire(name, &lock, &already, error);
	}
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

	const HANDLE stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (stop_event == NULL)
	{
		const DWORD code = GetLastError();
		sys_instance_unlock(&receiver->lock);
		*receiver = (sys_instance_receiver){0};
		return app_win_fail(code, error);
	}
	const HANDLE listener = create_pipe(pipe, true);
	if (listener == INVALID_HANDLE_VALUE)
	{
		const DWORD code = GetLastError();
		CloseHandle(stop_event);
		sys_instance_unlock(&receiver->lock);
		*receiver = (sys_instance_receiver){0};
		if (code == ERROR_ACCESS_DENIED)
		{
			return dd_fail(error, DD_EXISTS, dd_string_cstr("another process holds the instance's pipe"));
		}
		return app_win_fail(code, error);
	}
	receiver->lock.second = (uintptr_t)stop_event;
	receiver->listener = (uintptr_t)listener;
	const dd_status started = sys_loop_start(&receiver->loop, receive_main, receiver, error);
	if (started != DD_OK)
	{
		CloseHandle(listener);
		CloseHandle(stop_event);
		receiver->lock.second = 0;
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
	if (receiver->lock.second != 0)
	{
		SetEvent((HANDLE)receiver->lock.second);
	}
	sys_loop_stop(&receiver->loop);
	if (receiver->lock.second != 0)
	{
		CloseHandle((HANDLE)receiver->lock.second);
		receiver->lock.second = 0;
	}
	sys_instance_unlock(&receiver->lock);
	receiver->started = false;
}

// ---- Sending ---------------------------------------------------------------------------------------------------------

// Connects to the receiver's pipe and passes the request, waiting for the answer within timeout_ms.
static sys_instance_reply send_request(const wchar_t* pipe, dd_view_u8 request, uint32_t timeout_ms, dd_error* error);

sys_instance_reply sys_instance_send(dd_string name, dd_view_string args, uint32_t timeout_ms, dd_arena* scratch,
                                     dd_error* error)
{
	wchar_t pipe[512];
	dd_view_u8 request = {NULL, 0};
	dd_arena_mark mark;
	sys_instance_reply reply;
	if (scratch == NULL)
	{
		(void)sys_no_scratch(error);
		return SYS_INSTANCE_FAILED;
	}
	if (!sys_instance_name_valid(name))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the instance name is not valid"));
		return SYS_INSTANCE_FAILED;
	}
	if (!pipe_name(name, pipe, sizeof pipe / sizeof pipe[0]))
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the instance pipe cannot be named"));
		return SYS_INSTANCE_FAILED;
	}
	mark = dd_arena_save(scratch);
	if (sys_instance_encode(args, scratch, &request) != DD_OK)
	{
		dd_arena_restore(scratch, mark);
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the arguments cannot be passed"));
		return SYS_INSTANCE_FAILED;
	}
	reply = send_request(pipe, request, timeout_ms, error);
	dd_arena_restore(scratch, mark);
	return reply;
}

static sys_instance_reply send_request(const wchar_t* pipe, dd_view_u8 request, uint32_t timeout_ms, dd_error* error)
{
	const bool infinite = timeout_ms == SYS_WAIT_INFINITE;
	const ULONGLONG deadline = infinite ? UINT64_MAX : GetTickCount64() + timeout_ms;
	HANDLE handle = INVALID_HANDLE_VALUE;
	for (;;)
	{
		handle = CreateFileW(pipe, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
		if (handle != INVALID_HANDLE_VALUE)
		{
			break;
		}
		const DWORD code = GetLastError();
		if (code == ERROR_FILE_NOT_FOUND)
		{
			return SYS_INSTANCE_NOT_RUNNING;
		}
		if (code != ERROR_PIPE_BUSY)
		{
			(void)app_win_fail(code, error);
			return SYS_INSTANCE_FAILED;
		}
		if (!infinite && GetTickCount64() >= deadline)
		{
			return SYS_INSTANCE_TIMED_OUT;
		}
		DWORD wait_ms = 10;
		if (!infinite)
		{
			const ULONGLONG now = GetTickCount64();
			const ULONGLONG left = now < deadline ? deadline - now : 0;
			if (left < wait_ms)
			{
				wait_ms = left > 0 ? (DWORD)left : 1;
			}
		}
		(void)WaitNamedPipeW(pipe, wait_ms);
	}

	const HANDLE io_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (io_event == NULL)
	{
		const DWORD code = GetLastError();
		CloseHandle(handle);
		(void)app_win_fail(code, error);
		return SYS_INSTANCE_FAILED;
	}

	if (!pipe_owned_by_user(handle))
	{
		CloseHandle(io_event);
		CloseHandle(handle);
		(void)dd_fail(error, DD_ACCESS_DENIED, dd_string_cstr("the instance's pipe is not this user's"));
		return SYS_INSTANCE_FAILED;
	}

	DWORD mode = PIPE_READMODE_BYTE;
	(void)SetNamedPipeHandleState(handle, &mode, NULL, NULL);

	win_pipe_io io;
	memset(&io, 0, sizeof io);
	io.pipe = handle;
	io.io_event = io_event;
	io.deadline = deadline;
	io.infinite = infinite;

	sys_instance_reply reply = SYS_INSTANCE_FAILED;
	if (!pipe_write_all(&io, request.p, request.len))
	{
		if (io.timed_out)
		{
			reply = SYS_INSTANCE_TIMED_OUT;
		}
		else if (io.error_code != 0)
		{
			(void)app_win_fail(io.error_code, error);
		}
		else
		{
			(void)dd_fail(error, DD_IO, dd_string_cstr("the instance did not take the request"));
		}
	}
	else
	{
		uint8_t answer = 0;
		if (pipe_io(&io, dd_slice_of(&answer, 1)))
		{
			reply = sys_instance_reply_of(answer);
		}
		else if (io.timed_out)
		{
			reply = SYS_INSTANCE_TIMED_OUT;
		}
		else if (io.error_code != 0)
		{
			(void)app_win_fail(io.error_code, error);
		}
		else
		{
			(void)dd_fail(error, DD_IO, dd_string_cstr("the instance closed the connection without an answer"));
		}
	}

	CloseHandle(io_event);
	CloseHandle(handle);
	return reply;
}

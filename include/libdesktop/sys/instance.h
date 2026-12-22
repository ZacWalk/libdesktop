// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a single instance. The first instance of an application holds a lock named for it, per user; a second launch
// finds the lock held and passes its command line to the first, which receives it on a thread of its own and answers
// whether it took it. Windows holds the lock as a named mutex and receives on a named pipe; POSIX holds it with flock on a
// file in the user's runtime folder and receives on a Unix socket there. Both keep the names to the user and the session.

#ifndef LIBDESKTOP_SYS_INSTANCE_H
#define LIBDESKTOP_SYS_INSTANCE_H

#include "libdesktop/base.h"
#include "libdesktop/sys/loop.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The longest name, the most arguments a request carries, and the most bytes its arguments take together.
enum
{
	SYS_INSTANCE_NAME_MAX = 128,
	SYS_INSTANCE_MAX_ARGS = 256,
	SYS_INSTANCE_MAX_BYTES = 1024 * 1024
};

// A held lock. Zeroed means none; it is held until sys_instance_unlock, not by the thread that took it.
typedef struct sys_instance_lock
{
	uintptr_t native; // the mutex's HANDLE on Windows; the lock file's descriptor plus one on POSIX
	uintptr_t second; // POSIX: the listening socket's descriptor plus one (zero on Windows)
} sys_instance_lock;

// Takes the lock named name. When another holds it, *already_running is true and the lock is zeroed, with DD_OK.
dd_status sys_instance_lock_acquire(dd_string name, sys_instance_lock* lock, bool* already_running, dd_error* error);
void sys_instance_unlock(sys_instance_lock* lock);

// Called on the receiver's thread with the arguments a second launch passed; true accepts them, false declines. The
// arguments live for the call.
typedef bool (*sys_instance_handler)(void* ctx, dd_view_string args);

// A receiver: a loop serving requests until it is stopped. Zeroed means none. It must not move while it runs.
typedef struct sys_instance_receiver
{
	sys_loop loop;
	sys_instance_lock lock;
	sys_instance_handler handler;
	void* ctx;
	const dd_allocator* alloc; // where each request is read, into an arena freed once it is answered
	bool started;
	uint8_t name[SYS_INSTANCE_NAME_MAX]; // a copy of the name it receives for
	size_t name_len;
	uintptr_t listener; // Windows: the first named pipe instance, made by sys_instance_receive; zero elsewhere
} sys_instance_receiver;

// Starts receiving requests for the name. Each request is read into memory from alloc, which must outlive the receiver,
// and given back once it is answered. DD_EXISTS when another instance already receives them, or, on Windows, when another
// process holds the pipe's name. An instance that holds the lock but no longer serves (one shutting down) is waited for,
// up to a second, so the call takes over from it. On Windows the pipe is the user's alone, and sys_instance_send speaks
// only to a pipe the user owns.
dd_status sys_instance_receive(dd_string name, sys_instance_handler handler, void* ctx, const dd_allocator* alloc,
                               sys_instance_receiver* receiver, dd_error* error);
// Stops receiving, and releases the lock.
void sys_instance_receiver_stop(sys_instance_receiver* receiver);

typedef enum sys_instance_reply
{
	SYS_INSTANCE_ACCEPTED,
	SYS_INSTANCE_DECLINED,
	SYS_INSTANCE_NOT_RUNNING, // no instance receives the name
	SYS_INSTANCE_TIMED_OUT,
	SYS_INSTANCE_FAILED, // the arguments are invalid, or the transport failed; error says why
} sys_instance_reply;

// Passes args to the instance that receives name, and waits at most timeout_ms for its answer. The request is made in
// scratch, which is given back before the call returns.
sys_instance_reply sys_instance_send(dd_string name, dd_view_string args, uint32_t timeout_ms, dd_arena* scratch,
                                     dd_error* error);

#ifdef __cplusplus
}
#endif

#endif

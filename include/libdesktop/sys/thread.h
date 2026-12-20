// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: threads - starting one with a function and its context, joining it, naming the calling thread, and sleeping
// or yielding.

#ifndef LIBDESKTOP_SYS_THREAD_H
#define LIBDESKTOP_SYS_THREAD_H

#include "libdesktop/base.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// What a thread runs. ctx is the pointer the thread was started with; the function returns when the thread ends.
typedef void (*sys_thread_fn)(void* ctx);

// A started thread. Zeroed means not started. It holds the function and context the thread reads when it begins, so it
// must not move until sys_thread_join has returned.
typedef struct sys_thread
{
	uintptr_t native;
	sys_thread_fn fn;
	void* ctx;
} sys_thread;

// Starts a thread that calls fn(ctx). The thread must be joined before its sys_thread is reused.
dd_status sys_thread_start(sys_thread* thread, sys_thread_fn fn, void* ctx, dd_error* error);

// Waits until the thread's function has returned, then releases the thread and zeroes it. A zeroed thread is a no-op.
void sys_thread_join(sys_thread* thread);

// The calling thread's id, as the system's own tools show it.
uint64_t sys_thread_id(void);

// Names the calling thread for debuggers and crash reports. The system keeps as much of the name as it can: 15 bytes on
// Linux, 63 on macOS, and the whole of a name up to 255 bytes on Windows. A longer name is cut at a character boundary.
void sys_thread_set_name(dd_string name);

// Gives up the rest of the calling thread's time slice.
void sys_thread_yield(void);

// Sleeps the calling thread for at least ms milliseconds.
void sys_sleep_ms(uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif

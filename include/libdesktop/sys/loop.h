// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a loop of an application's own on a thread of its own: a long-running loop - an emulator's, a player's, a
// synthesizer's - that asks whether it should stop as it goes, and waits between its work, ending early when it is woken
// or stopped. A loop is the one place a thread is started for the application's own work; queued work goes to strands
// (tasks.h), which share the pool.

#ifndef LIBDESKTOP_SYS_LOOP_H
#define LIBDESKTOP_SYS_LOOP_H

#include "libdesktop/base.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct sys_loop sys_loop;
typedef void (*sys_loop_fn)(sys_loop* loop, void* ctx);

// A loop. Zeroed means not started. It holds the thread's state, so it must not move while the loop runs.
struct sys_loop
{
	sys_thread thread;
	sys_event wake; // automatic: a wait consumes it
	sys_event stop; // manual: stays set, so every wait ends
	sys_loop_fn fn;
	void* ctx;
	uintptr_t thread_id; // the loop's thread ID, stored atomically so stop recognises a call from the loop itself
	bool started;
};

// Starts the thread that runs fn(loop, ctx). It is named nothing: the application names its own threads.
dd_status sys_loop_start(sys_loop* loop, sys_loop_fn fn, void* ctx, dd_error* error);
// Whether the loop should end: stop was requested.
bool sys_loop_stopping(sys_loop* loop);
// Waits up to timeout_ms, or until woken or stopped. True when it was woken, since the last wait consumed a wake.
bool sys_loop_wait(sys_loop* loop, uint32_t timeout_ms);
// Wakes the loop's wait once.
void sys_loop_wake(sys_loop* loop);
// Asks the loop to end, without waiting for it.
void sys_loop_request_stop(sys_loop* loop);
// Asks the loop to end and joins its thread, unless called from the loop itself, which then returns at once.
void sys_loop_stop(sys_loop* loop);

#ifdef __cplusplus
}
#endif

#endif

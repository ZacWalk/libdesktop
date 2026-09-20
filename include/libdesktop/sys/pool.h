// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a worker pool for data-parallel work, and the dd_dispatch a library spreads its work through. The caller is
// one of its participants: a dispatch runs a function over a number of tasks on every participant and returns once all
// of them have run and every worker has gone back to waiting, so nothing the tasks borrowed is in use after it returns.
// Idle workers spin briefly - so back-to-back dispatches pay little - and then park on an event, costing no CPU while a
// process waits. A pool is the caller's memory: it allocates nothing.

#ifndef LIBDESKTOP_SYS_POOL_H
#define LIBDESKTOP_SYS_POOL_H

#include "libdesktop/base.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/thread.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The most participants a pool has, the caller included.
enum
{
	SYS_POOL_MAX_PARTICIPANTS = 64
};

typedef struct sys_pool sys_pool;

// One worker thread and what it waits on. Its fields belong to the pool. Padded past a cache line so adjacent workers'
// atomics do not contend on the same line.
typedef struct sys_pool_worker
{
	sys_thread thread;
	sys_event wake;
	sys_pool* owner;
	uint32_t index;  // the participant number: 1 and up
	uint32_t seen;   // the ticket the worker last acted on; set by start before the thread runs
	uint32_t done;   // advanced by the worker when it has finished a dispatch (atomic)
	uint32_t parked; // set while the worker waits on wake (atomic)
	uint8_t pad[64];
} sys_pool_worker;

// A pool. Zeroed is a stopped pool with the caller alone. It must not move between start and stop, since its workers
// refer to it. The workers serve one dispatch at a time: a dispatch that finds them busy - another thread's, or the one
// whose task makes it - runs all its tasks on its own thread, as participant 0.
struct sys_pool
{
	sys_mutex dispatch;    // held by the dispatch that has the workers, and by start and stop
	sys_event done_event;  // set by the last finishing worker when the caller is waiting
	uint32_t participants; // the caller plus the started workers; 0 is read as 1
	uint32_t ticket;       // advanced by each dispatch and by stop, which the workers wait for (atomic)
	uint32_t stopping;     // set by stop (atomic)
	uint32_t active;       // workers participating in the current dispatch (read-only during dispatch)
	size_t tasks;
	void* ctx;
	dd_task_fn* fn;
	uint8_t pad_next[64];
	uintptr_t next; // the next task to hand out (atomic, isolated from read-only dispatch fields)
	uint8_t pad_remaining[64];
	uint32_t remaining;      // workers still running in the current dispatch (atomic)
	uint32_t caller_waiting; // set while the caller waits on done_event (atomic)
	uint8_t pad_workers[64];
	sys_pool_worker workers[SYS_POOL_MAX_PARTICIPANTS - 1];
};

// Starts a pool of participants (the caller and participants - 1 workers). A count of 0 answers DD_INVALID_ARGUMENT and
// one above SYS_POOL_MAX_PARTICIPANTS DD_LIMIT. A pool already started is stopped first.
dd_status sys_pool_start(sys_pool* pool, uint32_t participants, dd_error* error);

// Stops the workers and joins them. The pool may be started again.
void sys_pool_stop(sys_pool* pool);

// The number of participants, the caller included: 1 while the pool is stopped.
uint32_t sys_pool_participants(const sys_pool* pool);

// Runs fn over tasks tasks on the pool's participants and returns once every task has run: fn(ctx, task, worker), each
// task in [0, tasks) exactly once, worker the participant that runs it, in [0, participants), where the caller is 0. A
// stopped pool runs them all on the caller. tasks of 0 runs nothing.
void sys_pool_run(sys_pool* pool, dd_task_fn* fn, void* ctx, size_t tasks);

// The pool as a dd_dispatch, for a library that spreads its work: run is sys_pool_run, and width the pool's participants
// now. The dispatch refers to pool, which must stay started, and not move, while the dispatch is used.
dd_dispatch sys_pool_dispatch(sys_pool* pool);

#ifdef __cplusplus
}
#endif

#endif

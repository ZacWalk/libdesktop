// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys's worker pool, the design of libllmcpu's gemv pool made portable: a dispatch publishes a ticket, the
// workers and the caller take tasks from one counter, each worker reports its completion in a counter of its own, and
// the dispatch returns once every worker has reported. Workers spin for about two milliseconds, then park on an event
// that the next dispatch or a stop sets. Dispatches are serialised by the pool's mutex. The pool is also dd.h's
// dd_dispatch, for the libraries an application wires to it.

#include "sys_internal.h"

#include <stddef.h>
#include <stdint.h>

// How long an idle worker spins before it parks.
static const uint64_t SYS_POOL_SPIN_NS = UINT64_C(2000000);

static void sys_pool_stop_locked(sys_pool* pool);

static uint32_t sys_pool_started(const sys_pool* pool)
{
	return sys_pool_participants(pool) - 1;
}

// Takes tasks from the shared counter until none are left, as participant worker.
static void sys_pool_take_tasks(sys_pool* pool, void* ctx, dd_task_fn* fn, size_t tasks, uint32_t worker)
{
	for (;;)
	{
		const size_t task = (size_t)sys_atomic_add_uptr(&pool->next, 1);
		if (task >= tasks)
		{
			return;
		}
		fn(ctx, task, worker);
	}
}

static void sys_pool_worker_main(void* ctx)
{
	sys_pool_worker* self = (sys_pool_worker*)ctx;
	sys_pool* pool = self->owner;
	uint32_t last = self->seen;

	for (;;)
	{
		// Spin on the ticket for SYS_POOL_SPIN_NS, reading the clock every 1024 spins, then park until a dispatch or a
		// stop sets the event. A set event stays set until a wait consumes it, so a dispatch that sees the flag before the
		// wait begins is not lost; a stale signal only sends the worker round this loop once more.
		uint32_t ticket = sys_atomic_load_u32(&pool->ticket);
		const uint64_t spin_start = sys_monotonic_ns();
		for (uint32_t spins = 1; ticket == last; ++spins)
		{
			if ((spins & 1023u) != 0 || sys_monotonic_ns() - spin_start < SYS_POOL_SPIN_NS)
			{
				sys_cpu_pause();
			}
			else
			{
				sys_atomic_store_u32(&self->parked, 1);
				if (sys_atomic_load_u32(&pool->ticket) == last)
				{
					(void)sys_event_wait(&self->wake, SYS_WAIT_INFINITE);
				}
				sys_atomic_store_u32(&self->parked, 0);
			}
			ticket = sys_atomic_load_u32(&pool->ticket);
		}
		last = ticket;

		if (sys_atomic_load_u32(&pool->stopping) != 0)
		{
			return;
		}
		sys_pool_take_tasks(pool, pool->ctx, pool->fn, pool->tasks, self->index);
		(void)sys_atomic_add_u32(&self->done, 1);
	}
}

dd_status sys_pool_start(sys_pool* pool, const uint32_t participants, dd_error* error)
{
	if (participants == 0)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("a pool needs one participant at least"));
	}
	if (participants > SYS_POOL_MAX_PARTICIPANTS)
	{
		return dd_fail(error, DD_LIMIT, dd_string_cstr("a pool holds 64 participants at the most"));
	}

	sys_mutex_lock_exclusive(&pool->dispatch);
	sys_pool_stop_locked(pool);

	sys_atomic_store_u32(&pool->participants, 1);
	for (uint32_t i = 0; i + 1 < participants; ++i)
	{
		sys_pool_worker* worker = &pool->workers[i];
		dd_status status;
		worker->owner = pool;
		worker->index = i + 1;
		worker->seen = sys_atomic_load_u32(&pool->ticket); // no dispatch runs while the lock is held
		worker->done = 0;
		worker->parked = 0;
		status = sys_event_init(&worker->wake, false, false, error);
		if (status == DD_OK)
		{
			status = sys_thread_start(&worker->thread, sys_pool_worker_main, worker, error);
			if (status != DD_OK)
			{
				sys_event_destroy(&worker->wake);
			}
		}
		if (status != DD_OK)
		{
			sys_pool_stop_locked(pool);
			sys_mutex_unlock_exclusive(&pool->dispatch);
			return status;
		}
		sys_atomic_store_u32(&pool->participants, i + 2);
	}

	sys_mutex_unlock_exclusive(&pool->dispatch);
	return DD_OK;
}

// Ends the workers. The dispatch lock is held by the caller.
static void sys_pool_stop_locked(sys_pool* pool)
{
	const uint32_t started = sys_pool_started(pool);
	if (started == 0)
	{
		return;
	}

	sys_atomic_store_u32(&pool->stopping, 1);
	(void)sys_atomic_add_u32(&pool->ticket, 1);
	for (uint32_t i = 0; i < started; ++i)
	{
		sys_event_set(&pool->workers[i].wake);
	}
	for (uint32_t i = 0; i < started; ++i)
	{
		sys_thread_join(&pool->workers[i].thread);
		sys_event_destroy(&pool->workers[i].wake);
	}

	sys_atomic_store_u32(&pool->stopping, 0);
	sys_atomic_store_u32(&pool->participants, 1);
}

void sys_pool_stop(sys_pool* pool)
{
	sys_mutex_lock_exclusive(&pool->dispatch);
	sys_pool_stop_locked(pool);
	sys_mutex_unlock_exclusive(&pool->dispatch);
}

uint32_t sys_pool_participants(const sys_pool* pool)
{
	const uint32_t participants = sys_atomic_load_u32(&pool->participants);
	return participants > 1 ? participants : 1;
}

void sys_pool_run(sys_pool* pool, dd_task_fn* fn, void* ctx, size_t tasks)
{
	uint32_t baseline[SYS_POOL_MAX_PARTICIPANTS - 1];
	uint32_t started;
	if (tasks == 0)
	{
		return;
	}

	sys_mutex_lock_exclusive(&pool->dispatch);
	started = sys_pool_started(pool);
	if (started == 0)
	{
		for (size_t task = 0; task < tasks; ++task)
		{
			fn(ctx, task, 0);
		}
		sys_mutex_unlock_exclusive(&pool->dispatch);
		return;
	}

	pool->fn = fn;
	pool->ctx = ctx;
	pool->tasks = tasks;
	sys_atomic_store_uptr(&pool->next, 0);

	// Every worker reports once per dispatch, so the dispatch waits for each counter to move past its baseline.
	for (uint32_t i = 0; i < started; ++i)
	{
		baseline[i] = sys_atomic_load_u32(&pool->workers[i].done);
	}

	// The ticket is what a worker waits for: the task fields above are published before it moves.
	(void)sys_atomic_add_u32(&pool->ticket, 1);
	for (uint32_t i = 0; i < started; ++i)
	{
		if (sys_atomic_load_u32(&pool->workers[i].parked) != 0)
		{
			sys_event_set(&pool->workers[i].wake);
		}
	}

	sys_pool_take_tasks(pool, ctx, fn, tasks, 0);

	for (uint32_t i = 0; i < started; ++i)
	{
		while (sys_atomic_load_u32(&pool->workers[i].done) == baseline[i])
		{
			sys_cpu_pause();
		}
	}
	sys_mutex_unlock_exclusive(&pool->dispatch);
}

static void sys_pool_dispatch_run(void* ctx, size_t count, dd_task_fn* task, void* task_ctx)
{
	sys_pool_run((sys_pool*)ctx, task, task_ctx, count);
}

dd_dispatch sys_pool_dispatch(sys_pool* pool)
{
	dd_dispatch d;
	d.run = sys_pool_dispatch_run;
	d.ctx = pool;
	d.width = sys_pool_participants(pool);
	return d;
}

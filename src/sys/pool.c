// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys's worker pool, the design of libllmcpu's gemv pool made portable: a dispatch publishes a ticket, the
// workers and the caller take tasks from one counter, each worker reports its completion in a counter of its own, and
// the dispatch returns once every worker has reported. Workers spin for a while that adapts to how soon dispatches
// follow one another - from SYS_POOL_SPIN_MIN_NS to SYS_POOL_SPIN_MAX_NS - then park on an event that the next dispatch
// or a stop sets. One dispatch uses the workers at a time: a dispatch that finds them taken, by another thread or by
// the dispatch whose task it is running, runs its tasks on its own thread instead of waiting. The pool is also dd.h's
// dd_dispatch, for the libraries an application wires to it.

#include "sys_internal.h"

#include <stddef.h>
#include <stdint.h>

// How long an idle worker spins before it parks: it doubles when a dispatch came while spinning or soon after parking,
// and halves when a spin ran out, so a worker spins long only while dispatches come back to back.
static const uint64_t SYS_POOL_SPIN_MIN_NS = UINT64_C(16000);
static const uint64_t SYS_POOL_SPIN_MAX_NS = UINT64_C(1000000);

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
	uint64_t spin_ns = SYS_POOL_SPIN_MIN_NS;

	for (;;)
	{
		// Spin on the ticket for spin_ns, reading the clock every 64 spins, then park until a dispatch or a stop sets
		// the event. An even ticket is idle and an odd ticket is an active dispatch. A set event stays set until a wait
		// consumes it, so a dispatch that sees the flag before the wait begins is not lost; a stale signal only sends
		// the worker round this loop once more.
		uint32_t ticket = sys_atomic_load_u32(&pool->ticket);
		const uint64_t spin_start = sys_monotonic_ns();
		uint64_t parked_at = 0;
		bool parked = false;
		for (uint32_t spins = 1; ((ticket & 1u) == 0 || ticket == last) && sys_atomic_load_u32(&pool->stopping) == 0;
		     ++spins)
		{
			if (parked)
			{
				(void)sys_event_wait(&self->wake, SYS_WAIT_INFINITE);
			}
			else if ((spins & 63u) != 0 || sys_monotonic_ns() - spin_start < spin_ns)
			{
				sys_cpu_pause();
			}
			else
			{
				sys_atomic_store_u32(&self->parked, 1);
				parked = true;
				parked_at = sys_monotonic_ns();
				spin_ns = spin_ns / 2 > SYS_POOL_SPIN_MIN_NS ? spin_ns / 2 : SYS_POOL_SPIN_MIN_NS;
				ticket = sys_atomic_load_u32(&pool->ticket);
				if (((ticket & 1u) == 0 || ticket == last) && sys_atomic_load_u32(&pool->stopping) == 0)
				{
					(void)sys_event_wait(&self->wake, SYS_WAIT_INFINITE);
				}
			}
			ticket = sys_atomic_load_u32(&pool->ticket);
		}
		if (parked)
		{
			sys_atomic_store_u32(&self->parked, 0);
		}
		if (!parked || sys_monotonic_ns() - parked_at < SYS_POOL_SPIN_MAX_NS)
		{
			spin_ns = spin_ns * 2 < SYS_POOL_SPIN_MAX_NS ? spin_ns * 2 : SYS_POOL_SPIN_MAX_NS;
		}
		if (sys_atomic_load_u32(&pool->stopping) != 0)
		{
			return;
		}
		last = ticket;

		// Only workers with index <= active participate in this dispatch. Re-checking the ticket after loading active
		// ensures a non-participating worker that woke late cannot observe a later dispatch's active count under this
		// ticket.
		const uint32_t active = sys_atomic_load_u32(&pool->active);
		if (self->index <= active && sys_atomic_load_u32(&pool->ticket) == ticket)
		{
			sys_pool_take_tasks(pool, pool->ctx, pool->fn, pool->tasks, self->index);
			(void)sys_atomic_add_u32(&self->done, 1);
			if (sys_atomic_add_u32(&pool->remaining, UINT32_MAX) == 1)
			{
				if (sys_atomic_load_u32(&pool->caller_waiting) != 0)
				{
					sys_event_set(&pool->done_event);
				}
			}
		}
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
	if (participants > 1)
	{
		const dd_status done_status = sys_event_init(&pool->done_event, false, false, error);
		if (done_status != DD_OK)
		{
			sys_mutex_unlock_exclusive(&pool->dispatch);
			return done_status;
		}
	}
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
			if (sys_pool_started(pool) == 0)
			{
				sys_event_destroy(&pool->done_event);
			}
			else
			{
				sys_pool_stop_locked(pool);
			}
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
	(void)sys_atomic_add_u32(&pool->ticket, 2);
	for (uint32_t i = 0; i < started; ++i)
	{
		sys_event_set(&pool->workers[i].wake);
	}
	for (uint32_t i = 0; i < started; ++i)
	{
		sys_thread_join(&pool->workers[i].thread);
		sys_event_destroy(&pool->workers[i].wake);
	}
	sys_event_destroy(&pool->done_event);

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
	uint32_t started;
	if (tasks == 0)
	{
		return;
	}

	// The workers serve one dispatch at a time. A dispatch that finds them taken - by another thread's dispatch, or by
	// the dispatch whose task makes this one - runs its tasks here rather than wait, which for a nested dispatch would
	// never end.
	if (!sys_mutex_try_lock_exclusive(&pool->dispatch))
	{
		for (size_t task = 0; task < tasks; ++task)
		{
			fn(ctx, task, 0);
		}
		return;
	}
	started = sys_pool_started(pool);
	if (started == 0 || tasks == 1)
	{
		for (size_t task = 0; task < tasks; ++task)
		{
			fn(ctx, task, 0);
		}
		sys_mutex_unlock_exclusive(&pool->dispatch);
		return;
	}

	const uint32_t use = tasks - 1 < (size_t)started ? (uint32_t)(tasks - 1) : started;
	pool->fn = fn;
	pool->ctx = ctx;
	pool->tasks = tasks;
	sys_atomic_store_u32(&pool->active, use);
	sys_atomic_store_uptr(&pool->next, 0);
	sys_atomic_store_u32(&pool->remaining, use);
	sys_atomic_store_u32(&pool->caller_waiting, 0);

	// The ticket moves from even (idle) to odd (active): the task fields above are published before it moves.
	(void)sys_atomic_add_u32(&pool->ticket, 1);
	for (uint32_t i = 0; i < use; ++i)
	{
		if (sys_atomic_load_u32(&pool->workers[i].parked) != 0)
		{
			sys_event_set(&pool->workers[i].wake);
		}
	}

	sys_pool_take_tasks(pool, ctx, fn, tasks, 0);

	// Spin briefly for the participating workers, then park on done_event so a slow task does not burn a core.
	for (uint32_t spins = 0; sys_atomic_load_u32(&pool->remaining) != 0; ++spins)
	{
		if (spins < 1024u)
		{
			sys_cpu_pause();
			continue;
		}
		sys_atomic_store_u32(&pool->caller_waiting, 1);
		if (sys_atomic_load_u32(&pool->remaining) != 0)
		{
			(void)sys_event_wait(&pool->done_event, SYS_WAIT_INFINITE);
		}
		sys_atomic_store_u32(&pool->caller_waiting, 0);
	}

	// Mark the dispatch idle (even ticket) before releasing the dispatch lock.
	(void)sys_atomic_add_u32(&pool->ticket, 1);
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

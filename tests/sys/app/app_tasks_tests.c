// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: work queues, strands and their scheduler, and a loop of the application's own. A strand runs its work in the
// order posted, a strand of more than one runs its tasks together, a replace drops what waits, a replace_after holds the
// queue for its delay, a stop waits for the batch in flight, and the priorities choose the ready strand; a queue's ring
// is the caller's, a scheduler is made in the caller's block or from its allocator, with each allocation refused. Every
// wait is bounded, so a test that cannot finish fails instead of hanging.

#include "app_tests.h"

#include <stdio.h>

enum
{
	TASKS_BOUND_MS = 5000,
	TASKS_RING = 64,
	TASKS_NAME = 16
};

// ---- What the tasks did ------------------------------------------------------------------------------------------------

// What the tasks of a test did: the payloads in the order they ran and their times, under the lock; how many finished,
// ran at once and at most ran at once; and whether a task named "hold" waits for release, after it has set started.
typedef struct probe
{
	sys_mutex mutex;
	char items[TASKS_RING][TASKS_NAME];
	uint64_t times[TASKS_RING];
	uint32_t count;
	uint32_t done;
	uint32_t active;
	uint32_t peak;
	sys_event* started;
	sys_event* release;
} probe;

static void peak_note(uint32_t* peak, uint32_t now)
{
	uint32_t seen = sys_atomic_load_u32(peak);
	while (now > seen && !sys_atomic_compare_exchange_u32(peak, &seen, now))
	{
	}
}

static void probe_task(void* ctx, dd_view_u8 payload)
{
	probe* state = (probe*)ctx;
	const dd_string name = dd_string_make(payload.p, payload.len);
	peak_note(&state->peak, sys_atomic_add_u32(&state->active, 1) + 1);
	if (dd_string_eq(name, dd_string_cstr("hold")))
	{
		if (state->started != NULL)
		{
			sys_event_set(state->started);
		}
		if (state->release != NULL)
		{
			(void)sys_event_wait(state->release, TASKS_BOUND_MS);
		}
	}
	if (dd_string_eq(name, dd_string_cstr("sleep")))
	{
		if (state->started != NULL)
		{
			sys_event_set(state->started);
		}
		sys_sleep_ms(150);
	}
	if (dd_string_eq(name, dd_string_cstr("slow")))
	{
		sys_sleep_ms(3);
	}
	sys_mutex_lock_exclusive(&state->mutex);
	if (state->count < TASKS_RING)
	{
		const size_t n = payload.len < TASKS_NAME - 1 ? payload.len : TASKS_NAME - 1;
		if (n != 0)
		{
			memcpy(state->items[state->count], payload.p, n);
		}
		state->items[state->count][n] = '\0';
		state->times[state->count] = sys_monotonic_ns();
		state->count += 1;
	}
	sys_mutex_unlock_exclusive(&state->mutex);
	(void)sys_atomic_add_u32(&state->active, UINT32_MAX);
	(void)sys_atomic_add_u32(&state->done, 1);
}

// Whether the tasks ran with exactly these payloads, in this order.
static bool probe_items_are(probe* state, const char* const* expected, size_t n)
{
	bool same;
	sys_mutex_lock_exclusive(&state->mutex);
	same = state->count == n;
	for (size_t i = 0; same && i < n; ++i)
	{
		same = strcmp(state->items[i], expected[i]) == 0;
	}
	sys_mutex_unlock_exclusive(&state->mutex);
	return same;
}

typedef struct count_wait
{
	const uint32_t* word;
	uint32_t at_least;
} count_wait;

static bool count_reached(void* ctx)
{
	const count_wait* wait = (const count_wait*)ctx;
	return sys_atomic_load_u32(wait->word) >= wait->at_least;
}

// Waits, for at most timeout_ms, until the word holds at least at_least.
static bool wait_count(const uint32_t* word, uint32_t at_least, uint32_t timeout_ms)
{
	count_wait wait;
	wait.word = word;
	wait.at_least = at_least;
	return app_wait_for(count_reached, &wait, timeout_ms);
}

// Tasks that run together: each holds until another has joined it, or a bound passes, so a serial strand ends the test
// after the bound rather than hanging.
typedef struct overlap
{
	uint32_t active;
	uint32_t peak;
	uint32_t done;
} overlap;

static void overlapping_task(void* ctx, dd_view_u8 payload)
{
	overlap* state = (overlap*)ctx;
	(void)payload;
	peak_note(&state->peak, sys_atomic_add_u32(&state->active, 1) + 1);
	(void)wait_count(&state->peak, 2, 1000);
	(void)sys_atomic_add_u32(&state->active, UINT32_MAX);
	(void)sys_atomic_add_u32(&state->done, 1);
}

typedef struct stop_from_task
{
	sys_strand* strand;
	sys_event* began;
	sys_event* release;
	dd_status restart;
	uint32_t returned;
} stop_from_task;

static void stopping_task(void* ctx, dd_view_u8 payload)
{
	stop_from_task* state = (stop_from_task*)ctx;
	(void)payload;
	sys_event_set(state->began);
	(void)sys_event_wait(state->release, TASKS_BOUND_MS);
	sys_strand_stop(state->strand);
	state->restart = sys_strand_start(state->strand->tasks, state->strand->queues, NULL, state->strand);
	sys_atomic_store_u32(&state->returned, 1);
}

static void count_batch(void* ctx)
{
	(void)sys_atomic_add_u32((uint32_t*)ctx, 1);
}

typedef struct settlements
{
	uint32_t run[4];
	uint32_t discarded[4];
	uint32_t invalid;
} settlements;

static void settle_id(settlements* s, uint32_t* counts, dd_view_u8 payload)
{
	if (payload.len == 1 && payload.p[0] < sizeof s->run / sizeof s->run[0])
	{
		(void)sys_atomic_add_u32(&counts[payload.p[0]], 1);
	}
	else
	{
		(void)sys_atomic_add_u32(&s->invalid, 1);
	}
}

static void run_owned(void* ctx, dd_view_u8 payload)
{
	settlements* s = ctx;
	settle_id(s, s->run, payload);
}

static void discard_owned(void* ctx, dd_view_u8 payload)
{
	settlements* s = ctx;
	settle_id(s, s->discarded, payload);
}

static void expect_settled(dd_test* t, const settlements* s, uint8_t id, uint32_t run, uint32_t discarded)
{
	DD_EXPECT_EQ_U64(t, run, sys_atomic_load_u32(&s->run[id]));
	DD_EXPECT_EQ_U64(t, discarded, sys_atomic_load_u32(&s->discarded[id]));
	DD_EXPECT_EQ_U64(t, 0, sys_atomic_load_u32(&s->invalid));
}

static dd_status post_owned(sys_queue* q, settlements* s, uint8_t id)
{
	return sys_queue_post_owned(q, run_owned, s, (dd_view_u8){&id, 1}, discard_owned);
}

// ---- The bench ---------------------------------------------------------------------------------------------------------

// The rings the bench's queues hold their tasks in: the caller's, and static, so a case's frame stays small. The cases
// run one at a time, and each stops its strands before it returns.
static sys_task bench_rings[3][TASKS_RING];

// A scheduler from the test's memory, three queues over the rings, up to three strands over them, and the events a task
// named "hold" or "sleep" sets and waits for.
typedef struct bench
{
	sys_tasks* tasks;
	sys_queue queues[3];
	sys_queue* lists[3][2];
	sys_strand strands[3];
	bool started[3];
	sys_event began;
	sys_event release;
	probe state;
} bench;

static bool bench_open(dd_test* t, bench* b, uint32_t threads, uint32_t max_strands)
{
	const sys_tasks_config config = {threads, max_strands};
	memset(b, 0, sizeof *b);
	if (!DD_EXPECT_OK(t, sys_event_init(&b->began, false, false, NULL)))
	{
		return false;
	}
	if (!DD_EXPECT_OK(t, sys_event_init(&b->release, true, false, NULL)))
	{
		sys_event_destroy(&b->began);
		return false;
	}
	if (!DD_EXPECT_OK(t, sys_tasks_create(&config, t->alloc, &b->tasks, NULL)))
	{
		sys_event_destroy(&b->release);
		sys_event_destroy(&b->began);
		return false;
	}
	for (size_t i = 0; i < 3; ++i)
	{
		sys_queue_init(&b->queues[i], b->tasks, (sys_task_slice){bench_rings[i], TASKS_RING});
	}
	b->state.started = &b->began;
	b->state.release = &b->release;
	return true;
}

// Gives queue i a ring of capacity slots.
static void bench_ring(bench* b, size_t i, size_t capacity)
{
	sys_queue_init(&b->queues[i], b->tasks, (sys_task_slice){bench_rings[i], capacity});
}

// Starts strand i over count queues of the bench, from queue first.
static bool bench_strand(dd_test* t, bench* b, size_t i, size_t first, size_t count, sys_priority priority,
                         uint32_t concurrency)
{
	sys_strand_options options;
	memset(&options, 0, sizeof options);
	options.priority = priority;
	options.max_concurrency = concurrency;
	for (size_t q = 0; q < count; ++q)
	{
		b->lists[i][q] = &b->queues[first + q];
	}
	b->started[i] = DD_EXPECT_OK(t, sys_strand_start(b->tasks, (sys_queue_list){b->lists[i], count}, &options,
	                                                 &b->strands[i]));
	return b->started[i];
}

// Releases whatever holds, stops the strands, then the scheduler.
static void bench_close(dd_test* t, bench* b)
{
	sys_event_set(&b->release);
	for (size_t i = 0; i < 3; ++i)
	{
		if (b->started[i])
		{
			sys_strand_stop(&b->strands[i]);
		}
	}
	sys_tasks_destroy(b->tasks, t->alloc);
	sys_event_destroy(&b->release);
	sys_event_destroy(&b->began);
}

static bool post(dd_test* t, sys_queue* queue, sys_task_fn fn, void* ctx, const char* payload)
{
	return DD_EXPECT_OK(t, sys_queue_post(queue, fn, ctx, st_bytes(payload)));
}

// ---- Strands -----------------------------------------------------------------------------------------------------------

static void tasks_strand_in_order(dd_test* t)
{
	static bench b;
	char name[TASKS_NAME];
	bool in_order = true;
	if (!bench_open(t, &b, 4, 8))
	{
		return;
	}
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1))
	{
		for (int i = 0; i < 40; ++i)
		{
			(void)snprintf(name, sizeof name, "%d", i);
			(void)post(t, &b.queues[0], probe_task, &b.state, name);
		}
		DD_EXPECT(t, wait_count(&b.state.done, 40, TASKS_BOUND_MS));
		// The tasks run in the order they were posted, and a strand of one never runs two at once.
		sys_mutex_lock_exclusive(&b.state.mutex);
		in_order = b.state.count == 40;
		for (int i = 0; in_order && i < 40; ++i)
		{
			(void)snprintf(name, sizeof name, "%d", i);
			in_order = strcmp(b.state.items[i], name) == 0;
		}
		sys_mutex_unlock_exclusive(&b.state.mutex);
		DD_EXPECT(t, in_order);
		DD_EXPECT_EQ_U64(t, 1, sys_atomic_load_u32(&b.state.peak));
	}
	bench_close(t, &b);
}

static void tasks_strand_concurrent(dd_test* t)
{
	static bench b;
	overlap state;
	memset(&state, 0, sizeof state);
	if (!bench_open(t, &b, 4, 8))
	{
		return;
	}
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 4))
	{
		for (int i = 0; i < 4; ++i)
		{
			DD_EXPECT_OK(t, sys_queue_post(&b.queues[0], overlapping_task, &state, dd_view_u8_make(NULL, 0)));
		}
		DD_EXPECT(t, wait_count(&state.done, 4, 3 * TASKS_BOUND_MS));
		// More than one task of the strand is in flight at once.
		DD_EXPECT(t, sys_atomic_load_u32(&state.peak) >= 2);
	}
	bench_close(t, &b);
}

static void tasks_replace_drops_waiting(dd_test* t)
{
	static const char* const expected[] = {"hold", "kept"};
	static bench b;
	if (!bench_open(t, &b, 2, 8))
	{
		return;
	}
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1) && post(t, &b.queues[0], probe_task, &b.state, "hold") &&
	    DD_EXPECT_OK(t, sys_event_wait(&b.began, TASKS_BOUND_MS)))
	{
		(void)post(t, &b.queues[0], probe_task, &b.state, "dropped-a");
		(void)post(t, &b.queues[0], probe_task, &b.state, "dropped-b");
		DD_EXPECT_OK(t, sys_queue_replace(&b.queues[0], probe_task, &b.state, st_bytes("kept")));
		sys_event_set(&b.release);
		DD_EXPECT(t, wait_count(&b.state.done, 2, TASKS_BOUND_MS));
		// A replace drops the work that waited and runs only the new work.
		DD_EXPECT(t, probe_items_are(&b.state, expected, 2));
	}
	bench_close(t, &b);
}

static void tasks_replace_after_holds(dd_test* t)
{
	static const char* const expected[] = {"second", "third"};
	static bench b;
	uint64_t first_at;
	uint64_t second_at;
	if (!bench_open(t, &b, 2, 8))
	{
		return;
	}
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1))
	{
		first_at = sys_monotonic_ns();
		DD_EXPECT_OK(t, sys_queue_replace_after(&b.queues[0], 4000, probe_task, &b.state, st_bytes("first")));
		second_at = sys_monotonic_ns();
		// A second request replaces the first and restarts the hold; work posted after it waits with it.
		DD_EXPECT_OK(t, sys_queue_replace_after(&b.queues[0], 100, probe_task, &b.state, st_bytes("second")));
		(void)post(t, &b.queues[0], probe_task, &b.state, "third");
		DD_EXPECT(t, wait_count(&b.state.done, 2, 6 * TASKS_BOUND_MS));
		DD_EXPECT(t, probe_items_are(&b.state, expected, 2));
		// Nothing in the queue runs before its delay has passed, and the delay is the second's, not the first's.
		sys_mutex_lock_exclusive(&b.state.mutex);
		DD_EXPECT(t, b.state.count >= 1 && b.state.times[0] >= second_at + UINT64_C(100000000));
		DD_EXPECT(t, b.state.count >= 1 && b.state.times[0] < first_at + UINT64_C(3000000000));
		sys_mutex_unlock_exclusive(&b.state.mutex);
	}
	bench_close(t, &b);
}

static void tasks_stop_waits_for_batch(dd_test* t)
{
	static const char* const expected[] = {"sleep"};
	static bench b;
	if (!bench_open(t, &b, 2, 8))
	{
		return;
	}
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1) && post(t, &b.queues[0], probe_task, &b.state, "sleep") &&
	    DD_EXPECT_OK(t, sys_event_wait(&b.began, TASKS_BOUND_MS)))
	{
		(void)post(t, &b.queues[0], probe_task, &b.state, "queued");
		sys_strand_stop(&b.strands[0]);
		b.started[0] = false;
		// A stop returns only once the task in flight has finished, and drops the work waiting.
		DD_EXPECT(t, probe_items_are(&b.state, expected, 1));
	}
	bench_close(t, &b);
}

static void tasks_stop_from_own_task(dd_test* t)
{
	static bench b;
	stop_from_task state;
	settlements s = {0};
	memset(&state, 0, sizeof state);
	if (!bench_open(t, &b, 2, 8))
	{
		return;
	}
	bench_ring(&b, 0, 4);
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1))
	{
		state.strand = &b.strands[0];
		state.began = &b.began;
		state.release = &b.release;
		DD_EXPECT_OK(t, sys_queue_post(&b.queues[0], stopping_task, &state, dd_view_u8_make(NULL, 0)));
		if (DD_EXPECT_OK(t, sys_event_wait(&b.began, TASKS_BOUND_MS)))
		{
			DD_EXPECT_OK(t, post_owned(&b.queues[0], &s, 0));
		}
		sys_event_set(&b.release);
		// A stop from inside a task returns without waiting, but the strand cannot restart until its batch ends.
		if (DD_EXPECT(t, wait_count(&state.returned, 1, TASKS_BOUND_MS)))
		{
			DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, state.restart);
			sys_strand_stop(&b.strands[0]);
			expect_settled(t, &s, 0, 0, 1);
			if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1))
			{
				(void)post(t, &b.queues[0], probe_task, &b.state, "restarted");
				DD_EXPECT(t, wait_count(&b.state.done, 1, TASKS_BOUND_MS));
			}
		}
	}
	bench_close(t, &b);
}

static void tasks_owned_replacement(dd_test* t)
{
	static bench b;
	settlements s = {0};
	if (!bench_open(t, &b, 1, 2))
	{
		return;
	}
	bench_ring(&b, 0, 1);
	sys_queue* q = &b.queues[0];
	DD_EXPECT_OK(t, post_owned(q, &s, 0));
	DD_EXPECT_STATUS(t, DD_LIMIT, post_owned(q, &s, 1));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_queue_replace_owned(q, run_owned, &s, (dd_view_u8){NULL, 1}, discard_owned));
	uint8_t id = 2;
	DD_EXPECT_OK(t, sys_queue_replace_after_owned(q, 60000, run_owned, &s, (dd_view_u8){&id, 1}, discard_owned));
	expect_settled(t, &s, 0, 0, 1);
	id = 3;
	DD_EXPECT_OK(t, sys_queue_replace_owned(q, run_owned, &s, (dd_view_u8){&id, 1}, discard_owned));
	expect_settled(t, &s, 2, 0, 1);
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1))
	{
		DD_EXPECT(t, wait_count(&s.run[3], 1, TASKS_BOUND_MS));
	}
	bench_close(t, &b);
	expect_settled(t, &s, 1, 0, 0);
	expect_settled(t, &s, 3, 1, 0);
}

static void tasks_owned_close_and_stop(dd_test* t)
{
	static bench b;
	settlements s = {0};
	if (!bench_open(t, &b, 1, 2))
	{
		return;
	}
	DD_EXPECT_OK(t, post_owned(&b.queues[0], &s, 0));
	sys_queue_close(&b.queues[0]);
	expect_settled(t, &s, 0, 0, 1);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, post_owned(&b.queues[0], &s, 0));

	if (bench_strand(t, &b, 0, 1, 1, SYS_PRIORITY_NORMAL, 1))
	{
		sys_strand_stop(&b.strands[0]);
	}
	DD_EXPECT_OK(t, post_owned(&b.queues[1], &s, 1)); // no longer served
	DD_EXPECT_OK(t, post_owned(&b.queues[2], &s, 2)); // never served
	sys_tasks_stop(b.tasks);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, post_owned(&b.queues[2], &s, 3));
	bench_close(t, &b); // destroy after stop cannot settle anything twice
	expect_settled(t, &s, 0, 0, 1);
	expect_settled(t, &s, 1, 0, 1);
	expect_settled(t, &s, 2, 0, 1);
	expect_settled(t, &s, 3, 0, 0);
}

typedef enum retirement_stop
{
	RETIRE_CLOSE,
	RETIRE_STOP_STRAND,
	RETIRE_STOP_SCHEDULER,
} retirement_stop;

typedef struct retirement_race
{
	sys_queue* queue;
	sys_strand* strand;
	retirement_stop action;
	sys_event entered;
	sys_event release;
	settlements counts;
	dd_status replace_status;
	dd_status post_status;
	dd_status wait_status;
	size_t visible;
	uint32_t stopped;
} retirement_race;

static void run_during_retirement(void* ctx, dd_view_u8 payload)
{
	retirement_race* r = ctx;
	run_owned(&r->counts, payload);
}

static void discard_while_posting(void* ctx, dd_view_u8 payload)
{
	retirement_race* r = ctx;
	discard_owned(&r->counts, payload);
	r->visible = sys_queue_size(r->queue);
	r->post_status = post_owned(r->queue, &r->counts, 2);
	sys_event_set(&r->entered);
	r->wait_status = sys_event_wait(&r->release, TASKS_BOUND_MS);
}

static void replace_during_work(void* ctx)
{
	retirement_race* r = ctx;
	uint8_t id = 1;
	r->replace_status = sys_queue_replace_owned(r->queue, run_owned, &r->counts, (dd_view_u8){&id, 1}, discard_owned);
}

static void stop_during_retirement(void* ctx)
{
	retirement_race* r = ctx;
	switch (r->action)
	{
	case RETIRE_CLOSE: sys_queue_close(r->queue); break;
	case RETIRE_STOP_STRAND: sys_strand_stop(r->strand); break;
	case RETIRE_STOP_SCHEDULER: sys_tasks_stop(r->queue->owner); break;
	}
	sys_atomic_store_u32(&r->stopped, 1);
}

static bool queue_empty(void* ctx)
{
	return sys_queue_size(ctx) == 0;
}

static void owned_discard_races_stop(dd_test* t, retirement_stop action)
{
	static bench b;
	retirement_race r = {0};
	sys_thread replace = {0};
	sys_thread stop = {0};
	if (!bench_open(t, &b, 2, 2))
	{
		return;
	}
	r.queue = &b.queues[0];
	r.strand = &b.strands[0];
	r.action = action;
	r.wait_status = DD_INVALID_ARGUMENT;
	const bool entered = DD_EXPECT_OK(t, sys_event_init(&r.entered, true, false, NULL));
	const bool release = DD_EXPECT_OK(t, sys_event_init(&r.release, true, false, NULL));
	const uint8_t old = 0;
	if (entered && release && bench_strand(t, &b, 0, 0, 2, SYS_PRIORITY_NORMAL, 1) &&
	    post(t, r.queue, probe_task, &b.state, "hold") && DD_EXPECT_OK(t, sys_event_wait(&b.began, TASKS_BOUND_MS)) &&
	    DD_EXPECT_OK(t, sys_queue_post_owned(r.queue, run_during_retirement, &r, (dd_view_u8){&old, 1},
	                                         discard_while_posting)) &&
	    DD_EXPECT_OK(t, sys_thread_start(&replace, replace_during_work, &r, NULL)))
	{
		if (DD_EXPECT_OK(t, sys_event_wait(&r.entered, TASKS_BOUND_MS)))
		{
			DD_EXPECT_EQ_U64(t, 1, r.visible);
			DD_EXPECT_OK(t, r.post_status);
			// A replace while another thread's discard runs is taken: what it drops waits behind that discard.
			const uint8_t newest = 3;
			DD_EXPECT_OK(t, sys_queue_replace_owned(r.queue, run_owned, &r.counts, (dd_view_u8){&newest, 1},
			                                        discard_owned));
			(void)post(t, &b.queues[1], probe_task, &b.state, "unrelated");
			sys_event_set(&b.release);
			DD_EXPECT(t, wait_count(&b.state.done, 2, TASKS_BOUND_MS));
			DD_EXPECT_EQ_U64(t, 1, sys_queue_size(r.queue));
			if (DD_EXPECT_OK(t, sys_thread_start(&stop, stop_during_retirement, &r, NULL)))
			{
				DD_EXPECT(t, app_wait_for(queue_empty, r.queue, TASKS_BOUND_MS));
				DD_EXPECT_EQ_U64(t, 0, sys_atomic_load_u32(&r.stopped));
			}
		}
		sys_event_set(&r.release);
		sys_thread_join(&replace);
		sys_thread_join(&stop);
		DD_EXPECT_OK(t, r.replace_status);
		DD_EXPECT_OK(t, r.wait_status);
		DD_EXPECT_EQ_U64(t, 1, sys_atomic_load_u32(&r.stopped));
		expect_settled(t, &r.counts, 0, 0, 1);
		expect_settled(t, &r.counts, 1, 0, 1);
		expect_settled(t, &r.counts, 2, 0, 1);
		expect_settled(t, &r.counts, 3, 0, 1);
	}
	bench_close(t, &b);
	if (release)
	{
		sys_event_destroy(&r.release);
	}
	if (entered)
	{
		sys_event_destroy(&r.entered);
	}
}

static void tasks_owned_discard_races_close(dd_test* t)
{
	owned_discard_races_stop(t, RETIRE_CLOSE);
}

static void tasks_owned_discard_races_strand_stop(dd_test* t)
{
	owned_discard_races_stop(t, RETIRE_STOP_STRAND);
}

static void tasks_owned_discard_races_scheduler_stop(dd_test* t)
{
	owned_discard_races_stop(t, RETIRE_STOP_SCHEDULER);
}

static void tasks_scheduler_stop(dd_test* t)
{
	static const char* const expected[] = {"before"};
	static bench b;
	if (!bench_open(t, &b, 2, 8))
	{
		return;
	}
	bench_ring(&b, 0, 8);
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1) && post(t, &b.queues[0], probe_task, &b.state, "before"))
	{
		DD_EXPECT(t, wait_count(&b.state.done, 1, TASKS_BOUND_MS));
		sys_tasks_stop(b.tasks);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 sys_queue_post(&b.queues[0], probe_task, &b.state, dd_view_u8_make(NULL, 0)));
		DD_EXPECT_EQ_U64(t, 0, sys_queue_size(&b.queues[0]));
		DD_EXPECT(t, probe_items_are(&b.state, expected, 1));
	}
	bench_close(t, &b);
}

static void tasks_closed_queue(dd_test* t)
{
	static bench b;
	if (!bench_open(t, &b, 1, 2))
	{
		return;
	}
	bench_ring(&b, 0, 4);
	sys_queue_close(&b.queues[0]);
	// A closed queue refuses a post and a replace, and holds nothing.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_queue_post(&b.queues[0], probe_task, &b.state, dd_view_u8_make(NULL, 0)));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_queue_replace(&b.queues[0], probe_task, &b.state, dd_view_u8_make(NULL, 0)));
	DD_EXPECT_EQ_U64(t, 0, sys_queue_size(&b.queues[0]));
	bench_close(t, &b);
}

static void tasks_full_queue(dd_test* t)
{
	static bench b;
	if (!bench_open(t, &b, 1, 2))
	{
		return;
	}
	bench_ring(&b, 0, 2);
	(void)post(t, &b.queues[0], probe_task, &b.state, "a");
	(void)post(t, &b.queues[0], probe_task, &b.state, "b");
	// A full ring refuses a post, and keeps what it held.
	DD_EXPECT_STATUS(t, DD_LIMIT, sys_queue_post(&b.queues[0], probe_task, &b.state, dd_view_u8_make(NULL, 0)));
	DD_EXPECT_EQ_U64(t, 2, sys_queue_size(&b.queues[0]));
	bench_close(t, &b);
}

// The ring is the caller's: a queue with none, or a zeroed one, is refused, and holds nothing.
static void tasks_queue_without_ring(dd_test* t)
{
	static bench b;
	sys_queue zeroed;
	memset(&zeroed, 0, sizeof zeroed);
	if (!bench_open(t, &b, 1, 2))
	{
		return;
	}
	sys_queue_init(&b.queues[0], b.tasks, (sys_task_slice){NULL, 0});
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_queue_post(&b.queues[0], probe_task, &b.state, dd_view_u8_make(NULL, 0)));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_queue_post(&zeroed, probe_task, &b.state, dd_view_u8_make(NULL, 0)));
	DD_EXPECT_EQ_U64(t, 0, sys_queue_size(&b.queues[0]));
	DD_EXPECT_EQ_U64(t, 0, sys_queue_size(&zeroed));
	bench_close(t, &b);
}

static void tasks_payload_copied(dd_test* t)
{
	static const char* const expected[] = {"hold", "abc"};
	static bench b;
	static uint8_t oversized[SYS_TASK_PAYLOAD + 1];
	uint8_t buffer[8] = {'a', 'b', 'c'};
	if (!bench_open(t, &b, 2, 8))
	{
		return;
	}
	bench_ring(&b, 0, 8);
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1) && post(t, &b.queues[0], probe_task, &b.state, "hold") &&
	    DD_EXPECT_OK(t, sys_event_wait(&b.began, TASKS_BOUND_MS)))
	{
		DD_EXPECT_OK(t, sys_queue_post(&b.queues[0], probe_task, &b.state, dd_view_u8_make(buffer, 3)));
		memcpy(buffer, "zzz", 3);
		sys_event_set(&b.release);
		DD_EXPECT(t, wait_count(&b.state.done, 2, TASKS_BOUND_MS));
		// A task reads the payload it was posted with, not what the caller changed it to.
		DD_EXPECT(t, probe_items_are(&b.state, expected, 2));
		// A payload over the task's size, and a task without a function, are refused.
		memset(oversized, 'x', sizeof oversized);
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 sys_queue_post(&b.queues[0], probe_task, &b.state,
		                                dd_view_u8_make(oversized, sizeof oversized)));
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 sys_queue_post(&b.queues[0], NULL, &b.state, dd_view_u8_make(NULL, 0)));
	}
	bench_close(t, &b);
}

static void tasks_interactive_before_bulk(dd_test* t)
{
	static const char* const expected[] = {"hold", "interactive-1", "interactive-2", "bulk-1", "bulk-2"};
	static bench b;
	if (!bench_open(t, &b, 1, 8))
	{
		return;
	}
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1) &&
	    bench_strand(t, &b, 1, 1, 1, SYS_PRIORITY_INTERACTIVE, 1) &&
	    bench_strand(t, &b, 2, 2, 1, SYS_PRIORITY_BULK, 1) && post(t, &b.queues[0], probe_task, &b.state, "hold") &&
	    DD_EXPECT_OK(t, sys_event_wait(&b.began, TASKS_BOUND_MS)))
	{
		// The blocking task holds the only thread while the others become ready.
		(void)post(t, &b.queues[2], probe_task, &b.state, "bulk-1");
		(void)post(t, &b.queues[2], probe_task, &b.state, "bulk-2");
		(void)post(t, &b.queues[1], probe_task, &b.state, "interactive-1");
		(void)post(t, &b.queues[1], probe_task, &b.state, "interactive-2");
		sys_event_set(&b.release);
		DD_EXPECT(t, wait_count(&b.state.done, 5, TASKS_BOUND_MS));
		// The interactive strand is served before the bulk one that was ready first.
		DD_EXPECT(t, probe_items_are(&b.state, expected, 5));
	}
	bench_close(t, &b);
}

// A long batch of bulk work gives what it has not begun back to its queue, so interactive work posted meanwhile runs
// before the rest of it rather than after all 24.
static void tasks_long_batch_yields(dd_test* t)
{
	static bench b;
	enum
	{
		SLOW = 24
	};
	if (!bench_open(t, &b, 1, 8))
	{
		return;
	}
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_BULK, 1) &&
	    bench_strand(t, &b, 1, 1, 1, SYS_PRIORITY_INTERACTIVE, 1) &&
	    post(t, &b.queues[0], probe_task, &b.state, "hold") &&
	    DD_EXPECT_OK(t, sys_event_wait(&b.began, TASKS_BOUND_MS)))
	{
		for (int i = 0; i < SLOW; ++i)
		{
			(void)post(t, &b.queues[0], probe_task, &b.state, "slow");
		}
		sys_event_set(&b.release);
		DD_EXPECT(t, wait_count(&b.state.done, 2, TASKS_BOUND_MS));
		(void)post(t, &b.queues[1], probe_task, &b.state, "interactive");
		DD_EXPECT(t, wait_count(&b.state.done, SLOW + 2, TASKS_BOUND_MS));
		uint32_t at = 0;
		sys_mutex_lock_exclusive(&b.state.mutex);
		while (at < b.state.count && strcmp(b.state.items[at], "interactive") != 0)
		{
			++at;
		}
		sys_mutex_unlock_exclusive(&b.state.mutex);
		DD_EXPECT(t, at < SLOW / 2);
	}
	bench_close(t, &b);
}

static void tasks_queues_in_listed_order(dd_test* t)
{
	static const char* const expected[] = {"hold", "high-1", "low-2"};
	static bench b;
	if (!bench_open(t, &b, 2, 8))
	{
		return;
	}
	bench_ring(&b, 0, 8);
	bench_ring(&b, 1, 8);
	// The strand serves queue 0, the high one, before queue 1, the low one.
	if (bench_strand(t, &b, 0, 0, 2, SYS_PRIORITY_NORMAL, 1) && post(t, &b.queues[1], probe_task, &b.state, "hold") &&
	    DD_EXPECT_OK(t, sys_event_wait(&b.began, TASKS_BOUND_MS)))
	{
		(void)post(t, &b.queues[1], probe_task, &b.state, "low-2");
		(void)post(t, &b.queues[0], probe_task, &b.state, "high-1");
		sys_event_set(&b.release);
		DD_EXPECT(t, wait_count(&b.state.done, 3, TASKS_BOUND_MS));
		DD_EXPECT(t, probe_items_are(&b.state, expected, 3));
	}
	bench_close(t, &b);
}

static void tasks_strand_restarts(dd_test* t)
{
	static const char* const expected[] = {"first", "second"};
	static bench b;
	if (!bench_open(t, &b, 2, 8))
	{
		return;
	}
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1) && post(t, &b.queues[0], probe_task, &b.state, "first"))
	{
		DD_EXPECT(t, wait_count(&b.state.done, 1, TASKS_BOUND_MS));
		sys_strand_stop(&b.strands[0]);
		b.started[0] = false;
		// A stopped strand starts again, and runs in order across the restart.
		if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1) &&
		    post(t, &b.queues[0], probe_task, &b.state, "second"))
		{
			DD_EXPECT(t, wait_count(&b.state.done, 2, TASKS_BOUND_MS));
			sys_strand_stop(&b.strands[0]);
			b.started[0] = false;
			DD_EXPECT(t, probe_items_are(&b.state, expected, 2));
		}
	}
	bench_close(t, &b);
}

static void tasks_strand_limit(dd_test* t)
{
	static bench b;
	sys_strand_options options;
	sys_queue* second[1];
	sys_strand extra;
	memset(&options, 0, sizeof options);
	memset(&extra, 0, sizeof extra);
	options.priority = SYS_PRIORITY_NORMAL;
	options.max_concurrency = 1;
	if (!bench_open(t, &b, 1, 1))
	{
		return;
	}
	second[0] = &b.queues[1];
	if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1))
	{
		// A strand beyond the limit is refused, and starts once a strand has stopped.
		DD_EXPECT_STATUS(t, DD_LIMIT, sys_strand_start(b.tasks, (sys_queue_list){second, 1}, &options, &extra));
		sys_strand_stop(&b.strands[0]);
		b.started[0] = false;
		if (DD_EXPECT_OK(t, sys_strand_start(b.tasks, (sys_queue_list){second, 1}, &options, &extra)))
		{
			sys_strand_stop(&extra);
		}
	}
	bench_close(t, &b);
}

static void tasks_after_batch_hook(dd_test* t)
{
	static bench b;
	uint32_t batches = 0;
	sys_strand_options options;
	sys_queue* queues[1];
	memset(&options, 0, sizeof options);
	options.priority = SYS_PRIORITY_NORMAL;
	options.max_concurrency = 1;
	options.after_batch = count_batch;
	options.after_ctx = &batches;
	if (!bench_open(t, &b, 2, 8))
	{
		return;
	}
	queues[0] = &b.queues[0];
	if (DD_EXPECT_OK(t, sys_strand_start(b.tasks, (sys_queue_list){queues, 1}, &options, &b.strands[0])))
	{
		for (int i = 0; i < 3; ++i)
		{
			(void)post(t, &b.queues[0], probe_task, &b.state, "task");
		}
		DD_EXPECT(t, wait_count(&b.state.done, 3, TASKS_BOUND_MS));
		sys_strand_stop(&b.strands[0]);
		// The hook runs after a batch, before the stop returns.
		DD_EXPECT(t, sys_atomic_load_u32(&batches) >= 1);
	}
	bench_close(t, &b);
}

static void tasks_scheduler_config(dd_test* t)
{
	const sys_tasks_config no_threads = {0, 1};
	const sys_tasks_config no_strands = {1, 0};
	const sys_tasks_config too_many = {65, 1};
	sys_tasks* tasks = NULL;
	// A scheduler needs a thread, no more than 64, and a strand.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_tasks_create(&no_threads, t->alloc, &tasks, NULL));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_tasks_create(&no_strands, t->alloc, &tasks, NULL));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_tasks_create(&too_many, t->alloc, &tasks, NULL));
	DD_EXPECT(t, tasks == NULL);
	DD_EXPECT_EQ_U64(t, 0, sys_tasks_size(NULL));
}

// A scheduler made in the caller's block: of the size asked, aligned to 8, alive until the scheduler stops.
static void tasks_scheduler_in_block(dd_test* t)
{
	static const char* const expected[] = {"in-block"};
	const sys_tasks_config config = {2, 4};
	const size_t size = sys_tasks_size(&config);
	uint8_t* block = (uint8_t*)dd_alloc(t->alloc, size + 8);
	sys_tasks* tasks = NULL;
	sys_queue queue;
	sys_queue* queues[1] = {&queue};
	sys_strand strand;
	sys_strand_options options;
	probe state;
	memset(&state, 0, sizeof state);
	memset(&strand, 0, sizeof strand);
	memset(&options, 0, sizeof options);
	if (!DD_EXPECT(t, size != 0 && block != NULL))
	{
		dd_free(t->alloc, block, size + 8);
		return;
	}
	// A block short of the size, or not aligned to 8, is refused.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_tasks_init(dd_slice_u8_make(block, size - 1), &config, &tasks, NULL));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_tasks_init(dd_slice_u8_make(block + 4, size), &config, &tasks, NULL));
	DD_EXPECT(t, tasks == NULL);
	if (DD_EXPECT_OK(t, sys_tasks_init(dd_slice_u8_make(block, size), &config, &tasks, NULL)))
	{
		sys_queue_init(&queue, tasks, (sys_task_slice){bench_rings[0], 4});
		if (DD_EXPECT_OK(t, sys_strand_start(tasks, (sys_queue_list){queues, 1}, &options, &strand)))
		{
			(void)post(t, &queue, probe_task, &state, "in-block");
			DD_EXPECT(t, wait_count(&state.done, 1, TASKS_BOUND_MS));
			sys_strand_stop(&strand);
			DD_EXPECT(t, probe_items_are(&state, expected, 1));
		}
		sys_tasks_stop(tasks);
	}
	dd_free(t->alloc, block, size + 8);
}

static dd_status tasks_create_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const sys_tasks_config config = {1, 2};
	sys_tasks* tasks = NULL;
	const dd_status status = sys_tasks_create(&config, alloc, &tasks, NULL);
	(void)t;
	(void)ctx;
	if (status == DD_OK)
	{
		sys_tasks_destroy(tasks, alloc);
	}
	return status;
}

// A scheduler from the caller's allocator, with its one allocation refused, is not made and leaves nothing.
static void tasks_create_refused(dd_test* t)
{
	dd_test_refuse_each(t, tasks_create_once, NULL);
	// Destroying none is ignored.
	sys_tasks_destroy(NULL, t->alloc);
}

// ---- Loops -------------------------------------------------------------------------------------------------------------

// The loop tests hold a loop's first wait until the test has started it, since a loop's state is set after its thread
// is made.
typedef struct loop_state
{
	uint32_t iterations;
	uint32_t finished;
	uint32_t woken;
	uint32_t waited;
	uint32_t stopping_seen;
	uint32_t returned_from_own_stop;
	sys_event* go;
} loop_state;

static void counting_loop(sys_loop* loop, void* ctx)
{
	loop_state* state = (loop_state*)ctx;
	while (!sys_loop_stopping(loop))
	{
		(void)sys_atomic_add_u32(&state->iterations, 1);
		(void)sys_loop_wait(loop, 5);
	}
	sys_atomic_store_u32(&state->finished, 1);
}

static void waiting_loop(sys_loop* loop, void* ctx)
{
	loop_state* state = (loop_state*)ctx;
	(void)sys_event_wait(state->go, TASKS_BOUND_MS);
	sys_atomic_store_u32(&state->woken, sys_loop_wait(loop, TASKS_BOUND_MS) ? 1u : 0u);
	sys_atomic_store_u32(&state->finished, 1);
}

static void timed_loop(sys_loop* loop, void* ctx)
{
	loop_state* state = (loop_state*)ctx;
	sys_atomic_store_u32(&state->waited, sys_loop_wait(loop, 20) ? 1u : 0u);
	sys_atomic_store_u32(&state->finished, 1);
}

static void stopped_loop(sys_loop* loop, void* ctx)
{
	loop_state* state = (loop_state*)ctx;
	(void)sys_event_wait(state->go, TASKS_BOUND_MS);
	sys_atomic_store_u32(&state->waited, sys_loop_wait(loop, TASKS_BOUND_MS) ? 1u : 0u);
	sys_atomic_store_u32(&state->finished, 1);
}

static void self_stopping_loop(sys_loop* loop, void* ctx)
{
	loop_state* state = (loop_state*)ctx;
	(void)sys_event_wait(state->go, TASKS_BOUND_MS);
	sys_loop_stop(loop);
	sys_atomic_store_u32(&state->returned_from_own_stop, 1);
	sys_atomic_store_u32(&state->stopping_seen, sys_loop_stopping(loop) ? 1u : 0u);
	sys_atomic_store_u32(&state->finished, 1);
}

// A loop's state and the event that holds its first wait.
typedef struct loop_bench
{
	sys_loop loop;
	sys_event go;
	loop_state state;
} loop_bench;

static bool loop_open(dd_test* t, loop_bench* b, sys_loop_fn fn)
{
	memset(b, 0, sizeof *b);
	b->state.waited = 1;
	b->state.go = &b->go;
	if (!DD_EXPECT_OK(t, sys_event_init(&b->go, false, false, NULL)))
	{
		return false;
	}
	if (!DD_EXPECT_OK(t, sys_loop_start(&b->loop, fn, &b->state, NULL)))
	{
		sys_event_destroy(&b->go);
		return false;
	}
	return true;
}

static void loop_close(loop_bench* b)
{
	sys_event_set(&b->go);
	sys_loop_stop(&b->loop);
	sys_event_destroy(&b->go);
}

static void loop_runs_until_stop(dd_test* t)
{
	loop_bench b;
	if (!loop_open(t, &b, counting_loop))
	{
		return;
	}
	// The loop runs its body, and ends once a stop is requested.
	DD_EXPECT(t, wait_count(&b.state.iterations, 3, TASKS_BOUND_MS));
	sys_loop_request_stop(&b.loop);
	sys_loop_stop(&b.loop);
	DD_EXPECT_EQ_U64(t, 1, sys_atomic_load_u32(&b.state.finished));
	loop_close(&b);
}

static void loop_wake_ends_wait(dd_test* t)
{
	loop_bench b;
	if (!loop_open(t, &b, waiting_loop))
	{
		return;
	}
	sys_event_set(&b.go);
	sys_loop_wake(&b.loop);
	// The loop's wait ends, answered true because the loop was woken.
	DD_EXPECT(t, wait_count(&b.state.finished, 1, TASKS_BOUND_MS));
	sys_loop_stop(&b.loop);
	DD_EXPECT_EQ_U64(t, 1, sys_atomic_load_u32(&b.state.woken));
	loop_close(&b);
}

static void loop_wait_times_out(dd_test* t)
{
	loop_bench b;
	if (!loop_open(t, &b, timed_loop))
	{
		return;
	}
	// A wait that runs out answers false.
	DD_EXPECT(t, wait_count(&b.state.finished, 1, TASKS_BOUND_MS));
	sys_loop_stop(&b.loop);
	DD_EXPECT_EQ_U64(t, 0, sys_atomic_load_u32(&b.state.waited));
	loop_close(&b);
}

static void loop_stop_ends_wait(dd_test* t)
{
	loop_bench b;
	uint64_t before;
	uint64_t elapsed;
	if (!loop_open(t, &b, stopped_loop))
	{
		return;
	}
	sys_event_set(&b.go);
	before = sys_monotonic_ns();
	sys_loop_stop(&b.loop);
	elapsed = sys_monotonic_ns() - before;
	// A stop answers a wait false, without waiting out the wait.
	DD_EXPECT_EQ_U64(t, 0, sys_atomic_load_u32(&b.state.waited));
	DD_EXPECT(t, elapsed < UINT64_C(4000000000));
	loop_close(&b);
}

static void loop_stop_from_itself(dd_test* t)
{
	loop_bench b;
	if (!loop_open(t, &b, self_stopping_loop))
	{
		return;
	}
	sys_event_set(&b.go);
	DD_EXPECT(t, wait_count(&b.state.finished, 1, TASKS_BOUND_MS));
	sys_loop_stop(&b.loop);
	// A stop from the loop returns instead of joining itself, and the loop is asked to end.
	DD_EXPECT_EQ_U64(t, 1, sys_atomic_load_u32(&b.state.returned_from_own_stop));
	DD_EXPECT_EQ_U64(t, 1, sys_atomic_load_u32(&b.state.stopping_seen));
	loop_close(&b);
}

// A held queue is served at its time though a loop that was idle has since taken a long task: the loop waiting for the
// time may be the one that takes it, and another must then wait in its place. Which loop wakes is the system's choice, so
// the case is played several times.
static void tasks_hold_outlives_its_waiter(dd_test* t)
{
	static bench b;
	for (int round = 0; round < 8; ++round)
	{
		if (!bench_open(t, &b, 2, 8))
		{
			return;
		}
		if (bench_strand(t, &b, 0, 0, 1, SYS_PRIORITY_NORMAL, 1) &&
		    bench_strand(t, &b, 1, 1, 1, SYS_PRIORITY_NORMAL, 1))
		{
			sys_sleep_ms(10);
			DD_EXPECT_OK(t, sys_queue_replace_after(&b.queues[0], 60, probe_task, &b.state, st_bytes("due")));
			sys_sleep_ms(10);
			(void)post(t, &b.queues[1], probe_task, &b.state, "hold");
			DD_EXPECT_OK(t, sys_event_wait(&b.began, TASKS_BOUND_MS));
			DD_EXPECT(t, wait_count(&b.state.done, 1, TASKS_BOUND_MS / 2));
		}
		bench_close(t, &b);
	}
}

static const dd_test_case tasks_cases[] = {
	{"strand_in_order", tasks_strand_in_order},
	{"strand_concurrent", tasks_strand_concurrent},
	{"replace_drops_waiting", tasks_replace_drops_waiting},
	{"replace_after_holds", tasks_replace_after_holds},
	{"hold_outlives_its_waiter", tasks_hold_outlives_its_waiter},
	{"stop_waits_for_batch", tasks_stop_waits_for_batch},
	{"stop_from_own_task", tasks_stop_from_own_task},
	{"owned_replacement", tasks_owned_replacement},
	{"owned_close_and_stop", tasks_owned_close_and_stop},
	{"owned_discard_races_close", tasks_owned_discard_races_close},
	{"owned_discard_races_strand_stop", tasks_owned_discard_races_strand_stop},
	{"owned_discard_races_scheduler_stop", tasks_owned_discard_races_scheduler_stop},
	{"scheduler_stop", tasks_scheduler_stop},
	{"closed_queue", tasks_closed_queue},
	{"full_queue", tasks_full_queue},
	{"queue_without_ring", tasks_queue_without_ring},
	{"payload_copied", tasks_payload_copied},
	{"interactive_before_bulk", tasks_interactive_before_bulk},
	{"long_batch_yields", tasks_long_batch_yields},
	{"queues_in_listed_order", tasks_queues_in_listed_order},
	{"strand_restarts", tasks_strand_restarts},
	{"strand_limit", tasks_strand_limit},
	{"after_batch_hook", tasks_after_batch_hook},
	{"scheduler_config", tasks_scheduler_config},
	{"scheduler_in_block", tasks_scheduler_in_block},
	{"create_refused", tasks_create_refused},
	{"loop_runs_until_stop", loop_runs_until_stop},
	{"loop_wake_ends_wait", loop_wake_ends_wait},
	{"loop_wait_times_out", loop_wait_times_out},
	{"loop_stop_ends_wait", loop_stop_ends_wait},
	{"loop_stop_from_itself", loop_stop_from_itself},
};

const dd_test_suite app_tasks_suite = {"tasks", tasks_cases, sizeof tasks_cases / sizeof tasks_cases[0]};

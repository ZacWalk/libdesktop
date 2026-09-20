// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys's threads - starting and joining them, naming and identifying them, sleeping and yielding - its locks and
// events, its atomics, and its worker pool, which must run every task exactly once and finish each dispatch before it
// returns, alone and as dd.h's dispatch.

#include "sys_tests.h"

typedef struct thread_probe
{
	uint64_t id;
	int32_t value;
} thread_probe;

static void probe_thread(void* ctx)
{
	thread_probe* probe = (thread_probe*)ctx;
	probe->id = sys_thread_id();
	sys_thread_set_name(dd_string_cstr("sys-test-probe"));
	probe->value = 42;
}

typedef struct counter_context
{
	sys_mutex* mutex;
	uint64_t* total;
	uint32_t iterations;
} counter_context;

static void counting_thread(void* ctx)
{
	counter_context* counter = (counter_context*)ctx;
	for (uint32_t i = 0; i < counter->iterations; ++i)
	{
		sys_mutex_lock_exclusive(counter->mutex);
		*counter->total += 1;
		sys_mutex_unlock_exclusive(counter->mutex);
	}
}

typedef struct event_setter
{
	sys_event* event;
	uint32_t delay_ms;
} event_setter;

static void setting_thread(void* ctx)
{
	event_setter* setter = (event_setter*)ctx;
	sys_sleep_ms(setter->delay_ms);
	sys_event_set(setter->event);
}

typedef struct atomic_context
{
	uint32_t* word;
	uint32_t iterations;
} atomic_context;

static void atomic_thread(void* ctx)
{
	atomic_context* work = (atomic_context*)ctx;
	for (uint32_t i = 0; i < work->iterations; ++i)
	{
		(void)sys_atomic_add_u32(work->word, 1);
	}
}

// What each task does: it counts itself, and records a worker number that is no participant's.
typedef struct pool_context
{
	uint32_t* runs;
	uint32_t out_of_range;
	uint32_t participants;
} pool_context;

static void pool_task(void* ctx, size_t task, uint32_t worker)
{
	pool_context* work = (pool_context*)ctx;
	(void)sys_atomic_add_u32(&work->runs[task], 1);
	if (worker >= work->participants)
	{
		(void)sys_atomic_add_u32(&work->out_of_range, 1);
	}
}

// Each dispatch writes its tasks' slots, which only the dispatching thread reads once the dispatch has returned.
static void sum_task(void* ctx, size_t task, uint32_t worker)
{
	(void)worker;
	((uint64_t*)ctx)[task] = task + 1;
}

static void thread_start_join(dd_test* t)
{
	thread_probe probe = {0, 0};
	sys_thread thread;
	dd_error error;
	memset(&thread, 0, sizeof thread);
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_thread_start(&thread, probe_thread, &probe, &error)))
	{
		return;
	}
	sys_thread_join(&thread);
	DD_EXPECT_EQ_I64(t, 42, probe.value);
	DD_EXPECT(t, probe.id != sys_thread_id());
	DD_EXPECT(t, thread.native == 0);
	sys_thread_join(&thread);
}

static void thread_identity(dd_test* t)
{
	DD_EXPECT(t, sys_thread_id() == sys_thread_id());
	sys_thread_yield();
	sys_sleep_ms(1);
	DD_EXPECT(t, sys_thread_id() != 0);
}

static void thread_sleep(dd_test* t)
{
	const uint64_t start = sys_monotonic_ns();
	sys_sleep_ms(30);
	DD_EXPECT(t, sys_monotonic_ns() - start >= UINT64_C(25000000));
}

static void thread_mutex_exclusive(dd_test* t)
{
	sys_mutex mutex;
	uint64_t total = 0;
	counter_context contexts[4];
	sys_thread threads[4];
	dd_error error;
	memset(&mutex, 0, sizeof mutex);
	memset(threads, 0, sizeof threads);
	memset(&error, 0, sizeof error);
	for (size_t i = 0; i < 4; ++i)
	{
		contexts[i].mutex = &mutex;
		contexts[i].total = &total;
		contexts[i].iterations = 20000;
		DD_EXPECT_OK(t, sys_thread_start(&threads[i], counting_thread, &contexts[i], &error));
	}
	for (size_t i = 0; i < 4; ++i)
	{
		sys_thread_join(&threads[i]);
	}
	DD_EXPECT_EQ_U64(t, 80000, total);
}

static void thread_mutex_shared(dd_test* t)
{
	sys_mutex mutex;
	memset(&mutex, 0, sizeof mutex);
	sys_mutex_lock_shared(&mutex);
	sys_mutex_lock_shared(&mutex);
	DD_EXPECT(t, !sys_mutex_try_lock_exclusive(&mutex));
	sys_mutex_unlock_shared(&mutex);
	sys_mutex_unlock_shared(&mutex);
	if (DD_EXPECT(t, sys_mutex_try_lock_exclusive(&mutex)))
	{
		sys_mutex_unlock_exclusive(&mutex);
	}
}

static void thread_events(dd_test* t)
{
	sys_event automatic;
	sys_event manual;
	dd_error error;
	memset(&automatic, 0, sizeof automatic);
	memset(&manual, 0, sizeof manual);
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_event_init(&automatic, false, false, &error)) ||
	    !DD_EXPECT_OK(t, sys_event_init(&manual, true, false, &error)))
	{
		sys_event_destroy(&automatic);
		return;
	}
	DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_event_wait(&automatic, 0));
	sys_event_set(&automatic);
	DD_EXPECT_OK(t, sys_event_wait(&automatic, 0));
	DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_event_wait(&automatic, 0));
	sys_event_set(&manual);
	DD_EXPECT_OK(t, sys_event_wait(&manual, 0));
	DD_EXPECT_OK(t, sys_event_wait(&manual, 0));
	sys_event_reset(&manual);
	DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_event_wait(&manual, 0));
	sys_event_destroy(&automatic);
	sys_event_destroy(&manual);
	DD_EXPECT(t, automatic.native == 0 && manual.native == 0);
}

static void thread_event_timeout(dd_test* t)
{
	sys_event event;
	sys_thread setting;
	event_setter setter;
	uint64_t start;
	dd_error error;
	memset(&event, 0, sizeof event);
	memset(&setting, 0, sizeof setting);
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_event_init(&event, false, false, &error)))
	{
		return;
	}
	start = sys_monotonic_ns();
	DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_event_wait(&event, 50));
	DD_EXPECT(t, sys_monotonic_ns() - start >= UINT64_C(40000000));
	setter.event = &event;
	setter.delay_ms = 30;
	if (DD_EXPECT_OK(t, sys_thread_start(&setting, setting_thread, &setter, &error)))
	{
		DD_EXPECT_OK(t, sys_event_wait(&event, 5000));
		sys_thread_join(&setting);
	}
	sys_event_destroy(&event);
}

static void thread_event_wait_any(dd_test* t)
{
	sys_event first = {0};
	sys_event second = {0};
	sys_thread setting = {0};
	sys_event* events[2] = {&first, &second};
	const sys_event_list list = {events, 2};
	size_t index = 99;
	dd_error error = {0};
	if (!DD_EXPECT_OK(t, sys_event_init(&first, false, true, &error)))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_event_wait_any(list, 0, &index));
	DD_EXPECT_OK(t, sys_event_wait(&first, 0));
	if (!DD_EXPECT_OK(t, sys_event_init(&second, false, false, &error)))
	{
		sys_event_destroy(&first);
		return;
	}
	DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_event_wait_any(list, 0, &index));
	event_setter setter = {.event = &second, .delay_ms = 0};
	if (DD_EXPECT_OK(t, sys_thread_start(&setting, setting_thread, &setter, &error)))
	{
		DD_EXPECT_OK(t, sys_event_wait_any(list, 5000, &index));
		DD_EXPECT_EQ_U64(t, 1, index);
		DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_event_wait(&second, 0));
		sys_thread_join(&setting);
	}
	sys_event_destroy(&first);
	sys_event_destroy(&second);
}

static void thread_atomics(dd_test* t)
{
	uint32_t word = 5;
	uint32_t expected = 2;
	uintptr_t pointer_word = 0;
	uintptr_t pointer_expected = 4;
	DD_EXPECT_EQ_U64(t, 5, sys_atomic_add_u32(&word, 3));
	DD_EXPECT_EQ_U64(t, 8, sys_atomic_load_u32(&word));
	DD_EXPECT_EQ_U64(t, 8, sys_atomic_exchange_u32(&word, 1));
	DD_EXPECT(t, !sys_atomic_compare_exchange_u32(&word, &expected, 9));
	DD_EXPECT_EQ_U64(t, 1, expected);
	expected = 1;
	DD_EXPECT(t, sys_atomic_compare_exchange_u32(&word, &expected, 9));
	DD_EXPECT_EQ_U64(t, 9, sys_atomic_load_u32(&word));
	(void)sys_atomic_add_uptr(&pointer_word, 16);
	DD_EXPECT_EQ_U64(t, 16, sys_atomic_load_uptr(&pointer_word));
	sys_atomic_store_uptr(&pointer_word, 3);
	DD_EXPECT_EQ_U64(t, 3, sys_atomic_exchange_uptr(&pointer_word, 4));
	DD_EXPECT(t, sys_atomic_compare_exchange_uptr(&pointer_word, &pointer_expected, 5));
	sys_atomic_fence();
	sys_cpu_pause();
}

static void thread_atomic_counting(dd_test* t)
{
	uint32_t word = 0;
	atomic_context contexts[4];
	sys_thread threads[4];
	dd_error error;
	memset(threads, 0, sizeof threads);
	memset(&error, 0, sizeof error);
	for (size_t i = 0; i < 4; ++i)
	{
		contexts[i].word = &word;
		contexts[i].iterations = 50000;
		DD_EXPECT_OK(t, sys_thread_start(&threads[i], atomic_thread, &contexts[i], &error));
	}
	for (size_t i = 0; i < 4; ++i)
	{
		sys_thread_join(&threads[i]);
	}
	DD_EXPECT_EQ_U64(t, 200000, sys_atomic_load_u32(&word));
}

static void thread_pool_exactly_once(dd_test* t)
{
	enum
	{
		TASKS = 5000
	};
	static const uint32_t counts[] = {1, 2, 4, 8};
	uint32_t* runs = (uint32_t*)dd_alloc(t->alloc, TASKS * sizeof(uint32_t));
	if (!DD_EXPECT(t, runs != NULL))
	{
		return;
	}
	for (size_t c = 0; c < sizeof counts / sizeof counts[0]; ++c)
	{
		sys_pool pool;
		pool_context context;
		dd_error error;
		memset(&pool, 0, sizeof pool);
		memset(&error, 0, sizeof error);
		if (!DD_EXPECT_OK(t, sys_pool_start(&pool, counts[c], &error)))
		{
			continue;
		}
		DD_EXPECT_EQ_U64(t, counts[c], sys_pool_participants(&pool));
		context.runs = runs;
		context.out_of_range = 0;
		context.participants = counts[c];
		for (int dispatch = 0; dispatch < 200; ++dispatch)
		{
			size_t exactly_once = 0;
			memset(runs, 0, TASKS * sizeof(uint32_t));
			sys_pool_run(&pool, pool_task, &context, TASKS);
			// The dispatch has returned, so every task has run: none is still running and none ran twice.
			for (size_t i = 0; i < TASKS; ++i)
			{
				exactly_once += sys_atomic_load_u32(&runs[i]) == 1 ? 1 : 0;
			}
			if (!DD_EXPECT_EQ_U64(t, TASKS, exactly_once))
			{
				break;
			}
		}
		DD_EXPECT_EQ_U64(t, 0, sys_atomic_load_u32(&context.out_of_range));
		sys_pool_stop(&pool);
		DD_EXPECT_EQ_U64(t, 1, sys_pool_participants(&pool));
	}
	dd_free(t->alloc, runs, TASKS * sizeof(uint32_t));
}

static void thread_pool_complete(dd_test* t)
{
	enum
	{
		TASKS = 64
	};
	sys_pool pool;
	uint64_t slots[TASKS];
	uint64_t expected = 0;
	size_t mismatches = 0;
	dd_error error;
	memset(&pool, 0, sizeof pool);
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_pool_start(&pool, 4, &error)))
	{
		return;
	}
	for (size_t i = 0; i < TASKS; ++i)
	{
		expected += i + 1;
	}
	for (int dispatch = 0; dispatch < 2000; ++dispatch)
	{
		uint64_t sum = 0;
		memset(slots, 0, sizeof slots);
		sys_pool_run(&pool, sum_task, slots, TASKS);
		// Read only after the dispatch has returned: a write still in progress would show as a short sum.
		for (size_t i = 0; i < TASKS; ++i)
		{
			sum += slots[i];
		}
		mismatches += sum != expected ? 1 : 0;
	}
	DD_EXPECT_EQ_U64(t, 0, mismatches);
	sys_pool_stop(&pool);
}

static void thread_pool_stopped(dd_test* t)
{
	sys_pool pool;
	uint32_t runs[10];
	pool_context context;
	bool each_once = true;
	dd_error error;
	memset(&pool, 0, sizeof pool);
	memset(runs, 0, sizeof runs);
	memset(&error, 0, sizeof error);
	context.runs = runs;
	context.out_of_range = 0;
	context.participants = 1;
	sys_pool_run(&pool, pool_task, &context, 0);
	DD_EXPECT_EQ_U64(t, 0, runs[0]);
	sys_pool_run(&pool, pool_task, &context, 10);
	for (size_t i = 0; i < 10; ++i)
	{
		each_once = each_once && runs[i] == 1;
	}
	DD_EXPECT(t, each_once);
	DD_EXPECT_OK(t, sys_pool_start(&pool, 3, &error));
	DD_EXPECT_EQ_U64(t, 3, sys_pool_participants(&pool));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_pool_start(&pool, 0, &error));
	DD_EXPECT_STATUS(t, DD_LIMIT, sys_pool_start(&pool, SYS_POOL_MAX_PARTICIPANTS + 1, &error));
	DD_EXPECT_OK(t, sys_pool_start(&pool, 2, &error));
	DD_EXPECT_EQ_U64(t, 2, sys_pool_participants(&pool));
	sys_pool_stop(&pool);
}

static void thread_pool_dispatch(dd_test* t)
{
	enum
	{
		TASKS = 300
	};
	sys_pool pool;
	uint32_t runs[TASKS];
	pool_context context;
	dd_dispatch dispatch;
	size_t exactly_once = 0;
	dd_error error;
	memset(&pool, 0, sizeof pool);
	memset(runs, 0, sizeof runs);
	memset(&error, 0, sizeof error);
	// A stopped pool's dispatch runs on the caller, one at a time.
	dispatch = sys_pool_dispatch(&pool);
	DD_EXPECT_EQ_U64(t, 1, dispatch.width);
	context.runs = runs;
	context.out_of_range = 0;
	context.participants = 1;
	dd_dispatch_run(&dispatch, TASKS, pool_task, &context);
	for (size_t i = 0; i < TASKS; ++i)
	{
		exactly_once += runs[i] == 1 ? 1 : 0;
	}
	DD_EXPECT_EQ_U64(t, TASKS, exactly_once);
	if (!DD_EXPECT_OK(t, sys_pool_start(&pool, 4, &error)))
	{
		return;
	}
	dispatch = sys_pool_dispatch(&pool);
	DD_EXPECT_EQ_U64(t, 4, dispatch.width);
	memset(runs, 0, sizeof runs);
	context.participants = 4;
	dd_dispatch_run(&dispatch, TASKS, pool_task, &context);
	exactly_once = 0;
	for (size_t i = 0; i < TASKS; ++i)
	{
		exactly_once += sys_atomic_load_u32(&runs[i]) == 1 ? 1 : 0;
	}
	DD_EXPECT_EQ_U64(t, TASKS, exactly_once);
	DD_EXPECT_EQ_U64(t, 0, sys_atomic_load_u32(&context.out_of_range));
	sys_pool_stop(&pool);
}

typedef struct nested_context
{
	sys_pool* pool;
	uint32_t runs[8][8];
} nested_context;

static void nested_inner(void* ctx, size_t task, uint32_t worker)
{
	uint32_t* row = ctx;
	(void)worker;
	(void)sys_atomic_add_u32(&row[task], 1);
}

static void nested_outer(void* ctx, size_t task, uint32_t worker)
{
	nested_context* work = ctx;
	(void)worker;
	sys_pool_run(work->pool, nested_inner, work->runs[task], 8);
}

// A task that dispatches on the pool that runs it finds the workers taken and runs its own tasks, rather than wait for
// the dispatch it is part of.
static void thread_pool_nested(dd_test* t)
{
	static nested_context work;
	sys_pool pool;
	size_t exactly_once = 0;
	dd_error error;
	memset(&pool, 0, sizeof pool);
	memset(&work, 0, sizeof work);
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_pool_start(&pool, 4, &error)))
	{
		return;
	}
	work.pool = &pool;
	sys_pool_run(&pool, nested_outer, &work, 8);
	for (size_t i = 0; i < 8; ++i)
	{
		for (size_t k = 0; k < 8; ++k)
		{
			exactly_once += sys_atomic_load_u32(&work.runs[i][k]) == 1 ? 1 : 0;
		}
	}
	DD_EXPECT_EQ_U64(t, 64, exactly_once);
	sys_pool_stop(&pool);
}

static const dd_test_case thread_cases[] = {
	{"start_join", thread_start_join},
	{"identity", thread_identity},
	{"sleep", thread_sleep},
	{"mutex_exclusive", thread_mutex_exclusive},
	{"mutex_shared", thread_mutex_shared},
	{"events", thread_events},
	{"event_timeout", thread_event_timeout},
	{"event_wait_any", thread_event_wait_any},
	{"atomics", thread_atomics},
	{"atomic_counting", thread_atomic_counting},
	{"pool_exactly_once", thread_pool_exactly_once},
	{"pool_complete", thread_pool_complete},
	{"pool_stopped", thread_pool_stopped},
	{"pool_dispatch", thread_pool_dispatch},
	{"pool_nested", thread_pool_nested},
};

const dd_test_suite sys_thread_suite = {"thread", thread_cases, sizeof thread_cases / sizeof thread_cases[0]};

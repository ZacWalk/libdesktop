// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: POSIX locks and events. A sys_mutex is one word, with a writer-fair algorithm: writers queue, so a stream of
// readers cannot starve them. Where the algorithm waits, it waits on a condition variable chosen by the word's address
// from a fixed table, so no lock needs setup and no memory is allocated. An event is a flag under the same table; a
// wait over several events waits on one hub, which a set notifies while any such wait is counted.

#include "sys_posix.h"

#include "libdesktop/sys/sync.h"

#include <pthread.h>

// A mutex word's bits: bit 0, an exclusive holder; bit 1, a thread waiting; bits 2 to 15, writers queued for exclusive
// ownership; bits 16 up, the shared holders.
static const uintptr_t SYS_POSIX_WRITER = 1;
static const uintptr_t SYS_POSIX_WAITER = 2;
static const uintptr_t SYS_POSIX_WRITER_WAIT_STEP = 4;
static const uintptr_t SYS_POSIX_WRITER_WAIT_MASK = (uintptr_t)0x3FFF << 2;
static const uintptr_t SYS_POSIX_READER_STEP = (uintptr_t)1 << 16;
static const uintptr_t SYS_POSIX_READER_MASK = ~(((uintptr_t)1 << 16) - 1);

// An event's word, under its table entry's lock: live, so a zeroed event is still none; signalled; and manual reset.
static const uintptr_t SYS_POSIX_EVENT_LIVE = 4;
static const uintptr_t SYS_POSIX_EVENT_SIGNALLED = 1;
static const uintptr_t SYS_POSIX_EVENT_MANUAL = 2;

enum
{
	SYS_POSIX_BUCKETS = 64,
	SYS_POSIX_MAX_WAIT = 64
};

typedef struct sys_posix_bucket
{
	pthread_mutex_t mutex;
	pthread_cond_t cond;
} sys_posix_bucket;

static pthread_once_t g_ready = PTHREAD_ONCE_INIT;
static sys_posix_bucket g_buckets[SYS_POSIX_BUCKETS];
static pthread_mutex_t g_hub_mutex;
static pthread_cond_t g_hub_cond;
// Waits over several events in progress. A set notifies the hub only while one is counted.
static uint32_t g_any_waiters = 0;

static void sys_posix_initialise(void)
{
	for (size_t i = 0; i < SYS_POSIX_BUCKETS; ++i)
	{
		(void)pthread_mutex_init(&g_buckets[i].mutex, NULL);
		(void)pthread_cond_init(&g_buckets[i].cond, NULL);
	}
	(void)pthread_mutex_init(&g_hub_mutex, NULL);
	(void)pthread_cond_init(&g_hub_cond, NULL);
}

static void sys_posix_ready(void)
{
	(void)pthread_once(&g_ready, sys_posix_initialise);
}

static sys_posix_bucket* sys_posix_bucket_for(const void* address)
{
	return &g_buckets[((uintptr_t)address >> 4) % SYS_POSIX_BUCKETS];
}

// Waits while the word holds value. A writer changes the word first and wakes after, under the same lock, so a waiter
// that saw the old value is either already waiting or sees the new one.
static void sys_posix_wait_word(const uintptr_t* word, const uintptr_t value)
{
	sys_posix_ready();
	sys_posix_bucket* bucket = sys_posix_bucket_for(word);
	(void)pthread_mutex_lock(&bucket->mutex);
	while (sys_atomic_load_uptr(word) == value)
	{
		(void)pthread_cond_wait(&bucket->cond, &bucket->mutex);
	}
	(void)pthread_mutex_unlock(&bucket->mutex);
}

static void sys_posix_wake_word(const uintptr_t* word)
{
	sys_posix_ready();
	sys_posix_bucket* bucket = sys_posix_bucket_for(word);
	(void)pthread_mutex_lock(&bucket->mutex);
	(void)pthread_cond_broadcast(&bucket->cond);
	(void)pthread_mutex_unlock(&bucket->mutex);
}

// Clears the bits of mask in the word, and answers what the word held before.
static uintptr_t sys_posix_fetch_and(uintptr_t* word, const uintptr_t mask)
{
	uintptr_t previous = sys_atomic_load_uptr(word);
	while (!sys_atomic_compare_exchange_uptr(word, &previous, previous & mask))
	{
	}
	return previous;
}

// ---- Locks ---------------------------------------------------------------------------------------------------------

void sys_mutex_lock_exclusive(sys_mutex* mutex)
{
	uintptr_t* word = &mutex->word;
	uintptr_t current = sys_atomic_load_uptr(word);
	// Uncontended: no holder, no readers and no writers queued.
	if ((current & (SYS_POSIX_WRITER | SYS_POSIX_READER_MASK | SYS_POSIX_WRITER_WAIT_MASK)) == 0 &&
	    sys_atomic_compare_exchange_uptr(word, &current, current | SYS_POSIX_WRITER))
	{
		return;
	}

	// Queues as a writer, so that arriving readers yield until the queued writers have had the lock.
	current = sys_atomic_add_uptr(word, SYS_POSIX_WRITER_WAIT_STEP) + SYS_POSIX_WRITER_WAIT_STEP;
	for (;;)
	{
		if ((current & (SYS_POSIX_WRITER | SYS_POSIX_READER_MASK)) == 0)
		{
			const uintptr_t next = (current - SYS_POSIX_WRITER_WAIT_STEP) | SYS_POSIX_WRITER;
			if (sys_atomic_compare_exchange_uptr(word, &current, next))
			{
				return;
			}
			continue;
		}
		if ((current & SYS_POSIX_WAITER) == 0)
		{
			const uintptr_t next = current | SYS_POSIX_WAITER;
			if (!sys_atomic_compare_exchange_uptr(word, &current, next))
			{
				continue;
			}
			current = next;
		}
		sys_posix_wait_word(word, current);
		current = sys_atomic_load_uptr(word);
	}
}

bool sys_mutex_try_lock_exclusive(sys_mutex* mutex)
{
	uintptr_t* word = &mutex->word;
	uintptr_t current = sys_atomic_load_uptr(word);
	while ((current & (SYS_POSIX_WRITER | SYS_POSIX_READER_MASK)) == 0)
	{
		if (sys_atomic_compare_exchange_uptr(word, &current, current | SYS_POSIX_WRITER))
		{
			return true;
		}
	}
	return false;
}

void sys_mutex_unlock_exclusive(sys_mutex* mutex)
{
	const uintptr_t previous = sys_posix_fetch_and(&mutex->word, ~(SYS_POSIX_WRITER | SYS_POSIX_WAITER));
	if ((previous & SYS_POSIX_WAITER) != 0)
	{
		sys_posix_wake_word(&mutex->word);
	}
}

void sys_mutex_lock_shared(sys_mutex* mutex)
{
	uintptr_t* word = &mutex->word;
	uintptr_t current = sys_atomic_load_uptr(word);
	for (;;)
	{
		if ((current & (SYS_POSIX_WRITER | SYS_POSIX_WRITER_WAIT_MASK)) == 0)
		{
			if (sys_atomic_compare_exchange_uptr(word, &current, current + SYS_POSIX_READER_STEP))
			{
				return;
			}
			continue;
		}
		if ((current & SYS_POSIX_WAITER) == 0)
		{
			const uintptr_t next = current | SYS_POSIX_WAITER;
			if (!sys_atomic_compare_exchange_uptr(word, &current, next))
			{
				continue;
			}
			current = next;
		}
		sys_posix_wait_word(word, current);
		current = sys_atomic_load_uptr(word);
	}
}

void sys_mutex_unlock_shared(sys_mutex* mutex)
{
	uintptr_t* word = &mutex->word;
	const uintptr_t previous = sys_atomic_add_uptr(word, (uintptr_t)0 - SYS_POSIX_READER_STEP);
	if ((previous & SYS_POSIX_READER_MASK) == SYS_POSIX_READER_STEP && (previous & SYS_POSIX_WAITER) != 0)
	{
		(void)sys_posix_fetch_and(word, ~SYS_POSIX_WAITER);
		sys_posix_wake_word(word);
	}
}

// ---- Events --------------------------------------------------------------------------------------------------------

// The absolute time a wait of ms milliseconds ends, on the clock condition variables wait on.
static void sys_posix_deadline(const uint32_t ms, struct timespec* deadline)
{
	(void)clock_gettime(CLOCK_REALTIME, deadline);
	deadline->tv_sec += (time_t)(ms / 1000u);
	deadline->tv_nsec += (int64_t)(ms % 1000u) * INT64_C(1000000);
	if (deadline->tv_nsec >= INT64_C(1000000000))
	{
		deadline->tv_sec += 1;
		deadline->tv_nsec -= INT64_C(1000000000);
	}
}

static void sys_posix_hub_notify(void)
{
	if (sys_atomic_load_u32(&g_any_waiters) == 0)
	{
		return;
	}
	(void)pthread_mutex_lock(&g_hub_mutex);
	(void)pthread_cond_broadcast(&g_hub_cond);
	(void)pthread_mutex_unlock(&g_hub_mutex);
}

dd_status sys_event_init(sys_event* event, const bool manual_reset, const bool initial_state, dd_error* error)
{
	(void)error;
	sys_posix_ready();
	event->native = SYS_POSIX_EVENT_LIVE | (manual_reset ? SYS_POSIX_EVENT_MANUAL : (uintptr_t)0) |
	                (initial_state ? SYS_POSIX_EVENT_SIGNALLED : (uintptr_t)0);
	return DD_OK;
}

void sys_event_destroy(sys_event* event)
{
	event->native = 0;
}

void sys_event_set(sys_event* event)
{
	sys_posix_ready();
	sys_posix_bucket* bucket = sys_posix_bucket_for(event);
	(void)pthread_mutex_lock(&bucket->mutex);
	const bool live = event->native != 0;
	if (live)
	{
		event->native |= SYS_POSIX_EVENT_SIGNALLED;
		(void)pthread_cond_broadcast(&bucket->cond);
	}
	(void)pthread_mutex_unlock(&bucket->mutex);
	if (live)
	{
		sys_posix_hub_notify();
	}
}

void sys_event_reset(sys_event* event)
{
	sys_posix_ready();
	sys_posix_bucket* bucket = sys_posix_bucket_for(event);
	(void)pthread_mutex_lock(&bucket->mutex);
	event->native &= ~SYS_POSIX_EVENT_SIGNALLED;
	(void)pthread_mutex_unlock(&bucket->mutex);
}

dd_status sys_event_wait(sys_event* event, const uint32_t timeout_ms)
{
	sys_posix_ready();
	const bool infinite = timeout_ms == SYS_WAIT_INFINITE;
	struct timespec deadline;
	if (!infinite)
	{
		sys_posix_deadline(timeout_ms, &deadline);
	}

	sys_posix_bucket* bucket = sys_posix_bucket_for(event);
	(void)pthread_mutex_lock(&bucket->mutex);
	if (event->native == 0)
	{
		(void)pthread_mutex_unlock(&bucket->mutex);
		return DD_INVALID_ARGUMENT;
	}
	dd_status result = DD_OK;
	while ((event->native & SYS_POSIX_EVENT_SIGNALLED) == 0)
	{
		if (infinite)
		{
			(void)pthread_cond_wait(&bucket->cond, &bucket->mutex);
			continue;
		}
		if (pthread_cond_timedwait(&bucket->cond, &bucket->mutex, &deadline) == ETIMEDOUT &&
		    (event->native & SYS_POSIX_EVENT_SIGNALLED) == 0)
		{
			result = DD_TIMEOUT;
			break;
		}
	}
	if (result == DD_OK && (event->native & SYS_POSIX_EVENT_MANUAL) == 0)
	{
		event->native &= ~SYS_POSIX_EVENT_SIGNALLED;
	}
	(void)pthread_mutex_unlock(&bucket->mutex);
	return result;
}

// Takes the event if it is set: an automatic one is reset by the take. Answers whether it was set.
static bool sys_posix_take(sys_event* event)
{
	sys_posix_bucket* bucket = sys_posix_bucket_for(event);
	(void)pthread_mutex_lock(&bucket->mutex);
	const bool set = (event->native & SYS_POSIX_EVENT_SIGNALLED) != 0;
	if (set && (event->native & SYS_POSIX_EVENT_MANUAL) == 0)
	{
		event->native &= ~SYS_POSIX_EVENT_SIGNALLED;
	}
	(void)pthread_mutex_unlock(&bucket->mutex);
	return set;
}

static bool sys_posix_take_first(const sys_event_list events, size_t* index)
{
	for (size_t i = 0; i < events.len; ++i)
	{
		if (sys_posix_take(events.p[i]))
		{
			*index = i;
			return true;
		}
	}
	return false;
}

static bool sys_posix_event_live(const sys_event* event)
{
	if (event == NULL)
	{
		return false;
	}
	sys_posix_bucket* bucket = sys_posix_bucket_for(event);
	(void)pthread_mutex_lock(&bucket->mutex);
	const bool live = event->native != 0;
	(void)pthread_mutex_unlock(&bucket->mutex);
	return live;
}

dd_status sys_event_wait_any(const sys_event_list events, const uint32_t timeout_ms, size_t* index)
{
	if (events.p == NULL || events.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (events.len > SYS_POSIX_MAX_WAIT)
	{
		return DD_LIMIT;
	}
	sys_posix_ready();
	for (size_t i = 0; i < events.len; ++i)
	{
		if (!sys_posix_event_live(events.p[i]))
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	const bool infinite = timeout_ms == SYS_WAIT_INFINITE;
	struct timespec deadline;
	if (!infinite)
	{
		sys_posix_deadline(timeout_ms, &deadline);
	}

	// A wait is counted before it looks, so a set that does not see it counted is one this look sees.
	(void)sys_atomic_add_u32(&g_any_waiters, 1);
	(void)pthread_mutex_lock(&g_hub_mutex);
	dd_status result = DD_OK;
	while (!sys_posix_take_first(events, index))
	{
		if (infinite)
		{
			(void)pthread_cond_wait(&g_hub_cond, &g_hub_mutex);
			continue;
		}
		if (pthread_cond_timedwait(&g_hub_cond, &g_hub_mutex, &deadline) == ETIMEDOUT)
		{
			result = sys_posix_take_first(events, index) ? DD_OK : DD_TIMEOUT;
			break;
		}
	}
	(void)pthread_mutex_unlock(&g_hub_mutex);
	(void)sys_atomic_add_u32(&g_any_waiters, 0xFFFFFFFFu);
	return result;
}

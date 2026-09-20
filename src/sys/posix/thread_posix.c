// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: POSIX threads - starting one that runs a function with its context, joining it, naming the calling thread,
// and sleeping or yielding.

#include "sys_posix.h"

#include "seams.h"

#include "libdesktop/sys/thread.h"

#include <pthread.h>
#include <sched.h>

static void* sys_posix_thread_main(void* context)
{
	const sys_thread* thread = context;
	thread->fn(thread->ctx);
	return NULL;
}

dd_status sys_thread_start(sys_thread* thread, const sys_thread_fn fn, void* ctx, dd_error* error)
{
	if (fn == NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	// The thread reads its function and context from the struct the caller keeps until it is joined.
	thread->fn = fn;
	thread->ctx = ctx;
	pthread_t id;
	const int code = pthread_create(&id, NULL, sys_posix_thread_main, thread);
	if (code != 0)
	{
		thread->fn = NULL;
		thread->ctx = NULL;
		return sys_posix_fail(error, code);
	}
	thread->native = (uintptr_t)id;
	return DD_OK;
}

void sys_thread_join(sys_thread* thread)
{
	if (thread->native == 0)
	{
		return;
	}
	(void)pthread_join((pthread_t)thread->native, NULL);
	memset(thread, 0, sizeof *thread);
}

uint64_t sys_thread_id(void)
{
	return sys_posix_thread_id();
}

void sys_thread_set_name(const dd_string name)
{
	// The name is cut to the most the system keeps, at a character boundary.
	size_t keep = name.len < sys_posix_thread_name_limit() ? name.len : sys_posix_thread_name_limit();
	while (keep > 0 && keep < name.len && (name.p[keep] & 0xC0) == 0x80)
	{
		--keep;
	}

	char text[256];
	if (keep > 0)
	{
		memcpy(text, name.p, keep);
	}
	text[keep] = 0;
	sys_posix_thread_name_set(text);
}

void sys_thread_yield(void)
{
	(void)sched_yield();
}

void sys_sleep_ms(const uint32_t ms)
{
	struct timespec request;
	request.tv_sec = (time_t)(ms / 1000u);
	request.tv_nsec = (int64_t)(ms % 1000u) * INT64_C(1000000);
	struct timespec remaining;
	while (nanosleep(&request, &remaining) != 0 && errno == EINTR)
	{
		request = remaining;
	}
}

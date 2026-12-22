// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a loop of an application's own on a thread of its own (loop.h): its thread, the wake that ends one wait, and
// the stop that ends them all.

#include "app_internal.h"

static void loop_main(void* ctx)
{
	sys_loop* loop = (sys_loop*)ctx;
	sys_atomic_store_uptr(&loop->thread_id, (uintptr_t)sys_thread_id());
	loop->fn(loop, loop->ctx);
	sys_atomic_store_uptr(&loop->thread_id, 0);
}

dd_status sys_loop_start(sys_loop* loop, sys_loop_fn fn, void* ctx, dd_error* error)
{
	dd_status status;
	if (loop == NULL || fn == NULL || loop->started)
	{
		return DD_INVALID_ARGUMENT;
	}
	memset(loop, 0, sizeof *loop);
	loop->fn = fn;
	loop->ctx = ctx;
	status = sys_event_init(&loop->wake, false, false, error);
	if (status == DD_OK)
	{
		status = sys_event_init(&loop->stop, true, false, error);
	}
	if (status == DD_OK)
	{
		// Set started before spawning the thread so the loop thread observes started == true immediately.
		loop->started = true;
		status = sys_thread_start(&loop->thread, loop_main, loop, error);
		if (status != DD_OK)
		{
			loop->started = false;
		}
	}
	if (status != DD_OK)
	{
		sys_event_destroy(&loop->wake);
		sys_event_destroy(&loop->stop);
		return status;
	}
	return DD_OK;
}

bool sys_loop_stopping(sys_loop* loop)
{
	return loop->started && sys_event_wait(&loop->stop, 0) == DD_OK;
}

bool sys_loop_wait(sys_loop* loop, uint32_t timeout_ms)
{
	sys_event* events[2];
	sys_event_list list;
	size_t index = 0;
	if (!loop->started)
	{
		return false;
	}
	events[0] = &loop->wake;
	events[1] = &loop->stop;
	list.p = events;
	list.len = 2;
	return sys_event_wait_any(list, timeout_ms, &index) == DD_OK && index == 0;
}

void sys_loop_wake(sys_loop* loop)
{
	if (loop->started)
	{
		sys_event_set(&loop->wake);
	}
}

void sys_loop_request_stop(sys_loop* loop)
{
	if (loop->started)
	{
		sys_event_set(&loop->stop);
	}
}

void sys_loop_stop(sys_loop* loop)
{
	if (!loop->started)
	{
		return;
	}
	sys_loop_request_stop(loop);
	// Called by the loop itself, it cannot join its own thread: it returns, and its owner stops it from elsewhere.
	if (sys_atomic_load_uptr(&loop->thread_id) == sys_thread_id())
	{
		return;
	}
	sys_thread_join(&loop->thread);
	sys_event_destroy(&loop->wake);
	sys_event_destroy(&loop->stop);
	loop->started = false;
}

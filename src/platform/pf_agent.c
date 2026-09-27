// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the agent's transport. A thread reads the client's lines from the claimed standard input into one of two
// buffers, hands a whole line over by swapping them and wakes the loop, which gives the line to the session at the
// start of its next pass and lets the reader hand over the next: a line is never copied, never dropped, and the loop
// never waits for the client to write. Lines out are written under a lock by whichever thread has one, which waits
// while the client leaves a full pipe unread. The protocol is not here.

#include "pf_internal.h"

#include <string.h>

/* The lock lines out are written under: outside the run's state, which each run's end clears, so that a thread writing
   a line as the session stops never finds it cleared under it. */
static sys_mutex out_lock;

static bool stopping(void)
{
	return sys_atomic_load_u32(&pf.agent.stopping) != 0;
}

/* Hands the line in st->reading over to the loop, once the loop has taken the one before: the buffers change places.
   False where the session is stopping. */
static bool hand_over(pf_agent_state* st, size_t length, bool ended)
{
	for (;;)
	{
		if (stopping())
		{
			return false;
		}
		sys_mutex_lock_exclusive(&st->lock);
		if (!st->ready)
		{
			if (!ended)
			{
				uint8_t* swap = st->handed;
				st->handed = st->reading;
				st->reading = swap;
				st->handed_len = length;
			}
			st->ended = ended;
			st->ready = true;
			sys_mutex_unlock_exclusive(&st->lock);
			pf_native_wake();
			return true;
		}
		sys_mutex_unlock_exclusive(&st->lock);
		(void)sys_event_wait(&st->taken, 50);
	}
}

/* A line longer than the transport keeps is not read: the rest of it is skipped, and the client is told, as JSON-RPC
   tells of a request it cannot parse, so that its session goes on. */
static void refuse_long_line(void)
{
	static const char reply[] =
		"{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32700,\"message\":\"Parse error: "
		"the line is longer than the most the transport reads\"}}";
	(void)pf_agent_write(dd_string_make((const uint8_t*)reply, sizeof reply - 1));
	pf_note("agent", "a line longer than the most the transport reads was skipped");
}

static void reader_main(void* ctx)
{
	(void)ctx;
	pf_agent_state* st = &pf.agent;
	sys_thread_set_name(pf_str("agent input"));
	uint8_t chunk[8 * 1024];
	size_t length = 0;
	bool overflow = false; /* the line being read is too long: skipped to its end */
	for (;;)
	{
		size_t done = 0;
		const dd_status status = sys_pipe_read(&st->in, dd_slice_u8_make(chunk, sizeof chunk), &done, NULL);
		if (status != DD_OK || done == 0 || stopping())
		{
			break;
		}
		for (size_t i = 0; i < done; ++i)
		{
			const uint8_t c = chunk[i];
			if (c != (uint8_t)'\n')
			{
				if (overflow)
				{
					continue;
				}
				if (length < PF_AGENT_LINE_MAX)
				{
					st->reading[length++] = c;
				}
				else
				{
					overflow = true;
				}
				continue;
			}
			if (overflow)
			{
				refuse_long_line();
				overflow = false;
				length = 0;
				continue;
			}
			if (length != 0 && st->reading[length - 1] == (uint8_t)'\r')
			{
				--length;
			}
			if (length != 0 && !hand_over(st, length, false))
			{
				return;
			}
			length = 0;
		}
	}
	/* The client closed its end: the session is over. */
	(void)hand_over(st, 0, true);
}

static void state_free(pf_agent_state* st)
{
	dd_free(pf_alloc(), st->reading, PF_AGENT_LINE_MAX);
	dd_free(pf_alloc(), st->handed, PF_AGENT_LINE_MAX);
	sys_event_destroy(&st->taken);
	memset(st, 0, sizeof *st);
}

dd_status pf_agent_start(const pf_agent* agent)
{
	if (!pf_is_running())
	{
		return DD_NOT_FOUND;
	}
	LD_CHECK(agent != NULL && agent->line != NULL && agent->ended != NULL);
	pf_agent_state* st = &pf.agent;
	if (st->active)
	{
		return DD_EXISTS;
	}
	memset(st, 0, sizeof *st);
	st->reading = (uint8_t*)dd_alloc(pf_alloc(), PF_AGENT_LINE_MAX);
	st->handed = (uint8_t*)dd_alloc(pf_alloc(), PF_AGENT_LINE_MAX);
	if (st->reading == NULL || st->handed == NULL)
	{
		state_free(st);
		return DD_NO_MEMORY;
	}
	if (sys_event_init(&st->taken, false, false, NULL) != DD_OK)
	{
		state_free(st);
		return DD_IO;
	}
	dd_status status = pf_native_stdio_claim(&st->in, &st->out);
	if (status != DD_OK)
	{
		state_free(st);
		return status;
	}
	st->agent = *agent;
	if (sys_thread_start(&st->reader, reader_main, NULL, NULL) != DD_OK)
	{
		pf_native_stdio_release();
		sys_file_close(&st->in);
		sys_file_close(&st->out);
		state_free(st);
		return DD_IO;
	}
	st->reader_started = true;
	st->active = true;
	return DD_OK;
}

dd_status pf_agent_start_output(void)
{
	if (!pf_is_running())
	{
		return DD_NOT_FOUND;
	}
	pf_agent_state* st = &pf.agent;
	if (st->active)
	{
		return DD_EXISTS;
	}
	memset(st, 0, sizeof *st);
	const dd_status status = pf_native_stdio_claim(NULL, &st->out);
	if (status != DD_OK)
	{
		memset(st, 0, sizeof *st);
		return status;
	}
	st->output_only = true;
	st->active = true;
	return DD_OK;
}

dd_status pf_agent_write(dd_string line)
{
	pf_agent_state* st = &pf.agent;
	if (!st->active || stopping())
	{
		return DD_NOT_FOUND;
	}
	/* The line and its end go out under one lock, so two threads' lines never mix. */
	static const uint8_t newline = '\n';
	sys_mutex_lock_exclusive(&out_lock);
	if (!st->active || stopping())
	{
		sys_mutex_unlock_exclusive(&out_lock);
		return DD_NOT_FOUND;
	}
	size_t done = 0;
	dd_status status = line.len == 0 ? DD_OK : sys_pipe_write(&st->out, dd_string_bytes(line), &done, NULL);
	if (status == DD_OK)
	{
		status = sys_pipe_write(&st->out, dd_view_u8_make(&newline, 1), &done, NULL);
	}
	sys_mutex_unlock_exclusive(&out_lock);
	return status == DD_OK ? DD_OK : DD_IO;
}

void pf_agent_stop(void)
{
	pf_agent_state* st = &pf.agent;
	if (!st->active)
	{
		return;
	}
	sys_atomic_store_u32(&st->stopping, 1);
	if (!st->output_only)
	{
		sys_event_set(&st->taken);
	}
	/* The release wakes a read blocked on the input, so the thread ends. */
	pf_native_stdio_release();
	if (st->reader_started)
	{
		sys_thread_join(&st->reader);
	}
	if (!st->output_only)
	{
		sys_file_close(&st->in);
	}
	sys_mutex_lock_exclusive(&out_lock);
	st->active = false;
	sys_file_close(&st->out);
	sys_mutex_unlock_exclusive(&out_lock);
	if (st->output_only)
	{
		memset(st, 0, sizeof *st);
		return;
	}
	state_free(st);
}

bool pf_agent_active(void)
{
	return pf.agent.active && !stopping();
}

void pf_agent_note(dd_string text)
{
	/* A process with no standard error has no one to tell: the note is dropped. */
	static const uint8_t newline = '\n';
	if (text.len != 0)
	{
		(void)sys_stream_write(SYS_STREAM_ERR, dd_string_bytes(text), NULL);
	}
	(void)sys_stream_write(SYS_STREAM_ERR, dd_view_u8_make(&newline, 1), NULL);
}

bool pf_agent_pending(void)
{
	pf_agent_state* st = &pf.agent;
	if (!st->active || st->output_only)
	{
		return false;
	}
	sys_mutex_lock_exclusive(&st->lock);
	const bool ready = st->ready;
	sys_mutex_unlock_exclusive(&st->lock);
	return ready;
}

void pf_agent_deliver(void)
{
	pf_agent_state* st = &pf.agent;
	if (!st->active || st->output_only || stopping())
	{
		return;
	}
	sys_mutex_lock_exclusive(&st->lock);
	const bool ready = st->ready;
	const bool ended = st->ended;
	const dd_string line = dd_string_make(st->handed, st->handed_len);
	sys_mutex_unlock_exclusive(&st->lock);
	if (!ready)
	{
		return;
	}
	/* The reader does not touch the line handed over until it is let go: the session reads it without the lock. */
	pf_busy_enter();
	if (ended)
	{
		st->agent.ended(st->agent.ctx);
	}
	else
	{
		st->agent.line(st->agent.ctx, line);
	}
	pf_busy_leave();
	if (!st->active)
	{
		return;
	}
	sys_mutex_lock_exclusive(&st->lock);
	st->ready = false;
	sys_mutex_unlock_exclusive(&st->lock);
	if (!ended)
	{
		sys_event_set(&st->taken);
	}
}

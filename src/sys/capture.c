// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys_process_capture, a child run to its end with its output captured. The child is started by the backend; its
// two output streams are read by asynchronous reads on the calling thread into the caller's scratch, so that a child
// writing a lot to one stream cannot block the other, and its input is written by a thread of this file, which closes it
// when it is written, so that a child that reads its input as it writes cannot block the reads. Once the reads are done
// the writer is stopped and woken (sys_pipe_feed), so input nobody reads - a descendant that inherited it and never reads
// - cannot hold the capture past its end or its timeout. Everything the streams produce is packed into one block when the
// child has ended and the streams are done.

#include "sys_internal.h"

#include <stddef.h>
#include <string.h>

enum
{
	// The bytes one read takes at a time.
	SYS_CAPTURE_READ_BYTES = 64 * 1024,
	// Once the program has ended, what its streams hold is read, up to this many bytes more. A descendant that keeps
	// writing past it is not waited for.
	SYS_CAPTURE_AFTER_EXIT_BYTES = 1024 * 1024
};

// One output stream: its read and the read's buffer, and what it has given so far, in scratch.
typedef struct sys_capture_stream
{
	sys_read read;
	dd_slice_u8 buffer;
	uint8_t* data;
	size_t len;
	size_t cap;
	bool open;
} sys_capture_stream;

// The input the child reads, written by its thread and then closed so the child sees its end. The pipe is closed by the
// writer when it returns, or by the capture once the writer has been joined, never while a write may be using it.
typedef struct sys_capture_input
{
	sys_file* pipe;
	dd_view_u8 bytes;
	sys_thread thread;
	bool started;
	uint32_t stop;
	uint32_t returned;
} sys_capture_input;

static void sys_capture_write_main(void* ctx)
{
	sys_capture_input* input = (sys_capture_input*)ctx;
	// A child that ends before it has read all its input closes the pipe, and the write fails: what it read is its own.
	sys_pipe_feed(input->pipe, input->bytes, &input->stop);
	sys_file_close(input->pipe);
	sys_atomic_store_u32(&input->returned, 1);
}

// Stops the writer, waking a write that nobody is reading until the writer has returned, and closes the input.
static void sys_capture_end_input(sys_capture_input* input)
{
	if (input->started)
	{
		sys_atomic_store_u32(&input->stop, 1);
		while (sys_atomic_load_u32(&input->returned) == 0)
		{
			sys_pipe_feed_wake(&input->thread);
			sys_sleep_ms(1);
		}
		sys_thread_join(&input->thread);
		input->started = false;
	}
	sys_file_close(input->pipe);
}

// Takes the bytes a finished read gave into the stream's data, doubling it in scratch as it fills. A read that gave none
// has ended the pipe. Once the program has ended, the bytes count against SYS_CAPTURE_AFTER_EXIT_BYTES.
static dd_status sys_capture_take(dd_arena* scratch, sys_capture_stream* s, bool ended, size_t* after_exit)
{
	size_t need;
	if (s->read.done == 0)
	{
		s->open = false;
		return DD_OK;
	}
	if (ended)
	{
		*after_exit += s->read.done;
	}
	if (!dd_add_size(s->len, s->read.done, &need))
	{
		return DD_TOO_LARGE;
	}
	if (need > s->cap)
	{
		size_t cap = s->cap != 0 ? s->cap : (size_t)SYS_CAPTURE_READ_BYTES;
		uint8_t* grown;
		while (cap < need)
		{
			if (!dd_mul_size(cap, 2, &cap))
			{
				return DD_TOO_LARGE;
			}
		}
		grown = (uint8_t*)dd_arena_grow(scratch, s->data, s->cap, cap, 8);
		if (grown == NULL)
		{
			return DD_NO_MEMORY;
		}
		s->data = grown;
		s->cap = cap;
	}
	memcpy(s->data + s->len, s->buffer.p, s->read.done);
	s->len = need;
	return DD_OK;
}

// The milliseconds left before deadline, at least one so a wait does not spin; SYS_WAIT_INFINITE when there is none.
static uint32_t sys_capture_remaining_ms(uint64_t deadline, bool infinite)
{
	uint64_t now;
	uint64_t ms;
	if (infinite)
	{
		return SYS_WAIT_INFINITE;
	}
	now = sys_monotonic_ns();
	if (now >= deadline)
	{
		return 1;
	}
	ms = (deadline - now + 999999u) / 1000000u;
	return ms > UINT32_MAX - 1 ? UINT32_MAX - 1 : (uint32_t)ms;
}

// Reads both streams until they have ended, or the program has ended and what they held is taken, or the deadline has
// passed (*timed_out). The program's end is recorded in process as sys_process_wait records it.
static dd_status sys_capture_read(sys_process* process, sys_capture_stream* streams, uint32_t timeout_ms,
                                  dd_arena* scratch, bool* timed_out, dd_error* error)
{
	const bool infinite = timeout_ms == SYS_WAIT_INFINITE;
	const uint64_t deadline = infinite ? 0 : sys_monotonic_ns() + (uint64_t)timeout_ms * 1000000u;
	bool ended = false;
	size_t after_exit = 0;
	dd_status status;
	*timed_out = false;
	for (;;)
	{
		sys_read* pending[2];
		size_t which[2];
		size_t count = 0;
		size_t index = 0;
		bool took = false;
		// Whether the program has ended is looked at on every pass, so output that keeps coming cannot hide its end.
		if (!ended)
		{
			uint32_t code = 0;
			status = sys_process_wait(process, 0, &code, error);
			if (status == DD_OK)
			{
				ended = true;
			}
			else if (status != DD_TIMEOUT)
			{
				return status;
			}
		}
		// The deadline holds however much output arrives, so a program that never stops writing is still ended on time.
		if (!ended && !infinite && sys_monotonic_ns() >= deadline)
		{
			*timed_out = true;
			return DD_OK;
		}
		if (ended && after_exit >= SYS_CAPTURE_AFTER_EXIT_BYTES)
		{
			return DD_OK;
		}
		for (size_t i = 0; i < 2; ++i)
		{
			if (!streams[i].open)
			{
				continue;
			}
			if (!streams[i].read.pending)
			{
				status = sys_read_start(&streams[i].read, error);
				if (status != DD_OK)
				{
					return status;
				}
				if (!streams[i].read.pending)
				{
					// The read completed at once, so the streams are read again before any wait: this one may hold more.
					status = sys_capture_take(scratch, &streams[i], ended, &after_exit);
					if (status != DD_OK)
					{
						return dd_fail(error, status, dd_string_cstr("the capture's scratch was refused"));
					}
					took = true;
					continue;
				}
			}
			pending[count] = &streams[i].read;
			which[count] = i;
			++count;
		}
		if (took)
		{
			continue;
		}
		if (count == 0)
		{
			uint32_t code = 0;
			if (ended)
			{
				return DD_OK;
			}
			// Both pipes have ended but the program has not: wait for it alone.
			status = sys_process_wait(process, sys_capture_remaining_ms(deadline, infinite), &code, error);
			if (status == DD_TIMEOUT)
			{
				*timed_out = true;
				return DD_OK;
			}
			if (status != DD_OK)
			{
				return status;
			}
			ended = true;
			continue;
		}
		{
			sys_read_list list;
			list.p = pending;
			list.len = count;
			status = sys_read_wait(list, ended ? NULL : process,
			                       ended ? 0 : sys_capture_remaining_ms(deadline, infinite), &index, error);
		}
		if (status == DD_TIMEOUT)
		{
			if (ended)
			{
				// What the pipes held when the program ended is taken; a read still waiting has no more to give.
				for (size_t k = 0; k < count; ++k)
				{
					(void)sys_read_cancel(pending[k], NULL);
					status = sys_capture_take(scratch, &streams[which[k]], ended, &after_exit);
					if (status != DD_OK)
					{
						return dd_fail(error, status, dd_string_cstr("the capture's scratch was refused"));
					}
					streams[which[k]].open = false;
				}
			}
			continue;
		}
		if (status != DD_OK)
		{
			return status;
		}
		if (index == count)
		{
			ended = true;
			continue;
		}
		status = sys_read_finish(&streams[which[index]].read, error);
		if (status == DD_TIMEOUT)
		{
			continue;
		}
		if (status != DD_OK)
		{
			return status;
		}
		status = sys_capture_take(scratch, &streams[which[index]], ended, &after_exit);
		if (status != DD_OK)
		{
			return dd_fail(error, status, dd_string_cstr("the capture's scratch was refused"));
		}
	}
}

// Captures the started process's output, feeding it input, and packs what it wrote. The process is ended either way.
static dd_status sys_capture_run(sys_process* process, dd_view_u8 input, uint32_t timeout_ms, dd_arena* scratch,
                                 dd_pack* pack, const dd_block** out, dd_error* error)
{
	sys_capture_stream streams[2];
	sys_capture_input feed;
	bool timed_out = false;
	dd_status status = DD_OK;
	memset(streams, 0, sizeof streams);
	memset(&feed, 0, sizeof feed);
	streams[0].buffer = dd_arena_bytes(scratch, SYS_CAPTURE_READ_BYTES);
	streams[1].buffer = dd_arena_bytes(scratch, SYS_CAPTURE_READ_BYTES);
	streams[0].open = true;
	streams[1].open = true;
	if (streams[0].buffer.p == NULL || streams[1].buffer.p == NULL)
	{
		status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("the capture's scratch was refused"));
	}
	if (status == DD_OK)
	{
		status = sys_read_init(&streams[0].read, &process->out, streams[0].buffer, error);
	}
	if (status == DD_OK)
	{
		status = sys_read_init(&streams[1].read, &process->err, streams[1].buffer, error);
	}
	feed.pipe = &process->in;
	if (status == DD_OK && input.len != 0)
	{
		feed.bytes = input;
		status = sys_thread_start(&feed.thread, sys_capture_write_main, &feed, error);
		feed.started = status == DD_OK;
	}
	if (status == DD_OK && input.len == 0)
	{
		sys_file_close(feed.pipe);
	}
	if (status == DD_OK)
	{
		status = sys_capture_read(process, streams, timeout_ms, scratch, &timed_out, error);
	}
	if (timed_out)
	{
		status = dd_fail(error, DD_TIMEOUT, dd_string_cstr("the program ran past its timeout and was ended"));
	}
	if (status != DD_OK && !process->finished)
	{
		uint32_t code = 0;
		// The child is ended rather than left to hold the streams open; its output is then dropped.
		(void)sys_process_kill(process, NULL);
		(void)sys_process_wait(process, SYS_WAIT_INFINITE, &code, NULL);
	}
	sys_capture_end_input(&feed);
	sys_read_destroy(&streams[0].read);
	sys_read_destroy(&streams[1].read);
	if (status == DD_OK)
	{
		status = sys_pack_capture(process->exit_code, dd_view_u8_make(streams[0].data, streams[0].len),
		                          dd_view_u8_make(streams[1].data, streams[1].len), pack, out, error);
	}
	return status;
}

dd_status sys_process_capture(sys_process_options options, dd_view_u8 input, uint32_t timeout_ms, dd_arena* scratch,
                              dd_pack* pack, const dd_block** out, dd_error* error)
{
	sys_process process;
	dd_arena_mark mark;
	dd_status status;
	if (scratch == NULL)
	{
		return sys_no_scratch(error);
	}
	options.in = SYS_STDIO_PIPE;
	options.out = SYS_STDIO_PIPE;
	options.err = SYS_STDIO_PIPE;
	options.async_output = true;
	memset(&process, 0, sizeof process);
	mark = dd_arena_save(scratch);
	status = sys_process_spawn(options, scratch, &process, error);
	if (status == DD_OK)
	{
		status = sys_capture_run(&process, input, timeout_ms, scratch, pack, out, error);
		sys_process_close(&process);
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a child process whose lines are handed to the caller as they arrive (program.h). Its two output streams are read
// by asynchronous reads on the calling thread, each split into lines by its own splitter, and the program's exit code is
// reported once it has ended. Nothing here waits on one stream while the other fills.

#include "app_internal.h"

enum
{
	SYS_LINES_READ_BYTES = 4096,
	// Once the program has ended, what its streams hold is read, up to this many bytes. A descendant that keeps writing
	// past it is not waited for. A pipe holds no more than this at the program's exit unless the system's pipe limit is
	// raised past it.
	SYS_LINES_AFTER_EXIT_BYTES = 1024 * 1024
};

typedef struct sys_child_stream
{
	sys_child_line_fn fn;
	void* ctx;
	sys_stream stream;
	sys_read read;
	sys_line_splitter splitter;
	bool open;
	uint8_t buffer[SYS_LINES_READ_BYTES];
} sys_child_stream;

static void child_line(void* ctx, dd_view_u8 line)
{
	sys_child_stream* s = (sys_child_stream*)ctx;
	s->fn(s->ctx, s->stream, line);
}

// Takes the bytes a finished read gave. A read that gave none has ended the pipe, and its last line is handed on.
static void child_take(sys_child_stream* s)
{
	if (s->read.done == 0)
	{
		s->open = false;
		sys_line_flush(&s->splitter, child_line, s);
		return;
	}
	sys_line_feed(&s->splitter, (dd_view_u8){s->buffer, s->read.done}, child_line, s);
}

// Takes a finished read's bytes. Once the program has ended they count against SYS_LINES_AFTER_EXIT_BYTES.
static void child_take_counted(sys_child_stream* s, bool ended, size_t* after_exit)
{
	if (ended)
	{
		*after_exit += s->read.done;
	}
	child_take(s);
}

// The milliseconds left before deadline, at least one so a wait does not spin; SYS_WAIT_INFINITE when there is no deadline.
static uint32_t child_remaining_ms(uint64_t deadline, bool infinite)
{
	if (infinite)
	{
		return SYS_WAIT_INFINITE;
	}
	const uint64_t now = sys_monotonic_ns();
	if (now >= deadline)
	{
		return 1;
	}
	const uint64_t ms = (deadline - now + 999999u) / 1000000u;
	return ms > UINT32_MAX - 1 ? UINT32_MAX - 1 : (uint32_t)ms;
}

dd_status sys_process_run_lines(sys_process_options options, dd_slice_u8 line_storage, sys_child_line_fn fn, void* ctx,
                                uint32_t timeout_ms, dd_arena* scratch, uint32_t* exit_code, size_t* discarded,
                                dd_error* error)
{
	dd_error se;
	if (fn == NULL || exit_code == NULL || line_storage.len < 2 || scratch == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	sys_child_stream streams[2];
	memset(streams, 0, sizeof streams);
	const sys_stream kinds[2] = {SYS_STREAM_OUT, SYS_STREAM_ERR};
	const size_t half = line_storage.len / 2;
	for (size_t i = 0; i < 2; ++i)
	{
		streams[i].fn = fn;
		streams[i].ctx = ctx;
		streams[i].stream = kinds[i];
		streams[i].open = true;
		const size_t at = i * half;
		sys_line_splitter_init(&streams[i].splitter,
		                       (dd_slice_u8){line_storage.p + at, i == 0 ? half : line_storage.len - at});
	}

	options.in = SYS_STDIO_NULL;
	options.out = SYS_STDIO_PIPE;
	options.err = SYS_STDIO_PIPE;
	options.async_output = true;

	sys_process process;
	memset(&process, 0, sizeof process);
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_status status = sys_process_spawn(options, scratch, &process, error);
	dd_arena_restore(scratch, mark);
	if (status != DD_OK)
	{
		return status;
	}

	dd_status result = DD_OK;
	status = sys_read_init(&streams[0].read, &process.out, dd_slice_of(streams[0].buffer, sizeof streams[0].buffer),
	                       error);
	if (status == DD_OK)
	{
		status = sys_read_init(&streams[1].read, &process.err, dd_slice_of(streams[1].buffer, sizeof streams[1].buffer),
		                       error);
	}
	if (status != DD_OK)
	{
		result = status;
	}

	const bool infinite = timeout_ms == SYS_WAIT_INFINITE;
	const uint64_t deadline = infinite ? 0 : sys_monotonic_ns() + (uint64_t)timeout_ms * 1000000u;
	bool ended = false;
	bool timed_out = false;
	size_t after_exit = 0;
	while (result == DD_OK)
	{
		// Whether the program has ended is looked at on every pass, so output that keeps coming cannot hide its end.
		if (!ended)
		{
			uint32_t code = 0;
			status = sys_process_wait(&process, 0, &code, error);
			if (status == DD_OK)
			{
				ended = true;
			}
			else if (status != DD_TIMEOUT)
			{
				result = status;
				break;
			}
		}
		// The deadline holds however much output arrives, so a program that never stops writing is still ended on time.
		if (!ended && !infinite && sys_monotonic_ns() >= deadline)
		{
			timed_out = true;
			break;
		}
		if (ended && after_exit >= SYS_LINES_AFTER_EXIT_BYTES)
		{
			break;
		}

		sys_read* pending[2];
		size_t which[2];
		size_t count = 0;
		bool took = false;
		for (size_t i = 0; i < 2 && result == DD_OK; ++i)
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
					result = status;
					break;
				}
				if (!streams[i].read.pending)
				{
					// The read completed at once. The streams are read again before any wait: this stream may hold more, and
					// a wait on the others alone would leave it unread while the program blocks writing to it.
					child_take_counted(&streams[i], ended, &after_exit);
					took = true;
					continue;
				}
			}
			pending[count] = &streams[i].read;
			which[count] = i;
			++count;
		}
		if (result != DD_OK)
		{
			break;
		}
		if (took)
		{
			continue;
		}

		if (count == 0)
		{
			if (ended)
			{
				break;
			}
			// Both pipes have ended but the program has not: wait for it alone.
			uint32_t code = 0;
			status = sys_process_wait(&process, child_remaining_ms(deadline, infinite), &code, error);
			if (status == DD_TIMEOUT)
			{
				timed_out = true;
				break;
			}
			if (status != DD_OK)
			{
				result = status;
				break;
			}
			ended = true;
			continue;
		}

		const uint32_t wait_ms = ended ? 0 : child_remaining_ms(deadline, infinite);
		size_t index = 0;
		const sys_read_list list = {pending, count};
		status = sys_read_wait(list, ended ? NULL : &process, wait_ms, &index, error);
		if (status == DD_TIMEOUT)
		{
			if (ended)
			{
				// What the pipes held when the program ended is taken; a read still waiting after that has no more to give.
				for (size_t k = 0; k < count; ++k)
				{
					(void)sys_read_cancel(pending[k], &se);
					child_take_counted(&streams[which[k]], ended, &after_exit);
				}
			}
			continue;
		}
		if (status != DD_OK)
		{
			result = status;
			break;
		}
		if (index == count)
		{
			ended = true;
			continue;
		}

		const size_t i = which[index];
		status = sys_read_finish(&streams[i].read, error);
		if (status == DD_TIMEOUT)
		{
			continue;
		}
		if (status != DD_OK)
		{
			result = status;
			break;
		}
		child_take_counted(&streams[i], ended, &after_exit);
	}

	// A stream still open when reading stopped at the limit after the program ended delivers the line it holds.
	if (result == DD_OK && !timed_out)
	{
		for (size_t i = 0; i < 2; ++i)
		{
			if (!streams[i].open)
			{
				continue;
			}
			streams[i].open = false;
			sys_line_flush(&streams[i].splitter, child_line, &streams[i]);
		}
	}

	if (timed_out)
	{
		// The program ran past its time: it is ended, and its exit is waited for so that nothing is left behind.
		(void)sys_process_kill(&process, &se);
		uint32_t code = 0;
		(void)sys_process_wait(&process, 10000, &code, &se);
		(void)dd_fail(error, DD_TIMEOUT, dd_string_cstr("the program ran past its timeout and was ended"));
		result = DD_TIMEOUT;
	}
	else if (result != DD_OK && !process.finished)
	{
		(void)sys_process_kill(&process, &se);
		uint32_t code = 0;
		(void)sys_process_wait(&process, 10000, &code, &se);
	}

	if (result == DD_OK)
	{
		*exit_code = process.exit_code;
	}
	if (discarded != NULL)
	{
		*discarded = streams[0].splitter.discarded + streams[1].splitter.discarded;
	}
	for (size_t i = 0; i < 2; ++i)
	{
		sys_read_destroy(&streams[i].read);
	}
	sys_process_close(&process);
	return result;
}

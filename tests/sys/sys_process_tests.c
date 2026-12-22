// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys's processes - spawning a child with its arguments, environment and folder, piping its streams, waiting for
// its exit and killing it, and capturing its output. The children are this test program, started in one of its modes
// (sys_tests_main.c).

#include "sys_process_tests.h"

#include <stdio.h>

sys_process_options proc_options(dd_test* t, proc_command* c, const char* const* words, size_t count)
{
	sys_process_options options;
	memset(&options, 0, sizeof options);
	c->argc = 0;
	if (count + 2 > sizeof c->argv / sizeof c->argv[0])
	{
		(void)dd_test_failed_at(t, __FILE__, __LINE__, "a child's command has too many words");
		return options;
	}
	c->argv[0] = st_self(t, dd_slice_u8_make(c->program, sizeof c->program));
	c->argv[1] = dd_string_cstr("--sys-child");
	for (size_t i = 0; i < count; ++i)
	{
		c->argv[2 + i] = dd_string_cstr(words[i]);
	}
	c->argc = count + 2;
	options.argv.p = c->argv;
	options.argv.len = c->argc;
	return options;
}

const dd_block* proc_capture(dd_test* t, sys_process_options options, dd_view_u8 input, uint32_t timeout_ms)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* result = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!DD_EXPECT_OK(t, sys_process_capture(options, input, timeout_ms, &scratch, &pack, &result, &error)))
	{
		result = NULL;
	}
	dd_arena_free(&scratch);
	return result;
}

dd_status proc_spawn(dd_test* t, sys_process_options options, sys_process* process, dd_error* error)
{
	dd_arena scratch;
	dd_status status;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	status = sys_process_spawn(options, &scratch, process, error);
	dd_arena_free(&scratch);
	return status;
}

// A pipe read to its end, into a buffer of the test's own.
static dd_view_u8 proc_read_pipe(dd_test* t, const sys_file* pipe, dd_slice_u8 buffer)
{
	size_t len = 0;
	for (;;)
	{
		size_t done = 0;
		dd_error error;
		memset(&error, 0, sizeof error);
		if (len == buffer.len ||
		    !DD_EXPECT_OK(t, sys_pipe_read(pipe, ld_slice_u8_sub(buffer, len, buffer.len - len), &done, &error)) ||
		    done == 0)
		{
			break;
		}
		len += done;
	}
	return dd_view_u8_make(buffer.p, len);
}

// One output stream read asynchronously: its read, the buffer each read fills, and the bytes gathered from the stream.
typedef struct proc_stream
{
	sys_read read;
	dd_slice_u8 buffer;
	dd_slice_u8 text;
	size_t len;
	bool ended;
} proc_stream;

static bool proc_stream_init(dd_test* t, proc_stream* s, const sys_file* pipe, size_t buffer_size, size_t text_cap)
{
	dd_error error;
	memset(s, 0, sizeof *s);
	memset(&error, 0, sizeof error);
	s->buffer = dd_slice_u8_make((uint8_t*)dd_alloc(t->alloc, buffer_size), buffer_size);
	s->text = dd_slice_u8_make((uint8_t*)dd_alloc(t->alloc, text_cap), text_cap);
	if (!DD_EXPECT(t, s->buffer.p != NULL && s->text.p != NULL))
	{
		return false;
	}
	return DD_EXPECT_OK(t, sys_read_init(&s->read, pipe, s->buffer, &error));
}

static void proc_stream_destroy(dd_test* t, proc_stream* s)
{
	sys_read_destroy(&s->read);
	dd_free(t->alloc, s->buffer.p, s->buffer.len);
	dd_free(t->alloc, s->text.p, s->text.len);
}

// Takes the bytes of each completed read and starts the next, until a read is pending or the stream has ended.
static void proc_stream_consume(dd_test* t, proc_stream* s)
{
	while (!s->ended && !s->read.pending)
	{
		dd_error error;
		memset(&error, 0, sizeof error);
		if (s->read.done == 0)
		{
			s->ended = true;
			return;
		}
		if (!DD_EXPECT(t, s->len + s->read.done <= s->text.len))
		{
			s->ended = true;
			return;
		}
		memcpy(s->text.p + s->len, s->buffer.p, s->read.done);
		s->len += s->read.done;
		if (!DD_EXPECT_OK(t, sys_read_start(&s->read, &error)))
		{
			s->ended = true;
			return;
		}
	}
}

static void proc_stream_begin(dd_test* t, proc_stream* s)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, sys_read_start(&s->read, &error)))
	{
		proc_stream_consume(t, s);
	}
	else
	{
		s->ended = true;
	}
}

// Drives the streams to their ends: waits on whichever read is pending, or on the process when one is given, until every
// stream has ended.
static void proc_drain(dd_test* t, proc_stream* const* streams, size_t count, sys_process* watched)
{
	sys_read* reads[2];
	sys_read_list list;
	if (!DD_EXPECT(t, count <= 2))
	{
		return;
	}
	for (size_t i = 0; i < count; ++i)
	{
		reads[i] = &streams[i]->read;
		proc_stream_begin(t, streams[i]);
	}
	list.p = reads;
	list.len = count;
	for (;;)
	{
		bool pending = false;
		size_t index = 0;
		dd_error error;
		memset(&error, 0, sizeof error);
		for (size_t i = 0; i < count; ++i)
		{
			pending = pending || (!streams[i]->ended && streams[i]->read.pending);
		}
		if (!pending || !DD_EXPECT_OK(t, sys_read_wait(list, watched, SYS_WAIT_INFINITE, &index, &error)))
		{
			return;
		}
		if (index == count)
		{
			continue;
		}
		if (!DD_EXPECT_OK(t, sys_read_finish(reads[index], &error)))
		{
			return;
		}
		proc_stream_consume(t, streams[index]);
	}
}

bool proc_file_exists(dd_string path)
{
	sys_file file;
	if (sys_file_open(path, st_open_read, &file, NULL) != DD_OK)
	{
		return false;
	}
	sys_file_close(&file);
	return true;
}

// Whether a grandchild outlives its root when the root is killed. The root starts the grandchild, which makes its marker
// a second later unless it has been killed.
static bool proc_survives_root_kill(dd_test* t, bool kill_tree)
{
	st_path sp;
	st_path mp;
	proc_command command;
	const dd_string started = st_path_in(t, &sp, kill_tree ? "tree-started.txt" : "plain-started.txt");
	const dd_string marker = st_path_in(t, &mp, kill_tree ? "tree-marker.txt" : "plain-marker.txt");
	const char* words[3];
	sys_process_options options;
	sys_process process;
	dd_error error;
	memset(&error, 0, sizeof error);
	words[0] = "tree";
	words[1] = (const char*)sp.text;
	words[2] = (const char*)mp.text;
	options = proc_options(t, &command, words, 3);
	options.kill_tree = kill_tree;
	if (started.len == 0 || marker.len == 0 || !DD_EXPECT_OK(t, proc_spawn(t, options, &process, &error)))
	{
		return kill_tree;
	}
	for (int waited = 0; waited < 1000 && !proc_file_exists(started); ++waited)
	{
		sys_sleep_ms(10);
	}
	DD_EXPECT(t, proc_file_exists(started));
	DD_EXPECT_OK(t, sys_process_kill(&process, &error));
	DD_EXPECT_OK(t, sys_process_wait(&process, SYS_WAIT_INFINITE, NULL, &error));
	sys_process_close(&process);
	// A grandchild still running has made its marker by now.
	sys_sleep_ms(2000);
	return proc_file_exists(marker);
}

static void process_exit_code(dd_test* t)
{
	static const char* const words[] = {"exit"};
	proc_command command;
	sys_process process;
	uint32_t code = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, proc_spawn(t, proc_options(t, &command, words, 1), &process, &error)))
	{
		return;
	}
	DD_EXPECT(t, process.id != 0);
	DD_EXPECT(t, !process.finished);
	DD_EXPECT_OK(t, sys_process_wait(&process, SYS_WAIT_INFINITE, &code, &error));
	DD_EXPECT_EQ_U64(t, 3, code);
	sys_process_close(&process);
	DD_EXPECT(t, process.handle == 0 && process.id == 0);
}

static void process_capture(dd_test* t)
{
	static const char* const words[] = {"echo"};
	proc_command command;
	const dd_block* result = proc_capture(t, proc_options(t, &command, words, 1), st_bytes("hello"), SYS_WAIT_INFINITE);
	if (result == NULL)
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 7, sys_capture_exit_code(result));
	DD_EXPECT(t, st_eq(sys_capture_out(result), "hello"));
	DD_EXPECT(t, st_eq(sys_capture_err(result), "err"));
	dd_block_free(result, t->alloc);
}

static void process_capture_large(dd_test* t)
{
	static const char* const words[] = {"big"};
	proc_command command;
	const dd_block* result = proc_capture(t, proc_options(t, &command, words, 1), dd_view_u8_make(NULL, 0),
	                                      SYS_WAIT_INFINITE);
	if (result == NULL)
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 1u << 20, sys_capture_out(result).len);
	DD_EXPECT_EQ_U64(t, 1u << 20, sys_capture_err(result).len);
	DD_EXPECT_EQ_U64(t, 0, sys_capture_exit_code(result));
	dd_block_free(result, t->alloc);
}

static void process_capture_timeout(dd_test* t)
{
	static const char* const words[] = {"sleep"};
	proc_command command;
	const uint64_t start = sys_monotonic_ns();
	const dd_block* result = NULL;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_TIMEOUT,
	                 sys_process_capture(proc_options(t, &command, words, 1), dd_view_u8_make(NULL, 0), 300, &scratch,
	                                     &pack, &result, &error));
	dd_arena_free(&scratch);
	DD_EXPECT(t, result == NULL);
	DD_EXPECT(t, sys_monotonic_ns() - start < UINT64_C(20000000000));
}

// Input nobody reads - the child ended and its grandchild holds the input open - does not hold the capture: it ends with
// the child, long before the grandchild lets the input go.
static void process_capture_unread_input(dd_test* t)
{
	static const char* const words[] = {"hold"};
	const size_t size = 8u << 20;
	uint8_t* input = (uint8_t*)dd_alloc(t->alloc, size);
	proc_command command;
	uint64_t start;
	const dd_block* result;
	if (!DD_EXPECT(t, input != NULL))
	{
		return;
	}
	memset(input, 'i', size);
	start = sys_monotonic_ns();
	result = proc_capture(t, proc_options(t, &command, words, 1), dd_view_u8_make(input, size), 20000);
	DD_EXPECT(t, sys_monotonic_ns() - start < UINT64_C(4000000000));
	if (result != NULL)
	{
		DD_EXPECT_EQ_U64(t, 0, sys_capture_exit_code(result));
		dd_block_free(result, t->alloc);
	}
	dd_free(t->alloc, input, size);
}

static void process_pipes(dd_test* t)
{
	static const char* const words[] = {"echo"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 1);
	sys_process process;
	uint8_t buffer[64];
	size_t done = 0;
	uint32_t code = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	options.in = SYS_STDIO_PIPE;
	options.out = SYS_STDIO_PIPE;
	options.err = SYS_STDIO_PIPE;
	if (!DD_EXPECT_OK(t, proc_spawn(t, options, &process, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_pipe_write(&process.in, st_bytes("ping"), &done, &error));
	DD_EXPECT_EQ_U64(t, 4, done);
	sys_file_close(&process.in);
	DD_EXPECT(t, st_eq(proc_read_pipe(t, &process.out, dd_slice_u8_make(buffer, sizeof buffer)), "ping"));
	DD_EXPECT(t, st_eq(proc_read_pipe(t, &process.err, dd_slice_u8_make(buffer, sizeof buffer)), "err"));
	DD_EXPECT_OK(t, sys_process_wait(&process, SYS_WAIT_INFINITE, &code, &error));
	DD_EXPECT_EQ_U64(t, 7, code);
	sys_process_close(&process);
}

static void process_argument_quoting(dd_test* t)
{
	static const char* const words[] = {"args", "a b", "q\"uote", "back\\slash\\", "", "tab\tx", "pct%"};
	proc_command command;
	const dd_block* result = proc_capture(t, proc_options(t, &command, words, 7), dd_view_u8_make(NULL, 0),
	                                      SYS_WAIT_INFINITE);
	if (result == NULL)
	{
		return;
	}
	DD_EXPECT(t, st_eq(sys_capture_out(result), "a b|q\"uote|back\\slash\\||tab\tx|pct%|"));
	dd_block_free(result, t->alloc);
}

static void process_environment(dd_test* t)
{
	enum
	{
		PATH_CAP = 256 * 1024
	};
	static const char* const words[] = {"env"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 1);
	uint8_t* storage = (uint8_t*)dd_alloc(t->alloc, PATH_CAP);
	dd_string entries[2];
	dd_string path = {NULL, 0};
	size_t count = 1;
	const dd_block* result;
	if (!DD_EXPECT(t, storage != NULL))
	{
		return;
	}
	// The child gets the variable it is asked for and PATH, and no other of this program's variables. A child given only
	// its own variable cannot load an instrumented build's runtime, which Windows finds through PATH.
	entries[0] = dd_string_cstr("SYS_TEST_VALUE=twelve");
	memcpy(storage, "PATH=", 5);
	if (sys_env_get(dd_string_cstr("PATH"), dd_slice_u8_make(storage + 5, PATH_CAP - 5), &path, NULL, NULL) == DD_OK &&
	    path.len != 0)
	{
		entries[1] = dd_string_make(storage, 5 + path.len);
		count = 2;
	}
	options.environment.p = entries;
	options.environment.len = count;
	result = proc_capture(t, options, dd_view_u8_make(NULL, 0), SYS_WAIT_INFINITE);
	if (result != NULL)
	{
		DD_EXPECT_EQ_U64(t, 0, sys_capture_exit_code(result));
		DD_EXPECT(t, st_eq(sys_capture_out(result), "twelve"));
		dd_block_free(result, t->alloc);
	}
	dd_free(t->alloc, storage, PATH_CAP);
}

static void process_working_dir(dd_test* t)
{
	static const char* const words[] = {"cwd"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 1);
	st_path p;
	const dd_block* result;
	dd_string marker = st_path_in(t, &p, "cwd-marker.txt");
	// The marker is opened by a relative name, so the child finds it only in the folder it starts in.
	if (marker.len == 0 || !sys_test_temp_write(t, marker, st_bytes("marker")))
	{
		return;
	}
	options.working_dir = sys_test_temp_folder(t);
	result = proc_capture(t, options, dd_view_u8_make(NULL, 0), SYS_WAIT_INFINITE);
	if (result != NULL)
	{
		DD_EXPECT_EQ_U64(t, 0, sys_capture_exit_code(result));
		DD_EXPECT(t, st_eq(sys_capture_out(result), "marker"));
		dd_block_free(result, t->alloc);
	}
}

static void process_spawn_failures(dd_test* t)
{
	const dd_string missing = dd_string_cstr("sys-no-such-program-xyz");
	sys_process_options options;
	sys_process process;
	dd_error error;
	memset(&options, 0, sizeof options);
	memset(&error, 0, sizeof error);
	options.argv.p = &missing;
	options.argv.len = 1;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, proc_spawn(t, options, &process, &error));
	options.argv.p = NULL;
	options.argv.len = 0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, proc_spawn(t, options, &process, &error));
	// A spawn marshals its words in scratch, which it must be given.
	options.argv.p = &missing;
	options.argv.len = 1;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_process_spawn(options, NULL, &process, &error));
}

static void process_null_streams(dd_test* t)
{
	static const char* const words[] = {"exit"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 1);
	sys_process process;
	uint32_t code = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	options.in = SYS_STDIO_NULL;
	options.out = SYS_STDIO_NULL;
	options.err = SYS_STDIO_INHERIT;
	if (!DD_EXPECT_OK(t, proc_spawn(t, options, &process, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_process_wait(&process, SYS_WAIT_INFINITE, &code, &error));
	DD_EXPECT_EQ_U64(t, 3, code);
	sys_process_close(&process);
}

static void process_console_line(dd_test* t)
{
	static const char* const words[] = {"line"};
	proc_command command;
	const sys_process_options options = proc_options(t, &command, words, 1);
	const dd_block* result = proc_capture(t, options, st_bytes("h\xc3\xa9llo w\xc3\xb6rld\nsecond\n"),
	                                      SYS_WAIT_INFINITE);
	const dd_block* empty;
	if (result != NULL)
	{
		DD_EXPECT_EQ_U64(t, 0, sys_capture_exit_code(result));
		// The line comes through as UTF-8, and piped input is not a terminal.
		DD_EXPECT(t, st_eq(sys_capture_out(result), "0|h\xc3\xa9llo w\xc3\xb6rld|1"));
		dd_block_free(result, t->alloc);
	}
	empty = proc_capture(t, options, dd_view_u8_make(NULL, 0), SYS_WAIT_INFINITE);
	if (empty != NULL)
	{
		DD_EXPECT(t, st_eq(sys_capture_out(empty), "0||0"));
		dd_block_free(empty, t->alloc);
	}
}

static void process_console_line_too_long(dd_test* t)
{
	static const char* const words[] = {"line"};
	proc_command command;
	uint8_t input[300];
	const dd_block* result;
	memset(input, 'x', sizeof input);
	result = proc_capture(t, proc_options(t, &command, words, 1), dd_view_u8_make(input, sizeof input),
	                      SYS_WAIT_INFINITE);
	if (result != NULL)
	{
		DD_EXPECT_EQ_U64(t, 4, sys_capture_exit_code(result));
		dd_block_free(result, t->alloc);
	}
}

static void process_kill(dd_test* t)
{
	static const char* const words[] = {"sleep"};
	proc_command command;
	sys_process process;
	uint32_t code = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, proc_spawn(t, proc_options(t, &command, words, 1), &process, &error)))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_process_wait(&process, 10, &code, &error));
	DD_EXPECT_OK(t, sys_process_kill(&process, &error));
	DD_EXPECT_OK(t, sys_process_wait(&process, SYS_WAIT_INFINITE, &code, &error));
	DD_EXPECT(t, code != 0);
	sys_process_close(&process);
}

static void process_async_reads(dd_test* t)
{
	static const char* const words[] = {"echo"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 1);
	sys_process process;
	proc_stream out;
	proc_stream err;
	proc_stream* streams[2];
	size_t done = 0;
	uint32_t code = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	memset(&out, 0, sizeof out);
	memset(&err, 0, sizeof err);
	options.in = SYS_STDIO_PIPE;
	options.out = SYS_STDIO_PIPE;
	options.err = SYS_STDIO_PIPE;
	options.async_output = true;
	if (!DD_EXPECT_OK(t, proc_spawn(t, options, &process, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_pipe_write(&process.in, st_bytes("ping"), &done, &error));
	sys_file_close(&process.in);
	if (proc_stream_init(t, &out, &process.out, 4096, 4096) && proc_stream_init(t, &err, &process.err, 4096, 4096))
	{
		streams[0] = &out;
		streams[1] = &err;
		proc_drain(t, streams, 2, &process);
		DD_EXPECT(t, st_eq(dd_view_u8_make(out.text.p, out.len), "ping"));
		DD_EXPECT(t, st_eq(dd_view_u8_make(err.text.p, err.len), "err"));
	}
	proc_stream_destroy(t, &out);
	proc_stream_destroy(t, &err);
	DD_EXPECT_OK(t, sys_process_wait(&process, SYS_WAIT_INFINITE, &code, &error));
	DD_EXPECT_EQ_U64(t, 7, code);
	sys_process_close(&process);
}

static void process_async_large(dd_test* t)
{
	static const char* const words[] = {"big"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 1);
	sys_process process;
	proc_stream out;
	proc_stream err;
	proc_stream* streams[2];
	uint32_t code = 1;
	dd_error error;
	memset(&error, 0, sizeof error);
	memset(&out, 0, sizeof out);
	memset(&err, 0, sizeof err);
	options.out = SYS_STDIO_PIPE;
	options.err = SYS_STDIO_PIPE;
	options.async_output = true;
	if (!DD_EXPECT_OK(t, proc_spawn(t, options, &process, &error)))
	{
		return;
	}
	if (proc_stream_init(t, &out, &process.out, 65536, (1u << 20) + 65536) &&
	    proc_stream_init(t, &err, &process.err, 4096, (1u << 20) + 4096))
	{
		streams[0] = &out;
		streams[1] = &err;
		proc_drain(t, streams, 2, &process);
		DD_EXPECT_EQ_U64(t, 1u << 20, out.len);
		DD_EXPECT_EQ_U64(t, 1u << 20, err.len);
	}
	proc_stream_destroy(t, &out);
	proc_stream_destroy(t, &err);
	DD_EXPECT_OK(t, sys_process_wait(&process, SYS_WAIT_INFINITE, &code, &error));
	DD_EXPECT_EQ_U64(t, 0, code);
	sys_process_close(&process);
}

static void process_async_timeout_cancel(dd_test* t)
{
	static const char* const words[] = {"sleep"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 1);
	sys_process process;
	proc_stream out;
	sys_read* reads[1];
	sys_read_list list;
	size_t index = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	memset(&out, 0, sizeof out);
	options.out = SYS_STDIO_PIPE;
	options.async_output = true;
	if (!DD_EXPECT_OK(t, proc_spawn(t, options, &process, &error)))
	{
		return;
	}
	if (proc_stream_init(t, &out, &process.out, 4096, 4096))
	{
		proc_stream_begin(t, &out);
		DD_EXPECT(t, out.read.pending);
		reads[0] = &out.read;
		list.p = reads;
		list.len = 1;
		DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_read_wait(list, NULL, 50, &index, &error));
		DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_read_finish(&out.read, &error));
		DD_EXPECT(t, out.read.pending);
		DD_EXPECT_OK(t, sys_read_cancel(&out.read, &error));
		DD_EXPECT(t, !out.read.pending);
	}
	proc_stream_destroy(t, &out);
	DD_EXPECT_OK(t, sys_process_kill(&process, &error));
	DD_EXPECT_OK(t, sys_process_wait(&process, SYS_WAIT_INFINITE, NULL, &error));
	sys_process_close(&process);
}

static void process_read_wait_process(dd_test* t)
{
	static const char* const words[] = {"exit"};
	proc_command command;
	sys_process process;
	const sys_read_list none = {NULL, 0};
	size_t index = 9;
	uint32_t code = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, proc_spawn(t, proc_options(t, &command, words, 1), &process, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_read_wait(none, &process, 10000, &index, &error));
	DD_EXPECT_EQ_U64(t, 0, index);
	DD_EXPECT(t, process.finished);
	DD_EXPECT_OK(t, sys_process_wait(&process, 0, &code, &error));
	DD_EXPECT_EQ_U64(t, 3, code);
	sys_process_close(&process);
}

static void process_read_wait_limits(dd_test* t)
{
	enum
	{
		COUNT = 65
	};
	sys_read* reads = (sys_read*)dd_alloc(t->alloc, COUNT * sizeof(sys_read));
	sys_read** pointers = (sys_read**)dd_alloc(t->alloc, COUNT * sizeof(sys_read*));
	sys_read_list list;
	sys_file none;
	sys_read read;
	size_t index = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	memset(&none, 0, sizeof none);
	memset(&read, 0, sizeof read);
	if (DD_EXPECT(t, reads != NULL && pointers != NULL))
	{
		memset(reads, 0, COUNT * sizeof(sys_read));
		for (size_t i = 0; i < COUNT; ++i)
		{
			pointers[i] = &reads[i];
		}
		list.p = pointers;
		list.len = COUNT;
		DD_EXPECT_STATUS(t, DD_LIMIT, sys_read_wait(list, NULL, 0, &index, &error));
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_read_init(&read, &none, dd_slice_u8_make(NULL, 0), &error));
	dd_free(t->alloc, reads, COUNT * sizeof(sys_read));
	dd_free(t->alloc, pointers, COUNT * sizeof(sys_read*));
}

static void process_kill_tree(dd_test* t)
{
	DD_EXPECT(t, !proc_survives_root_kill(t, true));
}

static void process_no_kill_tree(dd_test* t)
{
	DD_EXPECT(t, proc_survives_root_kill(t, false));
}

static void process_no_window(dd_test* t)
{
	static const char* const words[] = {"exit"};
	proc_command command;
	sys_process_options options = proc_options(t, &command, words, 1);
	sys_process process;
	uint32_t code = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	options.no_window = true;
	if (!DD_EXPECT_OK(t, proc_spawn(t, options, &process, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_process_wait(&process, SYS_WAIT_INFINITE, &code, &error));
	DD_EXPECT_EQ_U64(t, 3, code);
	sys_process_close(&process);
}

static const dd_test_case process_cases[] = {
	{"exit_code", process_exit_code},
	{"capture", process_capture},
	{"capture_large", process_capture_large},
	{"capture_timeout", process_capture_timeout},
	{"capture_unread_input", process_capture_unread_input},
	{"pipes", process_pipes},
	{"argument_quoting", process_argument_quoting},
	{"environment", process_environment},
	{"working_dir", process_working_dir},
	{"spawn_failures", process_spawn_failures},
	{"null_streams", process_null_streams},
	{"console_line", process_console_line},
	{"console_line_too_long", process_console_line_too_long},
	{"kill", process_kill},
	{"async_reads", process_async_reads},
	{"async_large", process_async_large},
	{"async_timeout_cancel", process_async_timeout_cancel},
	{"read_wait_process", process_read_wait_process},
	{"read_wait_limits", process_read_wait_limits},
	{"kill_tree", process_kill_tree},
	{"no_kill_tree", process_no_kill_tree},
	{"no_window", process_no_window},
};

const dd_test_suite sys_process_suite = {"process", process_cases, sizeof process_cases / sizeof process_cases[0]};

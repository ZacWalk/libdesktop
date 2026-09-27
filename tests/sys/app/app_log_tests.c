// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's log - the line format, the scrubbing of the account name, the cap and the summaries after it,
// the once-only messages, the cut of a long line, the move of the last run's file, the observer, the lines the log keeps
// read back through a cursor, and the log made in a block of the caller's or from its allocator. The file's text is
// compared byte for byte once the thread and time columns are masked.

#include "app_tests.h"

enum
{
	LOG_TEXT = 4096
};

// Expected text, built a line at a time.
typedef struct log_expected
{
	uint8_t text[LOG_TEXT];
	size_t len;
} log_expected;

static void log_put(log_expected* e, const char* text)
{
	const size_t n = strlen(text);
	if (e->len + n <= sizeof e->text)
	{
		memcpy(e->text + e->len, text, n);
		e->len += n;
	}
}

// A masked log line: the fixed columns, the context padded to its 32 columns and a space (one space after a longer one),
// the message, and the line end.
static void log_line(log_expected* e, const char* context, const char* message)
{
	const size_t len = strlen(context);
	const size_t pad = len < 32 ? 33 - len : 1;
	log_put(e, "00000001 00000000 ");
	log_put(e, context);
	for (size_t i = 0; i < pad && e->len < sizeof e->text; ++i)
	{
		e->text[e->len++] = ' ';
	}
	log_put(e, message);
	log_put(e, "\n");
}

static dd_string log_expected_text(const log_expected* e)
{
	return dd_string_make(e->text, e->len);
}

// The file at path, masked, in storage.
static dd_string log_masked_file(dd_test* t, dd_string path, uint8_t* raw, uint8_t* masked)
{
	const dd_view_u8 bytes = st_read_whole(t, path, dd_slice_u8_make(raw, LOG_TEXT));
	return app_mask_log(dd_string_make(bytes.p, bytes.len), dd_slice_u8_make(masked, LOG_TEXT));
}

static sys_log* log_make(dd_test* t, size_t max_bytes, size_t line_bytes, size_t once, size_t keep)
{
	sys_log_config config;
	sys_log* log = NULL;
	config.max_bytes = max_bytes;
	config.line_bytes = line_bytes;
	config.once_capacity = once;
	config.keep_bytes = keep;
	if (!DD_EXPECT_OK(t, sys_log_create(&config, t->alloc, &log)))
	{
		return NULL;
	}
	return log;
}

static sys_log* log_roomy(dd_test* t)
{
	return log_make(t, 4 * 1024 * 1024, 1024, 128, 0);
}

static bool log_open(dd_test* t, sys_log* log, dd_string path, dd_string previous)
{
	dd_error error;
	memset(&error, 0, sizeof error);
	return DD_EXPECT_OK(t, sys_log_open(log, path, previous, &error));
}

static void log_format(dd_test* t)
{
	uint8_t raw[LOG_TEXT];
	uint8_t masked[LOG_TEXT];
	log_expected e;
	st_path p;
	const dd_string path = st_path_in(t, &p, "format.log");
	sys_log* log = log_roomy(t);
	memset(&e, 0, sizeof e);
	if (log == NULL)
	{
		return;
	}
	if (log_open(t, log, path, dd_string_make(NULL, 0)))
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("started"));
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("net"), dd_string_cstr("connected to host"));
		sys_log_close(log);
		log_line(&e, "main", "started");
		log_line(&e, "net", "connected to host");
		// A line is the thread, the time, the context padded to 32 columns, then the message.
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e), log_masked_file(t, path, raw, masked)));
		DD_EXPECT(t, dd_string_eq(path, sys_log_path(log)));
	}
	sys_log_destroy(log, t->alloc);
}

static void log_long_context(dd_test* t)
{
	char context[41];
	uint8_t raw[LOG_TEXT];
	uint8_t masked[LOG_TEXT];
	log_expected e;
	st_path p;
	const dd_string path = st_path_in(t, &p, "long-context.log");
	sys_log* log = log_roomy(t);
	memset(&e, 0, sizeof e);
	memset(context, 'x', 40);
	context[40] = 0;
	if (log == NULL)
	{
		return;
	}
	if (log_open(t, log, path, dd_string_make(NULL, 0)))
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr(context), dd_string_cstr("msg"));
		sys_log_close(log);
		// A longer context is written whole, with one space before the message.
		log_line(&e, context, "msg");
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e), log_masked_file(t, path, raw, masked)));
	}
	sys_log_destroy(log, t->alloc);
}

static void log_scrub_message(dd_test* t)
{
	uint8_t raw[LOG_TEXT];
	uint8_t masked[LOG_TEXT];
	log_expected e;
	st_path p;
	const dd_string path = st_path_in(t, &p, "scrub.log");
	sys_log* log = log_roomy(t);
	memset(&e, 0, sizeof e);
	if (log == NULL)
	{
		return;
	}
	if (log_open(t, log, path, dd_string_make(NULL, 0)))
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("scrub"),
		              dd_string_cstr("open C:\\Users\\zacwalker\\Pictures\\a.jpg then /home/zacwalker/x and "
		                             "/Users/zacwalker/y"));
		sys_log_close(log);
		// The name after each users or home folder is %user%.
		log_line(&e, "scrub", "open C:\\Users\\%user%\\Pictures\\a.jpg then /home/%user%/x and /Users/%user%/y");
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e), log_masked_file(t, path, raw, masked)));
	}
	sys_log_destroy(log, t->alloc);
}

static void log_scrub_text(dd_test* t)
{
	static const char* const cases[][2] = {
		{"C:\\Users\\zacwalker\\a", "C:\\Users\\%user%\\a"},
		{"/home/zacwalker/docs/x", "/home/%user%/docs/x"},
		{"/USERS/zacwalker", "/USERS/%user%"},
		{"\\users\\\\double", "\\users\\\\double"},
		{"no account here", "no account here"},
		{"/home/a/b /users/c/d", "/home/%user%/b /users/%user%/d"},
		// A name may hold spaces: a separator or a closing quote after the words ends it.
		{"C:\\Users\\John Smith\\x", "C:\\Users\\%user%\\x"},
		{"\"C:\\Users\\John Smith\" x", "\"C:\\Users\\%user%\" x"},
		{"/home/a and /home/b", "/home/%user% and /home/%user%"},
	};
	uint8_t storage[128];
	uint8_t tight[4];
	dd_string out = {NULL, 0};
	bool all = true;
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		all = all &&
		      sys_log_scrub_user(dd_string_cstr(cases[i][0]), dd_slice_u8_make(storage, sizeof storage), &out) ==
		          DD_OK &&
		      dd_string_eq(out, dd_string_cstr(cases[i][1]));
	}
	DD_EXPECT(t, all);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 sys_log_scrub_user(dd_string_cstr("C:\\Users\\zacwalker"), dd_slice_u8_make(tight, sizeof tight),
	                                    &out));
}

static void log_cap(dd_test* t)
{
	uint8_t raw[LOG_TEXT];
	uint8_t masked[LOG_TEXT];
	log_expected e;
	st_path p;
	const dd_string path = st_path_in(t, &p, "capped.log");
	sys_log* log = log_make(t, 150, 1024, 8, 0);
	memset(&e, 0, sizeof e);
	if (log == NULL)
	{
		return;
	}
	if (log_open(t, log, path, dd_string_make(NULL, 0)))
	{
		for (int i = 0; i < 3; ++i)
		{
			sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("net"), dd_string_cstr("m001"));
		}
		DD_EXPECT(t, sys_log_truncated(log));
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("net"), dd_string_cstr("m004"));
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("perf-main"), dd_string_cstr("frame 1"));
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("done"));
		sys_log_close(log);
		for (int i = 0; i < 3; ++i)
		{
			log_line(&e, "net", "m001");
		}
		// Past the cap only perf and main lines follow the marker.
		log_put(&e, "*** log truncated at 150 bytes - only end-of-session summaries follow ***\n");
		log_line(&e, "perf-main", "frame 1");
		log_line(&e, "main", "done");
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e), log_masked_file(t, path, raw, masked)));
	}
	sys_log_destroy(log, t->alloc);
}

static void log_once(dd_test* t)
{
	uint8_t raw[LOG_TEXT];
	uint8_t masked[LOG_TEXT];
	log_expected e;
	st_path p;
	const dd_string path = st_path_in(t, &p, "once.log");
	sys_log* log = log_make(t, 1024 * 1024, 256, 2, 0);
	memset(&e, 0, sizeof e);
	if (log == NULL)
	{
		return;
	}
	if (log_open(t, log, path, dd_string_make(NULL, 0)))
	{
		sys_log_write(log, SYS_LOG_ONCE, dd_string_cstr("net"), dd_string_cstr("timeout"));
		sys_log_write(log, SYS_LOG_ONCE, dd_string_cstr("net"), dd_string_cstr("timeout"));
		sys_log_write(log, SYS_LOG_ONCE, dd_string_cstr("net"), dd_string_cstr("timeout"));
		sys_log_write(log, SYS_LOG_ONCE, dd_string_cstr("net"), dd_string_cstr("reset"));
		sys_log_write(log, SYS_LOG_ONCE, dd_string_cstr("net"), dd_string_cstr("closed"));
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("net"), dd_string_cstr("timeout"));
		sys_log_close(log);
		// Each distinct message is written once; one past the capacity is dropped.
		log_line(&e, "net", "timeout");
		log_line(&e, "net", "reset");
		log_line(&e, "net", "timeout");
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e), log_masked_file(t, path, raw, masked)));
	}
	sys_log_destroy(log, t->alloc);
}

static void log_cut(dd_test* t)
{
	uint8_t raw[LOG_TEXT];
	uint8_t masked[LOG_TEXT];
	log_expected e;
	st_path p;
	const dd_string path = st_path_in(t, &p, "cut.log");
	sys_log* log = log_make(t, 1024 * 1024, 64, 0, 0);
	memset(&e, 0, sizeof e);
	if (log == NULL)
	{
		return;
	}
	if (log_open(t, log, path, dd_string_make(NULL, 0)))
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("ctx"), dd_string_cstr("abcdefghijklmnopqrstuvwxyz"));
		sys_log_close(log);
		// A line is cut to its storage, and the cut is marked with three dots.
		log_line(&e, "ctx", "abcdefghi...");
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e), log_masked_file(t, path, raw, masked)));
	}
	sys_log_destroy(log, t->alloc);
}

static void log_previous(dd_test* t)
{
	uint8_t raw[LOG_TEXT];
	uint8_t masked[LOG_TEXT];
	uint8_t back[64];
	log_expected e;
	st_path fp;
	st_path pp;
	st_path vp;
	const dd_string folder = st_dir(t, &fp, "rotate");
	const dd_string path = st_join(t, &pp, folder, "app.log");
	const dd_string previous = st_join(t, &vp, folder, "app.previous.log");
	sys_log* log;
	memset(&e, 0, sizeof e);
	if (folder.len == 0 || !st_write_text(t, path, "old run\n") || (log = log_roomy(t)) == NULL)
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 0, sys_log_previous_path(log).len);
	if (log_open(t, log, path, previous))
	{
		// The last run's log is moved to the previous file, and the previous path is reported.
		DD_EXPECT(t, st_eq(st_read_whole(t, previous, dd_slice_u8_make(back, sizeof back)), "old run\n"));
		DD_EXPECT(t, dd_string_eq(previous, sys_log_previous_path(log)));
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("second run"));
	}
	if (log_open(t, log, path, previous))
	{
		// A log moved over an older previous file replaces it, and the new log starts empty.
		log_line(&e, "main", "second run");
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e), log_masked_file(t, previous, raw, masked)));
		DD_EXPECT_EQ_U64(t, 0, st_read_whole(t, path, dd_slice_u8_make(back, sizeof back)).len);
	}
	if (log_open(t, log, path, dd_string_make(NULL, 0)))
	{
		// A log opened with no previous file reports none, and leaves the previous file as it was.
		DD_EXPECT_EQ_U64(t, 0, sys_log_previous_path(log).len);
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e), log_masked_file(t, previous, raw, masked)));
	}
	sys_log_destroy(log, t->alloc);
}

enum
{
	LOG_THREADS = 4,
	LOG_THREAD_LINES = 200
};

static void log_from_thread(void* ctx)
{
	for (int i = 0; i < LOG_THREAD_LINES; ++i)
	{
		sys_log_write((sys_log*)ctx, SYS_LOG_MESSAGE, dd_string_cstr("thread"), dd_string_cstr("a line"));
	}
}

static void log_threads(dd_test* t)
{
	const size_t cap = 64 * 1024;
	uint8_t* raw = (uint8_t*)dd_alloc(t->alloc, cap);
	sys_thread threads[LOG_THREADS];
	int started = 0;
	st_path p;
	const dd_string path = st_path_in(t, &p, "threads.log");
	sys_log* log = log_roomy(t);
	if (log == NULL || raw == NULL || !log_open(t, log, path, dd_string_make(NULL, 0)))
	{
		sys_log_destroy(log, t->alloc);
		dd_free(t->alloc, raw, cap);
		return;
	}
	while (started < LOG_THREADS && DD_EXPECT_OK(t, sys_thread_start(&threads[started], log_from_thread, log, NULL)))
	{
		++started;
	}
	for (int i = 0; i < started; ++i)
	{
		sys_thread_join(&threads[i]);
	}
	sys_log_close(log);
	// Lines written at once from many threads, each to its own place in the file, are all there, whole and apart.
	const dd_view_u8 bytes = st_read_whole(t, path, dd_slice_u8_make(raw, cap));
	size_t lines = 0;
	size_t whole = 0;
	size_t start = 0;
	for (size_t i = 0; i < bytes.len; ++i)
	{
		if (bytes.p[i] == '\n')
		{
			++lines;
			whole += i - start >= 6 && memcmp(bytes.p + i - 6, "a line", 6) == 0 &&
			         memchr(bytes.p + start, 0, i - start) == NULL;
			start = i + 1;
		}
	}
	DD_EXPECT_EQ_U64(t, (uint64_t)started * LOG_THREAD_LINES, lines);
	DD_EXPECT_EQ_U64(t, lines, whole);
	DD_EXPECT_EQ_U64(t, start, bytes.len);
	sys_log_destroy(log, t->alloc);
	dd_free(t->alloc, raw, cap);
}

typedef struct log_observed
{
	uint8_t lines[3][128];
	size_t lens[3];
	size_t count;
} log_observed;

static void log_observe(void* ctx, dd_string line)
{
	log_observed* seen = (log_observed*)ctx;
	if (seen->count < 3 && line.len <= sizeof seen->lines[0])
	{
		memcpy(seen->lines[seen->count], line.p, line.len);
		seen->lens[seen->count] = line.len;
	}
	seen->count += 1;
}

// Whether the observer's line i is the line of context and message, built in the caller's e.
static bool log_observed_is(const log_observed* seen, size_t i, log_expected* e, const char* context,
                            const char* message)
{
	uint8_t masked[256];
	memset(e, 0, sizeof *e);
	log_line(e, context, message);
	return dd_string_eq(log_expected_text(e), app_mask_log(dd_string_make(seen->lines[i], seen->lens[i]),
	                                                       dd_slice_u8_make(masked, sizeof masked)));
}

static void log_observer(dd_test* t)
{
	uint8_t raw[LOG_TEXT];
	uint8_t masked[LOG_TEXT];
	log_expected e;
	log_observed seen;
	st_path p;
	const dd_string path = st_path_in(t, &p, "observer.log");
	sys_log* log = log_roomy(t);
	memset(&e, 0, sizeof e);
	memset(&seen, 0, sizeof seen);
	if (log == NULL)
	{
		return;
	}
	if (log_open(t, log, path, dd_string_make(NULL, 0)))
	{
		sys_log_set_observer(log, log_observe, &seen);
		sys_log_write(log, SYS_LOG_TRACE, dd_string_cstr("debug"), dd_string_cstr("observer only"));
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("file and observer"));
		sys_log_close(log);
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("after close"));
		// The observer hears every line, traced ones and those after close included; the file holds the message alone.
		DD_EXPECT_EQ_U64(t, 3, seen.count);
		DD_EXPECT(t, log_observed_is(&seen, 0, &e, "debug", "observer only"));
		DD_EXPECT(t, log_observed_is(&seen, 1, &e, "main", "file and observer"));
		DD_EXPECT(t, log_observed_is(&seen, 2, &e, "main", "after close"));
		memset(&e, 0, sizeof e);
		log_line(&e, "main", "file and observer");
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e), log_masked_file(t, path, raw, masked)));
	}
	sys_log_destroy(log, t->alloc);
}

static void log_empty_path(dd_test* t)
{
	sys_log* log = log_roomy(t);
	dd_error error;
	memset(&error, 0, sizeof error);
	if (log == NULL)
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_log_open(log, dd_string_make(NULL, 0), dd_string_make(NULL, 0), &error));
	sys_log_destroy(log, t->alloc);
}

static void log_in_block(dd_test* t)
{
	static uint64_t block[4096];
	sys_log_config config;
	sys_log* log = NULL;
	size_t size;
	config.max_bytes = 1024;
	config.line_bytes = 128;
	config.once_capacity = 4;
	config.keep_bytes = 512;
	size = sys_log_size(&config);
	DD_EXPECT(t, size > 0 && size <= sizeof block);
	// A block too small, or not aligned to 8, is refused.
	DD_EXPECT(t, sys_log_init(dd_slice_u8_make((uint8_t*)block, size - 1), &config, &log) != DD_OK);
	DD_EXPECT(t, sys_log_init(dd_slice_u8_make((uint8_t*)block + 1, size), &config, &log) != DD_OK);
	if (DD_EXPECT_OK(t, sys_log_init(dd_slice_u8_make((uint8_t*)block, sizeof block), &config, &log)))
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("in a block"));
		DD_EXPECT(t, !sys_log_truncated(log));
		DD_EXPECT_EQ_U64(t, 0, sys_log_path(log).len);
		sys_log_close(log);
	}
}

static void log_read_cursor(dd_test* t)
{
	sys_log* log = log_make(t, 1024 * 1024, 128, 0, 4096);
	sys_log_cursor cursor = {0};
	sys_log_line lines[4];
	const sys_log_lines out = {lines, 4};
	uint8_t storage[512];
	uint8_t tiny[8];
	size_t count = 9;
	uint64_t missed = 9;
	uint8_t masked[256];
	log_expected e;
	memset(&e, 0, sizeof e);
	if (log == NULL)
	{
		return;
	}
	sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("first"));
	sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("second"));
	sys_log_write(log, SYS_LOG_TRACE, dd_string_cstr("main"), dd_string_cstr("never kept"));
	sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("third"));
	// A line too long for an empty storage takes nothing.
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 sys_log_read(log, &cursor, out, dd_slice_u8_make(tiny, sizeof tiny), &count, &missed));
	DD_EXPECT_EQ_U64(t, 0, count);
	if (DD_EXPECT_OK(t, sys_log_read(log, &cursor, out, dd_slice_u8_make(storage, sizeof storage), &count, &missed)))
	{
		// The kept lines, oldest first, numbered from 1, without their line ends; a trace is never kept.
		DD_EXPECT_EQ_U64(t, 3, count);
		DD_EXPECT_EQ_U64(t, 0, missed);
		DD_EXPECT_EQ_U64(t, 1, lines[0].number);
		DD_EXPECT_EQ_U64(t, 3, lines[2].number);
		log_put(&e, "00000001 00000000 main");
		for (int i = 0; i < 29; ++i)
		{
			log_put(&e, " ");
		}
		log_put(&e, "third");
		DD_EXPECT(t, dd_string_eq(log_expected_text(&e),
		                          app_mask_log(lines[2].text, dd_slice_u8_make(masked, sizeof masked))));
	}
	// A reader that has every line takes none.
	DD_EXPECT_OK(t, sys_log_read(log, &cursor, out, dd_slice_u8_make(storage, sizeof storage), &count, &missed));
	DD_EXPECT_EQ_U64(t, 0, count);
	sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("fourth"));
	DD_EXPECT_OK(t, sys_log_read(log, &cursor, out, dd_slice_u8_make(storage, sizeof storage), &count, &missed));
	DD_EXPECT(t, count == 1 && lines[0].number == 4);
	sys_log_destroy(log, t->alloc);
}

static void log_read_missed(dd_test* t)
{
	// A keep of 200 bytes holds about three lines: a reader that waits at the first line for twenty has missed most of
	// them. (A zeroed cursor starts at the oldest line kept, and misses nothing.)
	sys_log* log = log_make(t, 1024 * 1024, 128, 0, 200);
	sys_log_cursor cursor = {1};
	sys_log_line lines[32];
	const sys_log_lines out = {lines, 32};
	uint8_t storage[1024];
	size_t count = 0;
	uint64_t missed = 0;
	if (log == NULL)
	{
		return;
	}
	for (int i = 0; i < 20; ++i)
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("main"), dd_string_cstr("line"));
	}
	if (DD_EXPECT_OK(t, sys_log_read(log, &cursor, out, dd_slice_u8_make(storage, sizeof storage), &count, &missed)))
	{
		DD_EXPECT(t, count > 0 && count < 20);
		DD_EXPECT_EQ_U64(t, 20, missed + count);
		DD_EXPECT_EQ_U64(t, 20, lines[count - 1].number);
	}
	sys_log_destroy(log, t->alloc);
}

static dd_status log_create_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	sys_log_config config;
	sys_log* log = NULL;
	dd_status status;
	(void)t;
	(void)ctx;
	config.max_bytes = 4096;
	config.line_bytes = 256;
	config.once_capacity = 16;
	config.keep_bytes = 1024;
	status = sys_log_create(&config, alloc, &log);
	sys_log_destroy(log, alloc);
	return status;
}

static void log_create_refused(dd_test* t)
{
	dd_test_refuse_each(t, log_create_once, NULL);
}

static const dd_test_case log_cases[] = {
	{"format", log_format},
	{"long_context", log_long_context},
	{"scrub_message", log_scrub_message},
	{"scrub_text", log_scrub_text},
	{"cap", log_cap},
	{"once", log_once},
	{"cut", log_cut},
	{"previous", log_previous},
	{"threads", log_threads},
	{"observer", log_observer},
	{"empty_path", log_empty_path},
	{"in_block", log_in_block},
	{"read_cursor", log_read_cursor},
	{"read_missed", log_read_missed},
	{"create_refused", log_create_refused},
};

const dd_test_suite app_log_suite = {"log", log_cases, sizeof log_cases / sizeof log_cases[0]};

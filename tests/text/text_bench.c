// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a micro-benchmark of the text buffer and the highlighter. A large document - the sources frozen under
// tests/data/golden/text_syntax/, repeated to size - is loaded; keystrokes are typed into its middle, each one an undo
// step of its own, and the typing is undone and redone; then every line is highlighted. Each phase prints its time, and
// the run checks that the undo gives back the text it began with, that the redo gives back the typing, and that nothing
// is left allocated, so a timing is printed only for a run that is right. --smoke runs a small document, for the test
// suite; --data names the folder the sources are in.

#include "dd_test.h"
#include "libdesktop/text.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static uint8_t bench_source[1 << 18];
static uint8_t bench_document[1 << 20];
static uint8_t bench_original[(1 << 20) + 4096];
static uint8_t bench_typed[(1 << 20) + 4096];
static txt_block bench_runs[1 << 16];

static double bench_now_ms(void)
{
	struct timespec ts;
	if (timespec_get(&ts, TIME_UTC) != TIME_UTC)
	{
		return 0.0;
	}
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

/* Appends the file name in folder to the source; false when it cannot be read whole. */
static bool bench_read(const char* folder, const char* name, size_t* used)
{
	char path[4096];
	(void)snprintf(path, sizeof path, "%s/golden/text_syntax/%s", folder, name);
	FILE* f = dd_test_open(path, "rb");
	if (f == NULL)
	{
		(void)fprintf(stderr, "cannot read %s\n", path);
		return false;
	}
	const size_t got = fread(bench_source + *used, 1, sizeof bench_source - *used, f);
	const bool whole = feof(f) != 0;
	(void)fclose(f);
	*used += got;
	return whole;
}

static dd_string bench_text_of(const txt_buffer* b, const dd_slice_u8 storage)
{
	size_t len = 0;
	return txt_buffer_document(b, storage, &len) == DD_OK ? dd_string_make(storage.p, len) : dd_string_make(NULL, 0);
}

static bool bench_same(const dd_string a, const dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

/* Typing: keystrokes letters from caret, a line break every 60 letters, each keystroke an undo step of its own. */
static bool bench_type(txt_buffer* b, const size_t keystrokes, txt_location caret)
{
	size_t column = 0;
	bool ok = true;
	for (size_t k = 0; k < keystrokes && ok; ++k)
	{
		txt_group group;
		ok = txt_group_begin(b, &group) == DD_OK;
		if (ok && column >= 60)
		{
			ok = txt_buffer_insert_char(&group, caret, (uint8_t)'\n', &caret) == DD_OK;
			column = 0;
		}
		ok = ok && txt_buffer_insert_char(&group, caret, (uint8_t)('a' + k % 26), &caret) == DD_OK;
		txt_group_end(&group);
		++column;
	}
	return ok;
}

/* Every line highlighted as C++, the cookie carried down the lines; the runs counted. */
static size_t bench_highlight(const txt_buffer* b, bool* ok)
{
	size_t runs = 0;
	uint32_t cookie = 0;
	for (size_t i = 0; i < txt_buffer_line_count(b); ++i)
	{
		const dd_string line = txt_buffer_line(b, i);
		const size_t room = txt_blocks_for_line(line.len);
		if (room > sizeof bench_runs / sizeof bench_runs[0])
		{
			*ok = false;
			return runs;
		}
		size_t count = 0;
		cookie = txt_highlight_line(TXT_LANG_CPP, cookie, line, (txt_block_slice){bench_runs, room}, &count);
		runs += count;
	}
	return runs;
}

static void bench_report(const char* phase, const double ms, const bool right)
{
	(void)printf("%-10s %10.2f ms   %s\n", phase, ms, right ? "right" : "WRONG");
}

int main(int argc, char** argv)
{
	const bool smoke = dd_test_flag(argc, argv, "--smoke");
	const char* data = dd_test_option(argc, argv, "--data");
	size_t used = 0;
	if (data == NULL || !bench_read(data, "syntax.cpp.txt", &used) || !bench_read(data, "text_buffer.h.txt", &used) ||
	    used == 0)
	{
		(void)fprintf(stderr, "usage: libdesktop_text_bench --data <tests/data> [--smoke]\n");
		return 2;
	}
	const size_t size = smoke ? (size_t)64 * 1024 : sizeof bench_document;
	for (size_t at = 0; at < size; at += used)
	{
		memcpy(bench_document + at, bench_source, size - at < used ? size - at : used);
	}
	const size_t keystrokes = smoke ? 200 : 2000;

	dd_tally tally;
	dd_tally_init(&tally);
	const txt_buffer_config config = {.alloc = &tally.alloc};
	txt_buffer* b = NULL;
	if (txt_buffer_create(&config, &tally.alloc, &b) != DD_OK ||
	    txt_buffer_set_text(b, dd_string_make(bench_document, size)) != DD_OK)
	{
		(void)fprintf(stderr, "the document could not be made\n");
		return 1;
	}
	const txt_location caret = {0, (int32_t)(txt_buffer_line_count(b) / 2)};
	(void)printf("document: %zu bytes, %zu lines; %zu keystrokes typed at line %" PRId32 "\n", size,
	             txt_buffer_line_count(b), keystrokes, caret.y);
	const dd_string original = bench_text_of(b, dd_slice_u8_make(bench_original, sizeof bench_original));

	double start = bench_now_ms();
	const bool typed_ok = bench_type(b, keystrokes, caret);
	bench_report("typing", bench_now_ms() - start, typed_ok);
	const dd_string typed = bench_text_of(b, dd_slice_u8_make(bench_typed, sizeof bench_typed));

	start = bench_now_ms();
	bool undo_ok = true;
	while (undo_ok && txt_buffer_can_undo(b))
	{
		txt_location at = {0, 0};
		undo_ok = txt_buffer_undo(b, &at) == DD_OK;
	}
	const double undo_ms = bench_now_ms() - start;
	undo_ok = undo_ok &&
	          bench_same(bench_text_of(b, dd_slice_u8_make(bench_document, sizeof bench_document)), original);
	bench_report("undo", undo_ms, undo_ok);

	start = bench_now_ms();
	bool redo_ok = true;
	while (redo_ok && txt_buffer_can_redo(b))
	{
		txt_location at = {0, 0};
		redo_ok = txt_buffer_redo(b, &at) == DD_OK;
	}
	const double redo_ms = bench_now_ms() - start;
	static uint8_t redone[(1 << 20) + 4096];
	redo_ok = redo_ok && bench_same(bench_text_of(b, dd_slice_u8_make(redone, sizeof redone)), typed);
	bench_report("redo", redo_ms, redo_ok);

	start = bench_now_ms();
	bool highlight_ok = true;
	const size_t runs = bench_highlight(b, &highlight_ok);
	bench_report("highlight", bench_now_ms() - start, highlight_ok && runs != 0);
	(void)printf("highlight: %zu runs\n", runs);

	txt_buffer_destroy(b, &tally.alloc);
	const bool clean = tally.live_count == 0 && tally.bad_frees == 0;
	if (!clean)
	{
		(void)printf("allocations left: %" PRIu64 ", bad frees: %" PRIu64 "\n", tally.live_count, tally.bad_frees);
	}
	return typed_ok && undo_ok && redo_ok && highlight_ok && runs != 0 && clean && original.len != 0 ? 0 : 1;
}

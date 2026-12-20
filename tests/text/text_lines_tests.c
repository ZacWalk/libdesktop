// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the wrapped lines suite: shaping into the caller's slices on a grid of 8 units a code point, with and
// without a mask and a one-pass measure, DD_TOO_SMALL and the scratch; and, against an earlier implementation's
// text_lines, which the drawn edit used, every line, boundary and lookup of generated texts at many widths, hashed per
// case in golden/text_lines.txt.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

/* The grid the goldens are measured on: 8 units a code point, whatever the code point. */
static int32_t lines_grid_width(void* ctx, const dd_string text)
{
	(void)ctx;
	int32_t cells = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		cells += (text.p[i] & 0xC0) != 0x80 ? 1 : 0;
	}
	return cells * 8;
}

/* The same grid, answered in one pass: the x of each offset counts the code points before it. */
static bool lines_grid_offsets(void* ctx, const dd_string text, const txt_view_size offsets, const dd_slice_i32 xs)
{
	(void)ctx;
	for (size_t k = 0; k < offsets.len && k < xs.len; ++k)
	{
		const size_t end = offsets.p[k] < text.len ? offsets.p[k] : text.len;
		xs.p[k] = lines_grid_width(NULL, dd_string_make(text.p, end));
	}
	return true;
}

static txt_measure lines_grid(void)
{
	const txt_measure m = {NULL, lines_grid_width, NULL};
	return m;
}

static dd_string lines_cstr(const char* text)
{
	return dd_string_cstr(text);
}

/* A shaped and wrapped text, in storage of the suite's. */
typedef struct lines_wrap
{
	size_t offsets[2048];
	int32_t xs[2048];
	txt_text_line lines[2048];
	size_t line_offsets[4096];
	int32_t line_xs[4096];
	txt_paragraph paragraph;
	txt_wrapped wrapped;
	dd_status status;
} lines_wrap;

static lines_wrap lines_storage;

static const lines_wrap* lines_make(dd_test* t, const txt_measure* m, const dd_string text, const dd_string mask,
                                    const int32_t width)
{
	lines_wrap* w = &lines_storage;
	memset(&w->paragraph, 0, sizeof w->paragraph);
	memset(&w->wrapped, 0, sizeof w->wrapped);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	w->status = txt_shape_paragraph(m, text, 0, text.len, mask, &scratch, (txt_slice_size){w->offsets, 2048},
	                                ld_slice_i32_make(w->xs, 2048), &w->paragraph);
	dd_arena_free(&scratch);
	size_t lines = 0;
	size_t entries = 0;
	if (w->status == DD_OK)
	{
		w->status = txt_wrap_paragraph_size(text, &w->paragraph, width, &lines, &entries);
	}
	size_t lines_written = 0;
	size_t entries_written = 0;
	if (w->status == DD_OK)
	{
		w->status = txt_wrap_paragraph(text, &w->paragraph, width, (txt_slice_text_line){w->lines, 2048},
		                               (txt_slice_size){w->line_offsets, 4096}, ld_slice_i32_make(w->line_xs, 4096),
		                               &lines_written, &entries_written);
	}
	if (w->status == DD_OK && (lines_written != lines || entries_written != entries))
	{
		w->status = DD_INVALID_ARGUMENT;
	}
	w->wrapped.lines = (txt_view_text_line){w->lines, lines_written};
	w->wrapped.offsets = (txt_view_size){w->line_offsets, entries_written};
	w->wrapped.xs = (dd_view_i32){w->line_xs, entries_written};
	return w;
}

static void a_paragraph_is_shaped_at_its_code_points(dd_test* t)
{
	const txt_measure m = lines_grid();
	const dd_string text = lines_cstr("a\xC3\xA9x");
	DD_EXPECT_EQ_U64(t, 4, txt_shape_paragraph_size(text, 0, text.len));
	static const char* const masks[] = {"", "*", "\xE2\x80\xA2"};
	for (size_t k = 0; k < 3; ++k)
	{
		const lines_wrap* w = lines_make(t, &m, text, lines_cstr(masks[k]), 1000);
		if (!DD_EXPECT_OK(t, w->status) || !DD_EXPECT_EQ_U64(t, 4, w->paragraph.offsets.len))
		{
			continue;
		}
		static const size_t offsets[] = {0, 1, 3, 4};
		for (size_t i = 0; i < 4; ++i)
		{
			DD_EXPECT_EQ_U64(t, offsets[i], w->paragraph.offsets.p[i]);
			DD_EXPECT_EQ_I64(t, (int64_t)i * 8, w->paragraph.xs.p[i]);
		}
		DD_EXPECT_EQ_U64(t, 1, w->wrapped.lines.len);
		DD_EXPECT_EQ_I64(t, 24, txt_text_width(&w->wrapped, 0));
		DD_EXPECT_EQ_I64(t, 8, txt_x_of(&w->wrapped, 0, 1));
		DD_EXPECT_EQ_U64(t, 3, txt_offset_at(&w->wrapped, 0, 16));
		DD_EXPECT_EQ_U64(t, 0, txt_line_of(w->wrapped.lines, 2));
	}
}

static void empty_text_is_one_boundary_on_one_line(dd_test* t)
{
	const txt_measure m = lines_grid();
	static const char* const masks[] = {"", "*"};
	static const int32_t widths[] = {40, 0};
	for (size_t k = 0; k < 2; ++k)
	{
		const lines_wrap* w = lines_make(t, &m, lines_cstr(""), lines_cstr(masks[k]), widths[k]);
		if (!DD_EXPECT_OK(t, w->status))
		{
			continue;
		}
		DD_EXPECT_EQ_U64(t, 1, w->paragraph.offsets.len);
		DD_EXPECT_EQ_U64(t, 1, w->wrapped.lines.len);
		if (w->wrapped.lines.len == 1)
		{
			const txt_text_line* line = &w->wrapped.lines.p[0];
			DD_EXPECT(t, line->start == 0 && line->end == 0 && line->paragraph_end && line->count == 1);
			DD_EXPECT_EQ_I64(t, 0, txt_text_width(&w->wrapped, 0));
			DD_EXPECT_EQ_U64(t, 0, txt_offset_at(&w->wrapped, 0, 100));
		}
		DD_EXPECT_EQ_U64(t, 0, txt_line_of(w->wrapped.lines, 0));
	}
}

static void a_measure_that_answers_in_one_pass_gives_the_same_xs(dd_test* t)
{
	const txt_measure grid = lines_grid();
	const txt_measure one_pass = {NULL, lines_grid_width, lines_grid_offsets};
	const dd_string text = lines_cstr("alpha \xE6\xBC\xA2 \xF0\x9F\x98\x80 be");
	static int32_t first[64];
	const lines_wrap* w = lines_make(t, &grid, text, lines_cstr(""), 1000);
	if (!DD_EXPECT_OK(t, w->status))
	{
		return;
	}
	const size_t n = w->paragraph.offsets.len;
	memcpy(first, w->paragraph.xs.p, n * sizeof first[0]);
	w = lines_make(t, &one_pass, text, lines_cstr(""), 1000);
	if (DD_EXPECT_OK(t, w->status) && DD_EXPECT_EQ_U64(t, n, w->paragraph.offsets.len))
	{
		DD_EXPECT(t, memcmp(first, w->paragraph.xs.p, n * sizeof first[0]) == 0);
	}
}

static void slices_too_short_are_dd_too_small_with_nothing_written(dd_test* t)
{
	const txt_measure m = lines_grid();
	const dd_string text = lines_cstr("ab cd ef");
	size_t offsets[8];
	int32_t xs[9];
	memset(offsets, 0x55, sizeof offsets);
	txt_paragraph p;
	memset(&p, 0, sizeof p);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_shape_paragraph(&m, text, 0, text.len, lines_cstr(""), &scratch, (txt_slice_size){offsets, 8},
	                                     ld_slice_i32_make(xs, 9), &p));
	DD_EXPECT_EQ_U64(t, 0, p.offsets.len);
	const uint8_t* bytes = (const uint8_t*)offsets;
	DD_EXPECT_EQ_U64(t, 0x55, bytes[0]);
	size_t big_offsets[9];
	if (DD_EXPECT_OK(t, txt_shape_paragraph(&m, text, 0, text.len, lines_cstr(""), &scratch,
	                                        (txt_slice_size){big_offsets, 9}, ld_slice_i32_make(xs, 9), &p)))
	{
		size_t lines = 0;
		size_t entries = 0;
		DD_EXPECT_OK(t, txt_wrap_paragraph_size(text, &p, 24, &lines, &entries));
		DD_EXPECT(t, lines > 1);
		txt_text_line out_lines[16];
		size_t out_offsets[32];
		int32_t out_xs[32];
		size_t lines_written = 7;
		size_t entries_written = 7;
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 txt_wrap_paragraph(text, &p, 24, (txt_slice_text_line){out_lines, lines - 1},
		                                    (txt_slice_size){out_offsets, 32}, ld_slice_i32_make(out_xs, 32),
		                                    &lines_written, &entries_written));
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 txt_wrap_paragraph(text, &p, 24, (txt_slice_text_line){out_lines, 16},
		                                    (txt_slice_size){out_offsets, entries - 1}, ld_slice_i32_make(out_xs, 32),
		                                    &lines_written, &entries_written));
		DD_EXPECT_OK(t, txt_wrap_paragraph(text, &p, 24, (txt_slice_text_line){out_lines, lines},
		                                   (txt_slice_size){out_offsets, entries}, ld_slice_i32_make(out_xs, entries),
		                                   &lines_written, &entries_written));
		DD_EXPECT(t, lines_written == lines && entries_written == entries);
	}
	dd_arena_free(&scratch);
}

static void the_scratch_is_given_back_and_a_refusal_is_dd_no_memory(dd_test* t)
{
	const txt_measure m = lines_grid();
	const dd_string text = lines_cstr("secret");
	size_t offsets[8];
	int32_t xs[8];
	txt_paragraph p;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	const dd_arena_mark before = dd_arena_save(&scratch);
	DD_EXPECT_OK(t, txt_shape_paragraph(&m, text, 0, text.len, lines_cstr("*"), &scratch, (txt_slice_size){offsets, 8},
	                                    ld_slice_i32_make(xs, 8), &p));
	const dd_arena_mark after = dd_arena_save(&scratch);
	DD_EXPECT(t, after.used == before.used && after.chunks == before.chunks);
	dd_arena_free(&scratch);

	dd_arena none;
	dd_arena_init(&none, dd_slice_u8_make(NULL, 0));
	DD_EXPECT_STATUS(t, DD_NO_MEMORY,
	                 txt_shape_paragraph(&m, text, 0, text.len, lines_cstr("*"), &none, (txt_slice_size){offsets, 8},
	                                     ld_slice_i32_make(xs, 8), &p));
}

/* ---- The golden file ---------------------------------------------------------------------------------------- */

static uint8_t lines_dump_storage[1 << 20];

static void lines_add_int(txt_str_out* out, const int64_t v)
{
	char text[24];
	(void)snprintf(text, sizeof text, "%" PRId64, v);
	txt_str_out_add(out, lines_cstr(text));
}

static void lines_add_offsets(txt_str_out* out, const txt_view_size offsets)
{
	for (size_t i = 0; i < offsets.len; ++i)
	{
		if (i != 0)
		{
			txt_str_out_byte(out, ',');
		}
		lines_add_int(out, (int64_t)offsets.p[i]);
	}
}

static void lines_add_xs(txt_str_out* out, const dd_view_i32 xs)
{
	for (size_t i = 0; i < xs.len; ++i)
	{
		if (i != 0)
		{
			txt_str_out_byte(out, ',');
		}
		lines_add_int(out, xs.p[i]);
	}
}

/* The boundaries of a line: its range of the wrapped offsets and xs, empty when the range does not lie in them. */
static txt_view_size lines_offsets_of(const txt_wrapped* w, const txt_text_line* line)
{
	const bool inside = line->first <= w->offsets.len && line->count <= w->offsets.len - line->first;
	return inside ? (txt_view_size){w->offsets.p + line->first, line->count} : (txt_view_size){NULL, 0};
}

static dd_view_i32 lines_xs_of(const txt_wrapped* w, const txt_text_line* line)
{
	const bool inside = line->first <= w->xs.len && line->count <= w->xs.len - line->first;
	return inside ? (dd_view_i32){w->xs.p + line->first, line->count} : (dd_view_i32){NULL, 0};
}

/* The dump of a case, which the generator wrote the same way:
     shaped=<offsets>|<xs>;
     L<i>=<start>,<end>,<paragraph end 0|1>:<offsets>|<xs>;  for each line
     lineof=<the line of each offset from 0 to the text's length>;
     W<i>=<width>:<the x of each boundary>:<the offset at each x from -4, in steps of 3, to the width + 8>;
                                                              for each line
   lists joined by commas. */
static dd_string lines_dump(const lines_wrap* w, const dd_string text)
{
	txt_str_out out = txt_str_out_make(dd_slice_u8_make(lines_dump_storage, sizeof lines_dump_storage));
	txt_str_out_add(&out, lines_cstr("shaped="));
	lines_add_offsets(&out, w->paragraph.offsets);
	txt_str_out_byte(&out, '|');
	lines_add_xs(&out, w->paragraph.xs);
	txt_str_out_byte(&out, ';');
	for (size_t i = 0; i < w->wrapped.lines.len; ++i)
	{
		const txt_text_line* line = &w->wrapped.lines.p[i];
		txt_str_out_byte(&out, 'L');
		lines_add_int(&out, (int64_t)i);
		txt_str_out_byte(&out, '=');
		lines_add_int(&out, (int64_t)line->start);
		txt_str_out_byte(&out, ',');
		lines_add_int(&out, (int64_t)line->end);
		txt_str_out_byte(&out, ',');
		txt_str_out_byte(&out, line->paragraph_end ? '1' : '0');
		txt_str_out_byte(&out, ':');
		lines_add_offsets(&out, lines_offsets_of(&w->wrapped, line));
		txt_str_out_byte(&out, '|');
		lines_add_xs(&out, lines_xs_of(&w->wrapped, line));
		txt_str_out_byte(&out, ';');
	}
	txt_str_out_add(&out, lines_cstr("lineof="));
	for (size_t pos = 0; pos <= text.len; ++pos)
	{
		if (pos != 0)
		{
			txt_str_out_byte(&out, ',');
		}
		lines_add_int(&out, (int64_t)txt_line_of(w->wrapped.lines, pos));
	}
	txt_str_out_byte(&out, ';');
	for (size_t i = 0; i < w->wrapped.lines.len; ++i)
	{
		const txt_text_line* line = &w->wrapped.lines.p[i];
		const int32_t width = txt_text_width(&w->wrapped, i);
		txt_str_out_byte(&out, 'W');
		lines_add_int(&out, (int64_t)i);
		txt_str_out_byte(&out, '=');
		lines_add_int(&out, width);
		txt_str_out_byte(&out, ':');
		const txt_view_size boundaries = lines_offsets_of(&w->wrapped, line);
		for (size_t k = 0; k < boundaries.len; ++k)
		{
			if (k != 0)
			{
				txt_str_out_byte(&out, ',');
			}
			lines_add_int(&out, txt_x_of(&w->wrapped, i, boundaries.p[k]));
		}
		txt_str_out_byte(&out, ':');
		for (int32_t x = -4; x <= width + 8; x += 3)
		{
			if (x != -4)
			{
				txt_str_out_byte(&out, ',');
			}
			lines_add_int(&out, (int64_t)txt_offset_at(&w->wrapped, i, x));
		}
		txt_str_out_byte(&out, ';');
	}
	return txt_str_out_fits(&out) ? txt_str_out_text(&out) : lines_cstr("(the dump does not fit)");
}

static uint64_t lines_fnv1a(const dd_string s)
{
	uint64_t h = UINT64_C(0xcbf29ce484222325);
	for (size_t i = 0; i < s.len; ++i)
	{
		h ^= s.p[i];
		h *= UINT64_C(0x100000001b3);
	}
	return h;
}

/* Each record of golden/text_lines.txt is one case of an earlier implementation's suite - a text as the edit model held
   it, a mask and a width - and the FNV-1a 64 of its dump: wrap <text hex> <mask hex> <width> <hash, 16 hex digits>. */
static void wraps_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_lines.txt", &g))
	{
		return;
	}
	static uint8_t text_bytes[4096];
	static uint8_t mask_bytes[16];
	const txt_measure m = lines_grid();
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string line = record;
		size_t text_len = 0;
		size_t mask_len = 0;
		const bool ok = txt_golden_is(txt_golden_field(&record), "wrap") &&
		                txt_golden_hex(txt_golden_field(&record), dd_slice_u8_make(text_bytes, sizeof text_bytes),
		                               &text_len) &&
		                txt_golden_hex(txt_golden_field(&record), dd_slice_u8_make(mask_bytes, sizeof mask_bytes),
		                               &mask_len);
		const int32_t width = (int32_t)txt_golden_i64(txt_golden_field(&record));
		const uint64_t expected = txt_golden_x64(txt_golden_field(&record));
		const dd_string text = dd_string_make(text_bytes, text_len);
		const lines_wrap* w = lines_make(t, &m, text, dd_string_make(mask_bytes, mask_len), width);
		const dd_string dump = w->status == DD_OK ? lines_dump(w, text) : lines_cstr("(failed)");
		if (!ok || lines_fnv1a(dump) != expected)
		{
			char what[400];
			(void)snprintf(what, sizeof what, "%.*s gives %.*s", (int)(line.len < 120 ? line.len : 120),
			               (const char*)line.p, (int)(dump.len < 240 ? dump.len : 240), (const char*)dump.p);
			txt_diff_note(&diff, what);
		}
	}
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

static const dd_test_case lines_cases[] = {
	{"a_paragraph_is_shaped_at_its_code_points", a_paragraph_is_shaped_at_its_code_points},
	{"empty_text_is_one_boundary_on_one_line", empty_text_is_one_boundary_on_one_line},
	{"a_measure_that_answers_in_one_pass_gives_the_same_xs", a_measure_that_answers_in_one_pass_gives_the_same_xs},
	{"slices_too_short_are_dd_too_small_with_nothing_written", slices_too_short_are_dd_too_small_with_nothing_written},
	{"the_scratch_is_given_back_and_a_refusal_is_dd_no_memory",
     the_scratch_is_given_back_and_a_refusal_is_dd_no_memory},
	{"wraps_match_the_golden_file", wraps_match_the_golden_file},
};

const dd_test_suite txt_lines_suite = {"text.lines", lines_cases, sizeof lines_cases / sizeof lines_cases[0]};

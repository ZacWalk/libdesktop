// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the table layout suite. Cases by hand on the grid of 8 units a code point; the text into the caller's
// storage with DD_TOO_SMALL; and an earlier implementation's answers on the suite's corpora - cells, caps, alignment,
// fitting, wrapping, word breaks, table sizes, header bands - and on the seeded replays of column layouts and divider
// drags, hashed per seed, in golden/text_table.txt.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

static int32_t table_grid_width(void* ctx, const dd_string text)
{
	(void)ctx;
	int32_t cells = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		cells += (text.p[i] & 0xC0) != 0x80 ? 1 : 0;
	}
	return cells * 8;
}

static const txt_measure table_grid = {NULL, table_grid_width, NULL};

static dd_string table_cstr(const char* text)
{
	return dd_string_cstr(text);
}

/* Columns over storage of the suite's, aligned to 8. */
typedef struct table_columns
{
	uint64_t storage[512];
	txt_columns columns;
} table_columns;

static txt_columns* table_columns_make(dd_test* t, table_columns* c, const size_t capacity)
{
	if (!DD_EXPECT(t, txt_columns_bytes(capacity) <= sizeof c->storage))
	{
		return NULL;
	}
	txt_columns_init(&c->columns, dd_slice_u8_make((uint8_t*)c->storage, sizeof c->storage), capacity);
	return &c->columns;
}

static int32_t table_width_at(const txt_columns* columns, const size_t index)
{
	const dd_view_i32 widths = txt_columns_widths(columns);
	return index < widths.len ? widths.p[index] : -999;
}

static const dd_view_u8 table_no_fixed = {NULL, 0};

/* ---- Cases by hand ------------------------------------------------------------------------------------------ */

static void cells_are_split_and_trimmed(dd_test* t)
{
	DD_EXPECT_STR(t, "abc", txt_trim_cell(table_cstr("  abc  ")));
	DD_EXPECT_EQ_U64(t, 0, txt_trim_cell(table_cstr("   ")).len);

	dd_string cells[64];
	size_t count = 0;
	if (DD_EXPECT_OK(t, txt_split_pipe_cells(table_cstr("| a | b |"), ld_slice_string_make(cells, 64), &count)) &&
	    DD_EXPECT_EQ_U64(t, 2, count))
	{
		DD_EXPECT_STR(t, "a", txt_trim_cell(cells[0]));
		DD_EXPECT_STR(t, "b", txt_trim_cell(cells[1]));
	}
	if (DD_EXPECT_OK(t, txt_split_csv_cells(table_cstr("\"x,y\",z"), ld_slice_string_make(cells, 64),
	                                        dd_slice_u8_make(NULL, 0), false, &count)) &&
	    DD_EXPECT_EQ_U64(t, 2, count))
	{
		DD_EXPECT_STR(t, "x,y", cells[0]);
		DD_EXPECT_STR(t, "z", cells[1]);
	}
	if (DD_EXPECT_OK(t, txt_split_csv_cells(table_cstr("1,2,"), ld_slice_string_make(cells, 64),
	                                        dd_slice_u8_make(NULL, 0), false, &count)) &&
	    DD_EXPECT_EQ_U64(t, 3, count))
	{
		DD_EXPECT_EQ_U64(t, 0, cells[2].len);
	}
	const dd_string escaped = table_cstr("gamma,\"has \"\"quotes\"\"\",ab\"\"cd");
	uint8_t storage[64];
	if (DD_EXPECT_OK(t, txt_split_csv_cells(escaped, ld_slice_string_make(cells, 64),
	                                        dd_slice_u8_make(storage, escaped.len), true, &count)) &&
	    DD_EXPECT_EQ_U64(t, 3, count))
	{
		DD_EXPECT_STR(t, "has \"quotes\"", cells[1]);
		DD_EXPECT_STR(t, "ab\"\"cd", cells[2]);
	}
}

static void a_split_with_too_few_cells_says_how_many(dd_test* t)
{
	dd_string cells[2] = {{NULL, 0}, {NULL, 0}};
	size_t count = 0;
	const dd_string line = table_cstr("|a|b|c|");
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_split_pipe_cells(line, ld_slice_string_make(cells, 2), &count));
	DD_EXPECT_EQ_U64(t, line.len + 1, count);
	DD_EXPECT(t, cells[0].p == NULL);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_split_csv_cells(line, ld_slice_string_make(cells, 2), dd_slice_u8_make(NULL, 0), false,
	                                     &count));
	DD_EXPECT_EQ_U64(t, line.len + 1, count);
}

static void columns_are_classified_and_capped(dd_test* t)
{
	DD_EXPECT(t, txt_is_right_align_cell(table_cstr("42")));
	DD_EXPECT(t, txt_is_right_align_cell(table_cstr("\xE2\x82\xAC"
	                                                "99")));
	DD_EXPECT(t, txt_is_right_align_cell(table_cstr("12%")));
	DD_EXPECT(t, !txt_is_right_align_cell(table_cstr("12a")));

	int32_t widths[3] = {4, 60, 3};
	int32_t order[3];
	if (DD_EXPECT_OK(t, txt_cap_col_widths(ld_slice_i32_make(widths, 3), 40, ld_slice_i32_make(order, 3))))
	{
		DD_EXPECT_EQ_I64(t, 4, widths[0]);
		DD_EXPECT_EQ_I64(t, 3, widths[2]);
		DD_EXPECT_EQ_I64(t, 23, widths[1]);
	}
	int32_t wide[3] = {50, 50, 50};
	if (DD_EXPECT_OK(t, txt_cap_col_widths(ld_slice_i32_make(wide, 3), 4, ld_slice_i32_make(order, 3))))
	{
		DD_EXPECT(t, wide[0] >= 1 && wide[1] >= 1 && wide[2] >= 1);
	}
}

static void widths_come_from_the_host(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, 8, table_grid.width(table_grid.ctx, table_cstr("a")));
	DD_EXPECT_EQ_I64(t, 32, txt_widest_word(&table_grid, table_cstr("abcd")));
	DD_EXPECT_EQ_I64(t, 24, txt_widest_word(&table_grid, table_cstr("a\xC3\xA9\xE2\x82\xAC")));
}

static void shared_columns_resize(dd_test* t)
{
	static table_columns under;
	txt_columns* columns = table_columns_make(t, &under, 8);
	if (columns == NULL)
	{
		return;
	}
	static const int32_t natural[] = {40, 100, 100};
	txt_columns_layout(columns, ld_view_i32_make(natural, 3), 300, 20, 1.0, true, table_no_fixed);
	DD_EXPECT_EQ_I64(t, 160, table_width_at(columns, 2));
	DD_EXPECT(t, txt_columns_resize(columns, 1, 150));
	DD_EXPECT_EQ_I64(t, 40, table_width_at(columns, 0));
	DD_EXPECT_EQ_I64(t, 150, table_width_at(columns, 1));
	DD_EXPECT_EQ_I64(t, 110, table_width_at(columns, 2));
	(void)txt_columns_resize(columns, 1, 10000);
	DD_EXPECT_EQ_I64(t, 240, table_width_at(columns, 1));
	DD_EXPECT_EQ_I64(t, 20, table_width_at(columns, 2));
	(void)txt_columns_resize(columns, 1, -100);
	DD_EXPECT_EQ_I64(t, 20, table_width_at(columns, 1));
	DD_EXPECT(t, txt_columns_fit(columns, 1));
	DD_EXPECT_EQ_I64(t, 100, table_width_at(columns, 1));
	txt_columns_layout(columns, ld_view_i32_make(natural, 3), 600, 40, 2.0, true, table_no_fixed);
	DD_EXPECT_EQ_I64(t, 80, table_width_at(columns, 0));
	DD_EXPECT_EQ_I64(t, 200, table_width_at(columns, 1));
	txt_columns_layout(columns, ld_view_i32_make(natural, 3), 7, 40, 2.0, true, table_no_fixed);
	const dd_view_i32 tiny = txt_columns_widths(columns);
	int32_t total = 0;
	bool nonnegative = true;
	for (size_t i = 0; i < tiny.len; ++i)
	{
		total += tiny.p[i];
		nonnegative = nonnegative && tiny.p[i] >= 0;
	}
	DD_EXPECT_EQ_I64(t, 7, total);
	DD_EXPECT(t, nonnegative);

	txt_columns_reset(columns);
	static const int32_t status[] = {8, 80, 40};
	txt_columns_layout(columns, ld_view_i32_make(status, 3), 200, 32, 1.0, true, table_no_fixed);
	DD_EXPECT_EQ_I64(t, 8, table_width_at(columns, 0));
	(void)txt_columns_resize(columns, 1, 100);
	DD_EXPECT_EQ_I64(t, 8, table_width_at(columns, 0));
}

static void a_column_drag_is_captured_and_cancelled(dd_test* t)
{
	static table_columns under;
	txt_columns* columns = table_columns_make(t, &under, 8);
	if (columns == NULL)
	{
		return;
	}
	static const int32_t natural[] = {50, 80, 90};
	txt_columns_layout(columns, ld_view_i32_make(natural, 3), 300, 20, 1.0, true, table_no_fixed);
	const ld_rect band = {10, 30, 310, 54};
	DD_EXPECT_EQ_I64(t, 0, txt_columns_divider_at(columns, (ld_point){60, 42}, band, 0, 4));
	DD_EXPECT_EQ_I64(t, -1, txt_columns_divider_at(columns, (ld_point){60, 55}, band, 0, 4));
	DD_EXPECT_EQ_I64(t, -1, txt_columns_divider_at(columns, (ld_point){9, 42}, band, 0, 4));

	double before[8] = {0};
	txt_resize drag;
	txt_resize_init(&drag, (dd_slice_f64){before, 8});
	DD_EXPECT(t, !txt_resize_begin(&drag, columns, 2, 60));
	DD_EXPECT(t, txt_resize_begin(&drag, columns, 0, 60));
	DD_EXPECT(t, !txt_resize_update(&drag, columns, 60));
	DD_EXPECT(t, txt_resize_update(&drag, columns, 1000));
	DD_EXPECT_EQ_I64(t, 260, table_width_at(columns, 0));
	DD_EXPECT(t, txt_resize_cancel(&drag, columns));
	DD_EXPECT_EQ_I64(t, 50, table_width_at(columns, 0));
	DD_EXPECT(t, !txt_resize_update(&drag, columns, 1000));
	DD_EXPECT(t, !txt_resize_active(&drag));
}

static dd_string table_fit(const char* text, const int32_t width, dd_status* status)
{
	static uint8_t storage[256];
	dd_string out = {NULL, 0};
	*status = txt_fit_text(&table_grid, table_cstr(text), width, dd_slice_u8_make(storage, sizeof storage), &out);
	return out;
}

static void cell_text_is_fitted_with_an_ellipsis(dd_test* t)
{
	dd_status s = DD_OK;
	dd_string out = table_fit("IMG_0001.jpg", 96, &s);
	if (DD_EXPECT_OK(t, s))
	{
		DD_EXPECT_STR(t, "IMG_0001.jpg", out);
	}
	out = table_fit("IMG_0001.jpg", 95, &s);
	if (DD_EXPECT_OK(t, s))
	{
		DD_EXPECT_STR(t, "IMG_0001.j\xE2\x80\xA6", out);
	}
	out = table_fit("\xC3\x89t\xC3\xA9 \xC3\xA0 Paris.jpg", 32, &s);
	if (DD_EXPECT_OK(t, s))
	{
		DD_EXPECT_STR(t, "\xC3\x89t\xC3\xA9\xE2\x80\xA6", out);
	}
	out = table_fit("", 0, &s);
	DD_EXPECT_OK(t, s);
	DD_EXPECT_EQ_U64(t, 0, out.len);

	uint8_t small[4] = {0x55, 0x55, 0x55, 0x55};
	out = table_cstr("untouched");
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_fit_text(&table_grid, table_cstr("IMG_0001.jpg"), 95, dd_slice_u8_make(small, sizeof small),
	                              &out));
	DD_EXPECT_EQ_U64(t, 0x55, small[0]);
	DD_EXPECT_STR(t, "untouched", out);
	const dd_string fits = table_cstr("ok");
	DD_EXPECT_OK(t, txt_fit_text(&table_grid, fits, 96, dd_slice_u8_make(NULL, 0), &out));
	DD_EXPECT(t, out.p == fits.p && out.len == 2);
}

/* The lines txt_wrap_words makes, each followed by '|', into joined. */
static dd_status table_wrap(const char* source, const int32_t width, txt_str_out* joined)
{
	static uint8_t storage[512];
	static dd_string lines[512];
	const dd_string text = table_cstr(source);
	size_t count = 0;
	const dd_status s = txt_wrap_words(&table_grid, text, width, dd_slice_u8_make(storage, sizeof storage),
	                                   ld_slice_string_make(lines, 512), &count);
	for (size_t i = 0; s == DD_OK && i < count; ++i)
	{
		txt_str_out_add(joined, lines[i]);
		txt_str_out_byte(joined, '|');
	}
	return s;
}

static void a_name_is_wrapped_at_its_words(dd_test* t)
{
	static const struct
	{
		int32_t width;
		const char* text;
		const char* joined;
	} cases[] = {
		{64, "Small or unclear faces", "Small or|unclear|faces|"},
		{176, "Small or unclear faces", "Small or unclear faces|"},
		{55, "Small or unclear faces", ""},
		{64, "  ", ""},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		uint8_t joined[256];
		txt_str_out out = txt_str_out_make(dd_slice_u8_make(joined, sizeof joined));
		if (DD_EXPECT_OK(t, table_wrap(cases[i].text, cases[i].width, &out)))
		{
			DD_EXPECT_STR(t, cases[i].joined, txt_str_out_text(&out));
		}
	}
	DD_EXPECT_EQ_I64(t, 56, txt_widest_word(&table_grid, table_cstr("Small or unclear faces")));
	DD_EXPECT_EQ_I64(t, 0, txt_widest_word(&table_grid, table_cstr("")));

	uint8_t storage[8];
	dd_string lines[8];
	size_t count = 0;
	const dd_string name = table_cstr("Small or unclear faces");
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_wrap_words(&table_grid, name, 64, dd_slice_u8_make(storage, sizeof storage),
	                                ld_slice_string_make(lines, 8), &count));
}

/* Too few line entries are answered with how many are needed, and that many suffice. */
static void a_wrap_with_too_few_lines_says_how_many(dd_test* t)
{
	uint8_t storage[32];
	dd_string lines[3] = {{NULL, 7}, {NULL, 7}, {NULL, 7}};
	size_t count = 0;
	const dd_string name = table_cstr("Small or unclear faces");
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_wrap_words(&table_grid, name, 64, dd_slice_u8_make(storage, sizeof storage),
	                                ld_slice_string_make(lines, 2), &count));
	DD_EXPECT_EQ_U64(t, 3, count);
	DD_EXPECT(t, lines[0].len == 7 && lines[1].len == 7);

	count = 0;
	DD_EXPECT_OK(t, txt_wrap_words(&table_grid, name, 64, dd_slice_u8_make(storage, sizeof storage),
	                               ld_slice_string_make(lines, 3), &count));
	DD_EXPECT_EQ_U64(t, 3, count);
	DD_EXPECT_STR(t, "Small or", lines[0]);
	DD_EXPECT_STR(t, "unclear", lines[1]);
	DD_EXPECT_STR(t, "faces", lines[2]);
}

/* ---- Replays: the generator the goldens were made with ------------------------------------------------------ */

typedef struct table_rng
{
	uint64_t state;
} table_rng;

static size_t table_below(table_rng* r, const size_t n)
{
	r->state ^= r->state << 13;
	r->state ^= r->state >> 7;
	r->state ^= r->state << 17;
	const uint32_t next = (uint32_t)(r->state >> 16);
	return n == 0 ? 0 : next % n;
}

static uint64_t table_fnv1a(uint64_t h, const dd_string s)
{
	for (size_t i = 0; i < s.len; ++i)
	{
		h ^= s.p[i];
		h *= UINT64_C(0x100000001b3);
	}
	return h;
}

static void table_add_int(txt_str_out* out, const int64_t v)
{
	char text[24];
	(void)snprintf(text, sizeof text, "%" PRId64, v);
	txt_str_out_add(out, table_cstr(text));
}

static void table_add_i32s(txt_str_out* out, const dd_view_i32 values)
{
	for (size_t i = 0; i < values.len; ++i)
	{
		if (i != 0)
		{
			txt_str_out_byte(out, ',');
		}
		table_add_int(out, values.p[i]);
	}
}

static void table_add_rect(txt_str_out* out, const ld_rect r)
{
	table_add_int(out, r.left);
	txt_str_out_byte(out, ',');
	table_add_int(out, r.top);
	txt_str_out_byte(out, ',');
	table_add_int(out, r.right);
	txt_str_out_byte(out, ',');
	table_add_int(out, r.bottom);
}

/* One step of a columns replay, as the generator wrote it:
   "r=<the result of a resize or fit, 0 or 1, or ->;w=<widths>;n=<content widths>;u=<user sized, 0 or 1 a column>;
    m=<maximums>;d=<divider at>;b=<divider bounds, or ->" and a line feed. */
static void table_columns_step(table_rng* r, txt_columns* c, txt_str_out* out)
{
	static const double scales[] = {1.0, 1.5, 2.0};
	int32_t natural[8];
	uint8_t fixed[8];
	const size_t count = 1 + table_below(r, 8);
	for (size_t i = 0; i < count; ++i)
	{
		natural[i] = (int32_t)table_below(r, 201);
	}
	for (size_t i = 0; i < count; ++i)
	{
		fixed[i] = table_below(r, 4) == 0 ? 1 : 0;
	}
	const int32_t available = (int32_t)table_below(r, 401);
	const int32_t minimum = 1 + (int32_t)table_below(r, 30);
	const double scale = scales[table_below(r, 3)];
	const bool fill = table_below(r, 2) == 0;

	txt_str_out_add(out, table_cstr("r="));
	switch (table_below(r, 6))
	{
	case 0:
	case 1:
		txt_columns_layout(c, ld_view_i32_make(natural, count), available, minimum, scale, fill,
		                   dd_view_u8_make(fixed, count));
		txt_str_out_byte(out, '-');
		break;
	case 2:
	{
		const int32_t column = (int32_t)table_below(r, count);
		const int32_t width = (int32_t)table_below(r, 451) - 50;
		txt_str_out_byte(out, txt_columns_resize(c, column, width) ? '1' : '0');
		break;
	}
	case 3: txt_str_out_byte(out, txt_columns_fit(c, (int32_t)table_below(r, count)) ? '1' : '0'); break;
	case 4:
		txt_columns_reset(c);
		txt_str_out_byte(out, '-');
		break;
	default:
	{
		double before[9];
		const size_t n = table_below(r, 9);
		for (size_t i = 0; i < n; ++i)
		{
			before[i] = (double)table_below(r, 300);
		}
		txt_columns_restore(c, (dd_view_f64){before, n});
		txt_str_out_byte(out, '-');
		break;
	}
	}

	const dd_view_i32 widths = txt_columns_widths(c);
	txt_str_out_add(out, table_cstr(";w="));
	table_add_i32s(out, widths);
	txt_str_out_add(out, table_cstr(";n="));
	table_add_i32s(out, txt_columns_natural(c));
	txt_str_out_add(out, table_cstr(";u="));
	for (size_t i = 0; i < widths.len; ++i)
	{
		txt_str_out_byte(out, txt_columns_user_sized(c, (int32_t)i) ? '1' : '0');
	}
	txt_str_out_add(out, table_cstr(";m="));
	for (size_t i = 0; i < widths.len; ++i)
	{
		if (i != 0)
		{
			txt_str_out_byte(out, ',');
		}
		table_add_int(out, txt_columns_maximum(c, (int32_t)i));
	}

	ld_rect row;
	row.left = (int32_t)table_below(r, 20);
	row.top = (int32_t)table_below(r, 20);
	row.right = (int32_t)table_below(r, 400);
	row.bottom = (int32_t)table_below(r, 30);
	ld_point point;
	point.x = (int32_t)table_below(r, 420) - 10;
	point.y = (int32_t)table_below(r, 40);
	const int32_t gap = (int32_t)table_below(r, 4);
	const int32_t grip = (int32_t)table_below(r, 7);
	txt_str_out_add(out, table_cstr(";d="));
	table_add_int(out, txt_columns_divider_at(c, point, row, gap, grip));
	txt_str_out_add(out, table_cstr(";b="));
	if (widths.len != 0)
	{
		const int32_t column = (int32_t)table_below(r, widths.len);
		table_add_rect(out, txt_columns_divider_bounds(c, column, row, gap, grip));
	}
	else
	{
		txt_str_out_byte(out, '-');
	}
	txt_str_out_byte(out, '\n');
}

/* One step of a drag replay: "r=<the result of a begin, update or cancel, 0 or 1, or ->;a=<active>;w=<widths>" and a
   line feed. */
static void table_drag_step(table_rng* r, txt_columns* c, txt_resize* drag, const size_t count, txt_str_out* out)
{
	const int32_t column = (int32_t)table_below(r, count);
	const int32_t x = (int32_t)table_below(r, 500) - 20;
	txt_str_out_add(out, table_cstr("r="));
	switch (table_below(r, 5))
	{
	case 0: txt_str_out_byte(out, txt_resize_begin(drag, c, column, x) ? '1' : '0'); break;
	case 1: txt_str_out_byte(out, txt_resize_update(drag, c, x) ? '1' : '0'); break;
	case 2:
		txt_resize_finish(drag);
		txt_str_out_byte(out, '-');
		break;
	case 3: txt_str_out_byte(out, txt_resize_cancel(drag, c) ? '1' : '0'); break;
	default: txt_str_out_byte(out, '-'); break;
	}
	txt_str_out_add(out, table_cstr(";a="));
	txt_str_out_byte(out, txt_resize_active(drag) ? '1' : '0');
	txt_str_out_add(out, table_cstr(";w="));
	table_add_i32s(out, txt_columns_widths(c));
	txt_str_out_byte(out, '\n');
}

/* The hash of a replay of seed: 120 columns steps, or 80 drag steps over columns laid out once. */
static uint64_t table_replay(dd_test* t, const bool drags, const uint64_t seed)
{
	static table_columns under;
	static uint8_t step_text[4096];
	table_rng r = {seed * UINT64_C(0x9e3779b97f4a7c15) + 1};
	txt_columns* c = table_columns_make(t, &under, drags ? 6 : 8);
	if (c == NULL)
	{
		return 0;
	}
	uint64_t hash = UINT64_C(0xcbf29ce484222325);
	double before[6] = {0};
	txt_resize drag;
	txt_resize_init(&drag, (dd_slice_f64){before, 6});
	size_t count = 0;
	if (drags)
	{
		int32_t natural[6];
		count = 2 + table_below(&r, 5);
		for (size_t i = 0; i < count; ++i)
		{
			natural[i] = 10 + (int32_t)table_below(&r, 120);
		}
		txt_columns_layout(c, ld_view_i32_make(natural, count), 300, 20, 1.0, true, table_no_fixed);
	}
	const size_t steps = drags ? 80 : 120;
	for (size_t step = 0; step < steps; ++step)
	{
		txt_str_out out = txt_str_out_make(dd_slice_u8_make(step_text, sizeof step_text));
		if (drags)
		{
			table_drag_step(&r, c, &drag, count, &out);
		}
		else
		{
			table_columns_step(&r, c, &out);
		}
		if (!txt_str_out_fits(&out))
		{
			return 0;
		}
		hash = table_fnv1a(hash, txt_str_out_text(&out));
	}
	return hash;
}

/* ---- The golden file ---------------------------------------------------------------------------------------- */

/* A golden field of integers joined by commas, "-" for none. */
typedef struct table_ints
{
	int32_t v[64];
	size_t len;
	bool ok;
} table_ints;

static table_ints table_ints_read(const dd_string field)
{
	table_ints ints;
	ints.len = 0;
	ints.ok = true;
	if (field.len == 1 && field.p[0] == '-')
	{
		return ints;
	}
	size_t at = 0;
	while (ints.ok && at < field.len)
	{
		size_t end = at;
		while (end < field.len && field.p[end] != ',')
		{
			++end;
		}
		ints.ok = end > at && ints.len < sizeof ints.v / sizeof ints.v[0];
		if (ints.ok)
		{
			ints.v[ints.len++] = (int32_t)txt_golden_i64(dd_string_make(field.p + at, end - at));
		}
		at = end + 1;
	}
	return ints;
}

static bool table_ints_same(const table_ints* a, const dd_view_i32 b)
{
	return a->ok && a->len == b.len && (a->len == 0 || memcmp(a->v, b.p, a->len * sizeof a->v[0]) == 0);
}

/* A golden list of texts: "-" for none, else items "=<hex>" joined by commas, compared with cells. */
static bool table_list_same(const dd_string field, const dd_view_string cells)
{
	static uint8_t bytes[1024];
	if (field.len == 1 && field.p[0] == '-')
	{
		return cells.len == 0;
	}
	size_t at = 0;
	size_t index = 0;
	while (at < field.len)
	{
		size_t end = at;
		while (end < field.len && field.p[end] != ',')
		{
			++end;
		}
		size_t len = 0;
		if (end == at || field.p[at] != '=' || index >= cells.len ||
		    !txt_golden_hex(dd_string_make(field.p + at + 1, end - at - 1), dd_slice_u8_make(bytes, sizeof bytes),
		                    &len) ||
		    cells.p[index].len != len || (len != 0 && memcmp(cells.p[index].p, bytes, len) != 0))
		{
			return false;
		}
		++index;
		at = end + 1;
	}
	return index == cells.len;
}

static dd_string table_hex_field(dd_string* record, const dd_slice_u8 storage, bool* ok)
{
	size_t len = 0;
	if (!txt_golden_hex(txt_golden_field(record), storage, &len))
	{
		*ok = false;
	}
	return dd_string_make(storage.p, len);
}

static bool table_csv_has_post_quote_ws(const dd_string line)
{
	size_t pos = 0;
	while (pos < line.len)
	{
		if (line.p[pos] == '"')
		{
			size_t end = pos + 1;
			while (end < line.len)
			{
				if (line.p[end] == '"')
				{
					if (end + 1 < line.len && line.p[end + 1] == '"')
					{
						end += 2;
						continue;
					}
					break;
				}
				end++;
			}
			pos = end < line.len ? end + 1 : end;
			if (pos < line.len && (line.p[pos] == ' ' || line.p[pos] == '\t'))
			{
				return true;
			}
			if (pos < line.len && line.p[pos] == ',')
			{
				pos++;
			}
		}
		else
		{
			while (pos < line.len && line.p[pos] != ',')
			{
				pos++;
			}
			if (pos < line.len)
			{
				pos++;
			}
		}
	}
	return false;
}

static bool table_check_split(dd_string* record, bool* ok)
{
	static uint8_t line_bytes[512];
	static uint8_t storage[512];
	static dd_string cells[513];
	const dd_string line = table_hex_field(record, dd_slice_u8_make(line_bytes, sizeof line_bytes), ok);
	const bool post_quote_ws = table_csv_has_post_quote_ws(line);
	bool same = true;
	size_t count = 0;
	same = txt_split_pipe_cells(line, ld_slice_string_make(cells, line.len + 1), &count) == DD_OK &&
	       table_list_same(txt_golden_field(record), ld_view_string_make(cells, count));
	const dd_string csv_raw = txt_golden_field(record);
	const dd_string csv_unesc = txt_golden_field(record);
	same = txt_split_csv_cells(line, ld_slice_string_make(cells, line.len + 1), dd_slice_u8_make(NULL, 0), false,
	                           &count) == DD_OK &&
	       (post_quote_ws || table_list_same(csv_raw, ld_view_string_make(cells, count))) && same;
	same = txt_split_csv_cells(line, ld_slice_string_make(cells, line.len + 1), dd_slice_u8_make(storage, line.len),
	                           true, &count) == DD_OK &&
	       (post_quote_ws || table_list_same(csv_unesc, ld_view_string_make(cells, count))) && same;
	return same;
}

static bool table_check_fit(dd_string* record, bool* ok)
{
	static uint8_t text_bytes[512];
	static uint8_t fitted_bytes[512];
	static uint8_t storage[1024];
	static dd_string lines[513];
	const dd_string text = table_hex_field(record, dd_slice_u8_make(text_bytes, sizeof text_bytes), ok);
	const int32_t width = (int32_t)txt_golden_i64(txt_golden_field(record));
	const dd_string fitted = table_hex_field(record, dd_slice_u8_make(fitted_bytes, sizeof fitted_bytes), ok);
	const dd_string wrapped = txt_golden_field(record);
	const int32_t widest = (int32_t)txt_golden_i64(txt_golden_field(record));
	dd_string out = {NULL, 0};
	size_t count = 0;
	const bool fit = txt_fit_text(&table_grid, text, width, dd_slice_u8_make(storage, sizeof storage), &out) == DD_OK &&
	                 out.len == fitted.len && (out.len == 0 || memcmp(out.p, fitted.p, out.len) == 0);
	const bool wrap = txt_wrap_words(&table_grid, text, width, dd_slice_u8_make(storage, sizeof storage),
	                                 ld_slice_string_make(lines, text.len + 1), &count) == DD_OK &&
	                  table_list_same(wrapped, ld_view_string_make(lines, count));
	return fit && wrap && txt_widest_word(&table_grid, text) == widest;
}

static int32_t table_cell_advance(void* ctx, const dd_string text, const size_t i, const int32_t col)
{
	(void)ctx;
	(void)col;
	return (text.p[i] & 0xC0) == 0x80 ? 0 : 1;
}

static bool table_check_breaks(dd_string* record, bool* ok)
{
	static uint8_t text_bytes[512];
	static int32_t breaks[512];
	const dd_string text = table_hex_field(record, dd_slice_u8_make(text_bytes, sizeof text_bytes), ok);
	const int32_t max = (int32_t)txt_golden_i64(txt_golden_field(record));
	const table_ints expected = table_ints_read(txt_golden_field(record));
	const size_t rows = (size_t)txt_golden_u64(txt_golden_field(record));
	const table_ints row_breaks = table_ints_read(txt_golden_field(record));
	size_t count = 0;
	bool same = txt_word_breaks(text, max, table_cell_advance, NULL, ld_slice_i32_make(breaks, text.len), &count) ==
	                DD_OK &&
	            table_ints_same(&expected, ld_view_i32_make(breaks, count));
	size_t break_count = 0;
	same = same && txt_cell_visual_rows(text, max, ld_slice_i32_make(breaks, text.len), &break_count) == rows;
	return same && (rows <= 1 || table_ints_same(&row_breaks, ld_view_i32_make(breaks, break_count)));
}

/* A table of natural widths sized in avail cells, in storage of the suite's. */
static txt_table* table_sized(const table_ints* natural, const int32_t avail)
{
	static uint64_t words[512];
	static txt_table table;
	if (txt_table_bytes(6) > sizeof words)
	{
		return NULL;
	}
	txt_table_init(&table, dd_slice_u8_make((uint8_t*)words, sizeof words), 6);
	txt_table_set_widths(&table, ld_view_i32_make(natural->v, natural->len));
	txt_table_size(&table, avail);
	return &table;
}

static bool table_check_header(dd_string* record)
{
	const table_ints natural = table_ints_read(txt_golden_field(record));
	const int32_t avail = (int32_t)txt_golden_i64(txt_golden_field(record));
	const int32_t left = (int32_t)txt_golden_i64(txt_golden_field(record));
	const int32_t top = (int32_t)txt_golden_i64(txt_golden_field(record));
	const int32_t char_width = (int32_t)txt_golden_i64(txt_golden_field(record));
	const int32_t height = (int32_t)txt_golden_i64(txt_golden_field(record));
	const table_ints band_expected = table_ints_read(txt_golden_field(record));
	const table_ints probes = table_ints_read(txt_golden_field(record));
	const txt_table* table = table_sized(&natural, avail);
	if (!natural.ok || table == NULL || !probes.ok || probes.len % 3 != 0)
	{
		return false;
	}
	const ld_rect band = txt_table_header_band(table, left, top, char_width, height);
	const int32_t edges[4] = {band.left, band.top, band.right, band.bottom};
	bool same = table_ints_same(&band_expected, ld_view_i32_make(edges, 4));
	for (size_t k = 0; same && k < probes.len; k += 3)
	{
		const ld_point point = {probes.v[k], probes.v[k + 1]};
		same = txt_table_divider_at(table, point, band, char_width) == probes.v[k + 2];
	}
	return same;
}

/* One record: whether the library's answer is the golden one. */
static bool table_check(dd_test* t, const dd_string tag, dd_string* record, bool* ok)
{
	static uint8_t bytes[512];
	static uint8_t trimmed[512];
	if (txt_golden_is(tag, "columns") || txt_golden_is(tag, "drags"))
	{
		const uint64_t seed = txt_golden_u64(txt_golden_field(record));
		return table_replay(t, txt_golden_is(tag, "drags"), seed) == txt_golden_x64(txt_golden_field(record));
	}
	if (txt_golden_is(tag, "split"))
	{
		return table_check_split(record, ok);
	}
	if (txt_golden_is(tag, "cap"))
	{
		table_ints widths = table_ints_read(txt_golden_field(record));
		const int32_t avail = (int32_t)txt_golden_i64(txt_golden_field(record));
		const table_ints expected = table_ints_read(txt_golden_field(record));
		int32_t order[64];
		return widths.ok &&
		       txt_cap_col_widths(ld_slice_i32_make(widths.v, widths.len), avail,
		                          ld_slice_i32_make(order, widths.len)) == DD_OK &&
		       table_ints_same(&expected, ld_view_i32_make(widths.v, widths.len));
	}
	if (txt_golden_is(tag, "align"))
	{
		const dd_string text = table_hex_field(record, dd_slice_u8_make(bytes, sizeof bytes), ok);
		return txt_is_right_align_cell(text) == (txt_golden_u64(txt_golden_field(record)) != 0);
	}
	if (txt_golden_is(tag, "fit"))
	{
		return table_check_fit(record, ok);
	}
	if (txt_golden_is(tag, "breaks"))
	{
		return table_check_breaks(record, ok);
	}
	if (txt_golden_is(tag, "table"))
	{
		const table_ints natural = table_ints_read(txt_golden_field(record));
		const int32_t avail = (int32_t)txt_golden_i64(txt_golden_field(record));
		const table_ints expected = table_ints_read(txt_golden_field(record));
		const txt_table* table = table_sized(&natural, avail);
		return natural.ok && table != NULL && table_ints_same(&expected, txt_table_widths(table));
	}
	if (txt_golden_is(tag, "header"))
	{
		return table_check_header(record);
	}
	if (txt_golden_is(tag, "codepoints"))
	{
		const dd_string text = table_hex_field(record, dd_slice_u8_make(bytes, sizeof bytes), ok);
		return txt_cell_codepoints(text) == txt_golden_u64(txt_golden_field(record));
	}
	if (txt_golden_is(tag, "trim"))
	{
		const dd_string text = table_hex_field(record, dd_slice_u8_make(bytes, sizeof bytes), ok);
		const dd_string want = table_hex_field(record, dd_slice_u8_make(trimmed, sizeof trimmed), ok);
		const dd_string got = txt_trim_cell(text);
		return got.len == want.len && (got.len == 0 || memcmp(got.p, want.p, got.len) == 0);
	}
	*ok = false;
	return false;
}

/* Each record of golden/text_table.txt is one answer of an earlier implementation's table layout, but for the
   codepoints counts of malformed text, which decodes strictly: tools/text/ref_text.py answers those, and agrees with
   the earlier answers on the well-formed ones; and for points on a band's right or bottom edge, which the earlier
   implementation answers once its rectangles are half-open, as base's now are. Text is in hex, lists of integers joined by commas and lists of texts
   "=<hex>" items joined by commas, "-" for an empty list:
     columns|drags <seed> <the replay's hash>
     split <line> <pipe cells> <CSV cells> <unescaped CSV cells>
     cap <widths> <available cells> <capped widths>        align <text> <0|1>
     fit <text> <width> <fitted text> <wrapped lines> <widest word>
     breaks <text> <cells> <breaks> <visual rows> <row breaks, or - for one row>
     table <content widths> <available cells> <widths>
     header <content widths> <available cells> <left> <top> <cell width> <height> <band edges> <x,y,divider ...>
     codepoints <bytes> <count>                            trim <cell> <trimmed> */
static void the_corpora_and_replays_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_table.txt", &g))
	{
		return;
	}
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string line = record;
		const dd_string tag = txt_golden_field(&record);
		bool ok = true;
		const bool same = table_check(t, tag, &record, &ok);
		if (!ok || !same)
		{
			char what[300];
			(void)snprintf(what, sizeof what, "%s: %.*s", ok ? "differs" : "malformed",
			               (int)(line.len < 240 ? line.len : 240), (const char*)line.p);
			txt_diff_note(&diff, what);
		}
	}
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

static void csv_post_quote_whitespace_and_edge_guards(dd_test* t)
{
	dd_string cells[16];
	uint8_t storage[64];
	size_t count = 0;
	DD_EXPECT_OK(t, txt_split_csv_cells(table_cstr("\"a\" ,b"), ld_slice_string_make(cells, 16),
	                                    dd_slice_u8_make(storage, sizeof storage), true, &count));
	if (DD_EXPECT_EQ_U64(t, 2, count))
	{
		DD_EXPECT_STR(t, "a", cells[0]);
		DD_EXPECT_STR(t, "b", cells[1]);
	}

	DD_EXPECT_OK(t, txt_split_csv_cells(table_cstr("\"a\"  \t "), ld_slice_string_make(cells, 16),
	                                    dd_slice_u8_make(storage, sizeof storage), true, &count));
	if (DD_EXPECT_EQ_U64(t, 1, count))
	{
		DD_EXPECT_STR(t, "a", cells[0]);
	}

	table_columns col_buf;
	txt_columns* c = table_columns_make(t, &col_buf, 4);
	if (c != NULL)
	{
		const int32_t nat[2] = {50, 50};
		txt_columns_layout(c, ld_view_i32_make(nat, 2), 100, 10, 1.0, true, table_no_fixed);
		const ld_rect empty_band = {10, 10, 10, 20};
		const ld_point pt = {10, 15};
		DD_EXPECT_EQ_I64(t, -1, txt_columns_divider_at(c, pt, empty_band, 0, 4));
	}

	int32_t breaks[16];
	count = 99;
	DD_EXPECT_OK(t, txt_word_breaks(table_cstr("hello world"), 0, table_cell_advance, NULL,
	                                ld_slice_i32_make(breaks, 16), &count));
	DD_EXPECT_EQ_U64(t, 0, count);

	DD_EXPECT_EQ_U64(t, SIZE_MAX, txt_columns_bytes(SIZE_MAX));
	DD_EXPECT_EQ_U64(t, SIZE_MAX, txt_table_bytes(SIZE_MAX));
}

static const dd_test_case table_cases[] = {
	{"cells_are_split_and_trimmed", cells_are_split_and_trimmed},
	{"a_split_with_too_few_cells_says_how_many", a_split_with_too_few_cells_says_how_many},
	{"columns_are_classified_and_capped", columns_are_classified_and_capped},
	{"widths_come_from_the_host", widths_come_from_the_host},
	{"shared_columns_resize", shared_columns_resize},
	{"a_column_drag_is_captured_and_cancelled", a_column_drag_is_captured_and_cancelled},
	{"cell_text_is_fitted_with_an_ellipsis", cell_text_is_fitted_with_an_ellipsis},
	{"a_name_is_wrapped_at_its_words", a_name_is_wrapped_at_its_words},
	{"a_wrap_with_too_few_lines_says_how_many", a_wrap_with_too_few_lines_says_how_many},
	{"csv_post_quote_whitespace_and_edge_guards", csv_post_quote_whitespace_and_edge_guards},
	{"the_corpora_and_replays_match_the_golden_file", the_corpora_and_replays_match_the_golden_file},
};

const dd_test_suite txt_table_suite = {"text.table", table_cases, sizeof table_cases / sizeof table_cases[0]};

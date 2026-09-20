// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the table cell and text-fitting suite. Cases by hand on the grid of 8 units a code point, DD_TOO_SMALL
// contracts, and golden checks for split, trim, and fit in golden/text_table.txt.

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
}

/* ---- The golden file ---------------------------------------------------------------------------------------- */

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
	const dd_string text = table_hex_field(record, dd_slice_u8_make(text_bytes, sizeof text_bytes), ok);
	const int32_t width = (int32_t)txt_golden_i64(txt_golden_field(record));
	const dd_string fitted = table_hex_field(record, dd_slice_u8_make(fitted_bytes, sizeof fitted_bytes), ok);
	dd_string out = {NULL, 0};
	return txt_fit_text(&table_grid, text, width, dd_slice_u8_make(storage, sizeof storage), &out) == DD_OK &&
	       out.len == fitted.len && (out.len == 0 || memcmp(out.p, fitted.p, out.len) == 0);
}

static bool table_check(const dd_string tag, dd_string* record, bool* ok)
{
	static uint8_t bytes[512];
	static uint8_t trimmed[512];
	if (txt_golden_is(tag, "split"))
	{
		return table_check_split(record, ok);
	}
	if (txt_golden_is(tag, "fit"))
	{
		return table_check_fit(record, ok);
	}
	if (txt_golden_is(tag, "trim"))
	{
		const dd_string text = table_hex_field(record, dd_slice_u8_make(bytes, sizeof bytes), ok);
		const dd_string want = table_hex_field(record, dd_slice_u8_make(trimmed, sizeof trimmed), ok);
		const dd_string got = txt_trim_cell(text);
		return got.len == want.len && (got.len == 0 || memcmp(got.p, want.p, got.len) == 0);
	}
	return true;
}

static void the_corpora_match_the_golden_file(dd_test* t)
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
		const bool same = table_check(tag, &record, &ok);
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

static const dd_test_case table_cases[] = {
	{"cells_are_split_and_trimmed", cells_are_split_and_trimmed},
	{"a_split_with_too_few_cells_says_how_many", a_split_with_too_few_cells_says_how_many},
	{"cell_text_is_fitted_with_an_ellipsis", cell_text_is_fitted_with_an_ellipsis},
	{"csv_post_quote_whitespace_and_edge_guards", csv_post_quote_whitespace_and_edge_guards},
	{"the_corpora_match_the_golden_file", the_corpora_match_the_golden_file},
};

const dd_test_suite txt_table_suite = {"text.table", table_cases, sizeof table_cases / sizeof table_cases[0]};

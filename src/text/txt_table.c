// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: table layout - columns and their widths, the drag that changes them, table sizing, the cells of pipe and CSV
// rows, numeric alignment, the caps and fitting of widths, and the word breaks a cell wraps at.

#include "libdesktop/text/table.h"
#include "libdesktop/text/utf.h"

#include <string.h>

// The columns of a table keep their storage in one block, in the order the sizes below give, so the widths, the
// content widths and the drag's scratch all sit in the storage the caller made for them.

static const size_t tbl_columns_per_entry = 25; /* 8 user, 8 before, 4 natural, 4 widths, 1 fixed */

size_t txt_columns_bytes(const size_t capacity)
{
	size_t total = 0;
	return dd_mul_size(capacity, tbl_columns_per_entry, &total) ? total : SIZE_MAX;
}

/* The doubles at offset. The storage is 8-aligned, which txt_columns_init checks, and each of its regions is only ever
   stored to and read as its one type, so no double is read from bytes stored as anything else. */
static double* tbl_f64(const dd_slice_u8 storage, const size_t offset)
{
	// cppcheck-suppress invalidPointerCast ; the storage is the caller's, made for these doubles, as above
	return (double*)(storage.p + offset);
}

void txt_columns_init(txt_columns* c, const dd_slice_u8 storage, const size_t capacity)
{
	const size_t need = txt_columns_bytes(capacity);
	LD_CHECK(c != NULL && need != SIZE_MAX && storage.len >= need);
	LD_CHECK(capacity == 0 || ((uintptr_t)storage.p % 8) == 0);
	c->capacity = capacity;
	c->user = (dd_slice_f64){tbl_f64(storage, 0), capacity};
	c->before = (dd_slice_f64){tbl_f64(storage, capacity * 8), capacity};
	c->natural = (dd_slice_i32){(int32_t*)(storage.p + capacity * 16), capacity};
	c->widths = (dd_slice_i32){(int32_t*)(storage.p + capacity * 20), capacity};
	c->fixed = (dd_slice_u8){storage.p + capacity * 24, capacity};
	c->count = 0;
	c->user_count = 0;
	c->available = 0;
	c->minimum = 1;
	c->scale = 1.0;
	c->fill = true;
}

// Rounds half away from zero, without the C library's math functions.
static int32_t tbl_round(const double v)
{
	if (v >= (double)INT32_MAX)
	{
		return INT32_MAX;
	}
	if (v <= (double)INT32_MIN)
	{
		return INT32_MIN;
	}
	if (!(v >= (double)INT32_MIN))
	{
		return 0;
	}
	const int64_t whole_i = (int64_t)v;
	const double fraction = v - (double)whole_i;
	int64_t r = whole_i;
	if (fraction >= 0.5)
	{
		r++;
	}
	else if (fraction <= -0.5)
	{
		r--;
	}
	if (r > INT32_MAX)
	{
		return INT32_MAX;
	}
	if (r < INT32_MIN)
	{
		return INT32_MIN;
	}
	return (int32_t)r;
}

static bool tbl_user_sized(const txt_columns* c, const size_t i)
{
	return i < c->user_count && c->user.p[i] > 0.0;
}

static void tbl_user_resize(txt_columns* c, const size_t n)
{
	for (size_t i = c->user_count; i < n; ++i)
	{
		c->user.p[i] = 0.0;
	}
	c->user_count = n;
}

static void tbl_arrange(txt_columns* c)
{
	const size_t n = c->count;
	int64_t total = 0;
	int64_t fixed = 0;
	for (size_t i = 0; i < n; ++i)
	{
		const bool sized = tbl_user_sized(c, i);
		const int32_t width = sized ? tbl_round(c->user.p[i] * c->scale) : c->natural.p[i];
		c->widths.p[i] = width < 0 ? 0 : width;
		total += c->widths.p[i];
		if (c->fixed.p[i] || sized)
		{
			fixed += c->widths.p[i];
		}
	}

	if (total > c->available)
	{
		const bool all = fixed >= c->available;
		const int64_t budget = all ? c->available : (int64_t)c->available - fixed;
		const int64_t denominator = all ? total : total - fixed;
		int64_t consumed = 0;
		int64_t assigned = 0;
		for (size_t i = 0; i < n; ++i)
		{
			if (!all && (c->fixed.p[i] || tbl_user_sized(c, i)))
			{
				continue;
			}
			consumed += c->widths.p[i];
			const int64_t end = denominator > 0 ? consumed * budget / denominator : 0;
			c->widths.p[i] = (int32_t)(end - assigned);
			assigned = end;
		}
	}

	if (c->fill && n != 0)
	{
		int64_t others = 0;
		for (size_t i = 0; i + 1 < n; ++i)
		{
			others += c->widths.p[i];
		}
		const int64_t rest = (int64_t)c->available - others;
		c->widths.p[n - 1] = rest < 0 ? 0 : (int32_t)rest;
	}
}

void txt_columns_layout(txt_columns* c, const dd_view_i32 natural, const int32_t available, const int32_t minimum,
                        const double scale, const bool fill, const dd_view_u8 fixed)
{
	LD_CHECK(natural.len <= c->capacity);
	for (size_t i = 0; i < natural.len; ++i)
	{
		c->natural.p[i] = natural.p[i];
	}
	c->count = natural.len;
	if (natural.len != 0)
	{
		tbl_user_resize(c, natural.len);
	}
	for (size_t i = 0; i < natural.len; ++i)
	{
		c->fixed.p[i] = 0;
	}
	const size_t kept = fixed.len < natural.len ? fixed.len : natural.len;
	for (size_t i = 0; i < kept; ++i)
	{
		c->fixed.p[i] = fixed.p[i];
	}
	c->available = available < 0 ? 0 : available;
	c->minimum = minimum < 1 ? 1 : minimum;
	c->scale = scale > 0.0 ? scale : 1.0;
	c->fill = fill;
	tbl_arrange(c);
}

dd_view_i32 txt_columns_widths(const txt_columns* c)
{
	return (dd_view_i32){c->widths.p, c->count};
}

dd_view_i32 txt_columns_natural(const txt_columns* c)
{
	return (dd_view_i32){c->natural.p, c->count};
}

dd_view_f64 txt_columns_user(const txt_columns* c)
{
	return (dd_view_f64){c->user.p, c->user_count};
}

bool txt_columns_user_sized(const txt_columns* c, const int32_t column)
{
	return column >= 0 && (size_t)column < c->user_count && c->user.p[column] > 0.0;
}

int32_t txt_columns_maximum(const txt_columns* c, const int32_t column)
{
	const int32_t n = (int32_t)c->count;
	if (column < 0 || column >= n - 1)
	{
		return 0;
	}
	const int32_t last = n - 1;
	int32_t taken = 0;
	for (int32_t i = 0; i < n; ++i)
	{
		if (i == column)
		{
			continue;
		}
		if (i < column || txt_columns_user_sized(c, i))
		{
			taken += c->widths.p[i];
		}
		else if (c->fixed.p[i])
		{
			// A filled last column gives back what filling gave it, down to what it holds when it may not shrink.
			taken += i == last && c->fill ? (c->widths.p[i] < c->natural.p[i] ? c->widths.p[i] : c->natural.p[i])
			                              : c->widths.p[i];
		}
		else
		{
			taken += c->widths.p[i] < c->minimum ? c->widths.p[i] : c->minimum;
		}
	}
	const int32_t room = c->available - taken;
	return room < 0 ? 0 : room;
}

bool txt_columns_resize(txt_columns* c, const int32_t column, const int32_t width)
{
	const int32_t n = (int32_t)c->count;
	if (column < 0 || column >= n - 1)
	{
		return false;
	}

	const size_t kept = c->user_count;
	for (size_t i = 0; i < kept; ++i)
	{
		c->before.p[i] = c->user.p[i];
	}
	const dd_view_f64 before = {c->before.p, kept};

	for (int32_t i = 0; i < column; ++i)
	{
		if (!txt_columns_user_sized(c, i))
		{
			c->user.p[i] = (double)c->widths.p[i] / c->scale;
		}
	}
	const int32_t max = txt_columns_maximum(c, column);
	const int32_t low = c->minimum < max ? c->minimum : max;
	int32_t clamped = width;
	if (clamped < low)
	{
		clamped = low;
	}
	if (clamped > max)
	{
		clamped = max;
	}
	c->user.p[column] = (double)clamped / c->scale;
	tbl_arrange(c);

	if (before.len != c->user_count)
	{
		return true;
	}
	for (size_t i = 0; i < before.len; ++i)
	{
		if (before.p[i] != c->user.p[i])
		{
			return true;
		}
	}
	return false;
}

bool txt_columns_fit(txt_columns* c, const int32_t column)
{
	return column >= 0 && (size_t)column < c->count && txt_columns_resize(c, column, c->natural.p[column]);
}

void txt_columns_restore(txt_columns* c, const dd_view_f64 before)
{
	// The saved widths are resized to the column count when there are columns, so they may be cut short.
	const size_t n = c->count != 0 ? c->count : before.len;
	LD_CHECK(n <= c->capacity);
	for (size_t i = 0; i < n; ++i)
	{
		c->user.p[i] = i < before.len ? before.p[i] : 0.0;
	}
	c->user_count = n;
	tbl_arrange(c);
}

void txt_columns_reset(txt_columns* c)
{
	for (size_t i = 0; i < c->count; ++i)
	{
		c->user.p[i] = 0.0;
	}
	c->user_count = c->count;
	tbl_arrange(c);
}

ld_rect txt_columns_divider_bounds(const txt_columns* c, const int32_t column, const ld_rect band, const int32_t gap,
                                   const int32_t grip)
{
	const int32_t n = (int32_t)c->count;
	const ld_rect none = {0, 0, 0, 0};
	if (column < 0 || column >= n - 1 || ld_rect_is_empty(band))
	{
		return none;
	}

	int32_t sum = 0;
	for (int32_t i = 0; i <= column; ++i)
	{
		sum += c->widths.p[i];
	}
	const int32_t x = band.left + sum + column * gap + gap / 2;
	const int32_t half = grip < 1 ? 1 : grip;
	const ld_rect around = {x - half, band.top, x + half, band.bottom};
	return ld_rect_intersect(around, band);
}

int32_t txt_columns_divider_at(const txt_columns* c, const ld_point point, const ld_rect band, const int32_t gap,
                               const int32_t grip)
{
	if (ld_rect_is_empty(band) || !ld_rect_contains(band, point))
	{
		return -1;
	}
	const int32_t n = (int32_t)c->count;
	const int32_t half = grip < 1 ? 1 : grip;
	int64_t sum = 0;
	for (int32_t i = 0; i < n - 1; ++i)
	{
		sum += c->widths.p[i];
		const int64_t x64 = (int64_t)band.left + sum + (int64_t)i * gap + gap / 2;
		const int64_t lo = x64 - half;
		const int64_t hi = x64 + half;
		const ld_rect around = {
			lo < INT32_MIN ? INT32_MIN : (lo > INT32_MAX ? INT32_MAX : (int32_t)lo),
			band.top,
			hi < INT32_MIN ? INT32_MIN : (hi > INT32_MAX ? INT32_MAX : (int32_t)hi),
			band.bottom,
		};
		const ld_rect bounds = ld_rect_intersect(around, band);
		if (!ld_rect_is_empty(bounds) && ld_rect_contains(bounds, point))
		{
			return i;
		}
	}
	return -1;
}

void txt_resize_init(txt_resize* r, const dd_slice_f64 before)
{
	r->column = -1;
	r->start_x = 0;
	r->start_width = 0;
	r->before = before;
	r->before_count = 0;
}

bool txt_resize_active(const txt_resize* r)
{
	return r->column >= 0;
}

bool txt_resize_begin(txt_resize* r, const txt_columns* c, const int32_t column, const int32_t x)
{
	const int32_t n = (int32_t)c->count;
	if (txt_resize_active(r) || column < 0 || column >= n - 1)
	{
		return false;
	}
	LD_CHECK(c->user_count <= r->before.len);
	r->column = column;
	r->start_x = x;
	r->start_width = c->widths.p[column];
	for (size_t i = 0; i < c->user_count; ++i)
	{
		r->before.p[i] = c->user.p[i];
	}
	r->before_count = c->user_count;
	return true;
}

bool txt_resize_update(txt_resize* r, txt_columns* c, const int32_t x)
{
	if (!txt_resize_active(r))
	{
		return false;
	}
	if (x == r->start_x)
	{
		bool same = c->user_count == r->before_count;
		for (size_t i = 0; same && i < r->before_count; ++i)
		{
			same = c->user.p[i] == r->before.p[i];
		}
		if (same)
		{
			return false;
		}
	}
	return txt_columns_resize(c, r->column, r->start_width + x - r->start_x);
}

void txt_resize_finish(txt_resize* r)
{
	r->column = -1;
}

bool txt_resize_cancel(txt_resize* r, txt_columns* c)
{
	if (!txt_resize_active(r))
	{
		return false;
	}
	const dd_view_f64 before = {r->before.p, r->before_count};
	txt_columns_restore(c, before);
	txt_resize_finish(r);
	return true;
}

// ---- Tables ---------------------------------------------------------------------------------------------------------

size_t txt_table_bytes(const size_t capacity)
{
	size_t own = 0;
	size_t total = 0;
	if (!dd_mul_size(capacity, 8, &own))
	{
		return SIZE_MAX;
	}
	const size_t cols = txt_columns_bytes(capacity);
	if (cols == SIZE_MAX || !dd_add_size(own, cols, &total))
	{
		return SIZE_MAX;
	}
	return total;
}

void txt_table_init(txt_table* t, const dd_slice_u8 storage, const size_t capacity)
{
	const size_t need = txt_table_bytes(capacity);
	LD_CHECK(t != NULL && need != SIZE_MAX && storage.len >= need);
	LD_CHECK(capacity == 0 || ((uintptr_t)storage.p % 8) == 0);
	t->start_line = -1;
	t->end_line = -1;
	t->separator_line = -1;
	t->col_widths = (dd_slice_i32){(int32_t*)storage.p, capacity};
	t->order = (dd_slice_i32){(int32_t*)(storage.p + capacity * 4), capacity};
	const dd_slice_u8 columns = {storage.p + capacity * 8, txt_columns_bytes(capacity)};
	txt_columns_init(&t->sizing, columns, capacity);
	t->count = 0;
}

void txt_table_set_widths(txt_table* t, const dd_view_i32 widths)
{
	LD_CHECK(widths.len <= t->col_widths.len);
	for (size_t i = 0; i < widths.len; ++i)
	{
		t->col_widths.p[i] = widths.p[i];
	}
	t->count = widths.len;
}

dd_view_i32 txt_table_widths(const txt_table* t)
{
	return (dd_view_i32){t->col_widths.p, t->count};
}

txt_columns* txt_table_sizing(txt_table* t)
{
	return &t->sizing;
}

void txt_table_size(txt_table* t, const int32_t available_columns)
{
	for (size_t i = 0; i < t->count; ++i)
	{
		if (t->col_widths.p[i] < 1)
		{
			t->col_widths.p[i] = 1;
		}
	}
	const dd_slice_i32 widths = {t->col_widths.p, t->count};
	const dd_status status = txt_cap_col_widths(widths, available_columns, t->order);
	LD_CHECK(status == DD_OK);

	const int64_t count = (int64_t)t->count;
	const int64_t rest = (int64_t)available_columns - 1 - count * 3;
	const int64_t avail64 = count > rest ? count : rest;
	const int32_t avail = avail64 > INT32_MAX ? INT32_MAX : (int32_t)avail64;
	const dd_view_i32 natural = {t->col_widths.p, t->count};
	const dd_view_u8 no_fixed = {NULL, 0};
	txt_columns_layout(&t->sizing, natural, avail, 1, 1.0, true, no_fixed);

	const dd_view_i32 laid = txt_columns_widths(&t->sizing);
	for (size_t i = 0; i < laid.len; ++i)
	{
		t->col_widths.p[i] = laid.p[i];
	}
}

ld_rect txt_table_header_band(const txt_table* t, const int32_t left, const int32_t top, const int32_t char_width,
                              const int32_t height)
{
	int32_t sum = 0;
	for (size_t i = 0; i < t->count; ++i)
	{
		sum += t->col_widths.p[i];
	}
	const int32_t width = 1 + sum + (int32_t)t->count * 3;
	const ld_rect band = {left, top, left + width * char_width, top + height};
	return band;
}

int32_t txt_table_divider_at(const txt_table* t, const ld_point point, const ld_rect header, const int32_t char_width)
{
	if (char_width <= 0 || ld_rect_is_empty(header) || !ld_rect_contains(header, point))
	{
		return -1;
	}
	const int32_t slack = char_width / 2 > 2 ? char_width / 2 : 2;
	int32_t x = header.left + char_width;
	for (size_t i = 0; i + 1 < t->count; ++i)
	{
		x += (t->col_widths.p[i] + 2) * char_width;
		const int32_t distance = point.x - x;
		if ((distance < 0 ? -distance : distance) <= slack)
		{
			return (int32_t)i;
		}
		x += char_width;
	}
	return -1;
}

// ---- Cells ----------------------------------------------------------------------------------------------------------

dd_string txt_trim_cell(const dd_string text)
{
	size_t start = 0;
	while (start < text.len && text.p[start] == ' ')
	{
		++start;
	}
	size_t end = text.len;
	while (end > start && text.p[end - 1] == ' ')
	{
		--end;
	}
	const dd_string trimmed = {text.p + start, end - start};
	return trimmed;
}

dd_status txt_split_pipe_cells(const dd_string line, const dd_slice_string cells, size_t* count)
{
	LD_CHECK(count != NULL);
	*count = 0;
	if (cells.len < line.len + 1)
	{
		*count = line.len + 1;
		return DD_TOO_SMALL;
	}

	size_t pos = 0;
	size_t n = 0;
	while (pos < line.len && line.p[pos] == ' ')
	{
		pos++;
	}
	if (pos < line.len && line.p[pos] == '|')
	{
		pos++;
	}

	while (pos < line.len)
	{
		size_t next = pos;
		while (next < line.len && line.p[next] != '|')
		{
			++next;
		}
		if (next == line.len)
		{
			const dd_string tail = txt_trim_cell((dd_string){line.p + pos, line.len - pos});
			if (tail.len != 0)
			{
				cells.p[n++] = (dd_string){line.p + pos, line.len - pos};
			}
			break;
		}
		cells.p[n++] = (dd_string){line.p + pos, next - pos};
		pos = next + 1;
	}
	*count = n;
	return DD_OK;
}

dd_status txt_split_csv_cells(const dd_string line, const dd_slice_string cells, const dd_slice_u8 storage,
                              const bool unescape, size_t* count)
{
	LD_CHECK(count != NULL);
	*count = 0;
	if (cells.len < line.len + 1)
	{
		*count = line.len + 1;
		return DD_TOO_SMALL;
	}
	if (unescape && storage.len < line.len)
	{
		return DD_TOO_SMALL;
	}

	size_t pos = 0;
	size_t n = 0;
	bool after_delimiter = false;
	size_t stored = 0;

	while (pos < line.len)
	{
		if (line.p[pos] == '"')
		{
			// A quoted field: up to the closing quote, a doubled quote inside it being one quote.
			const size_t quote_start = pos + 1;
			size_t end = quote_start;
			bool escaped = false;
			while (end < line.len)
			{
				if (line.p[end] == '"')
				{
					if (end + 1 < line.len && line.p[end + 1] == '"')
					{
						end += 2;
						escaped = true;
						continue;
					}
					break;
				}
				end++;
			}

			const dd_string field = {line.p + quote_start, end - quote_start};
			if (escaped && unescape)
			{
				const size_t start = stored;
				for (size_t i = 0; i < field.len; ++i)
				{
					storage.p[stored++] = field.p[i];
					if (field.p[i] == '"' && i + 1 < field.len && field.p[i + 1] == '"')
					{
						++i;
					}
				}
				cells.p[n++] = (dd_string){storage.p + start, stored - start};
			}
			else
			{
				cells.p[n++] = field;
			}

			pos = end < line.len ? end + 1 : end;
			while (pos < line.len && (line.p[pos] == ' ' || line.p[pos] == '\t'))
			{
				pos++;
			}
			after_delimiter = pos < line.len && line.p[pos] == ',';
			if (after_delimiter)
			{
				pos++;
			}
		}
		else
		{
			size_t next = pos;
			while (next < line.len && line.p[next] != ',')
			{
				++next;
			}
			if (next == line.len)
			{
				cells.p[n++] = (dd_string){line.p + pos, line.len - pos};
				after_delimiter = false;
				break;
			}
			cells.p[n++] = (dd_string){line.p + pos, next - pos};
			pos = next + 1;
			after_delimiter = true;
		}
	}

	if (after_delimiter)
	{
		cells.p[n++] = (dd_string){line.p + line.len, 0};
	}
	*count = n;
	return DD_OK;
}

bool txt_is_right_align_cell(const dd_string text)
{
	const dd_string trimmed = txt_trim_cell(text);
	if (trimmed.len == 0)
	{
		return false;
	}

	const uint8_t* p = trimmed.p;
	const size_t len = trimmed.len;
	size_t pos = 0;

	if (pos < len && (p[pos] == '+' || p[pos] == '-'))
	{
		pos++;
	}

	// An optional currency symbol: $, EUR or GBP.
	if (pos < len && p[pos] == '$')
	{
		pos++;
	}
	else if (pos + 2 < len && p[pos] == 0xE2 && p[pos + 1] == 0x82 && p[pos + 2] == 0xAC)
	{
		pos += 3;
	}
	else if (pos + 1 < len && p[pos] == 0xC2 && p[pos + 1] == 0xA3)
	{
		pos += 2;
	}

	bool has_digit = false;
	while (pos < len)
	{
		const uint8_t ch = p[pos];
		if (ch >= '0' && ch <= '9')
		{
			has_digit = true;
			pos++;
		}
		else if (ch == ',' || ch == '.' || ch == ' ')
		{
			pos++;
		}
		else if (ch == '%' && pos == len - 1)
		{
			pos++;
		}
		else
		{
			return false;
		}
	}
	return has_digit;
}

dd_status txt_cap_col_widths(const dd_slice_i32 widths, const int32_t avail_cols, const dd_slice_i32 order)
{
	if (widths.len == 0)
	{
		return DD_OK;
	}
	LD_CHECK(order.len >= widths.len && widths.len <= (size_t)INT32_MAX);

	const int64_t num_cols = (int64_t)widths.len;
	const int64_t overhead = 1 + num_cols * 3;
	const int64_t raw_budget = (int64_t)avail_cols - overhead;
	const int64_t budget = raw_budget > num_cols ? raw_budget : num_cols;

	int64_t total_natural = 0;
	for (size_t i = 0; i < widths.len; ++i)
	{
		total_natural += widths.p[i];
	}
	if (total_natural <= budget || total_natural <= 0)
	{
		return DD_OK;
	}

	// The columns in order of width, the earlier of equal widths first, as a stable sort gives them.
	for (size_t i = 0; i < widths.len; ++i)
	{
		order.p[i] = (int32_t)i;
	}
	for (size_t i = 1; i < widths.len; ++i)
	{
		const int32_t item = order.p[i];
		size_t j = i;
		while (j > 0 && widths.p[order.p[j - 1]] > widths.p[item])
		{
			order.p[j] = order.p[j - 1];
			--j;
		}
		order.p[j] = item;
	}

	int64_t remaining = budget;
	int64_t left = num_cols;
	size_t kept = 0;
	for (; kept < widths.len; ++kept)
	{
		const int64_t w = widths.p[order.p[kept]];
		if (w > 0 && w > remaining / left)
		{
			break;
		}
		remaining -= w;
		--left;
	}

	const int64_t div = left > 1 ? left : 1;
	const int64_t raw_base = remaining / div;
	const int64_t base = raw_base > 1 ? raw_base : 1;
	const int64_t extra = left > 0 ? remaining % left : 0;
	for (size_t j = kept; j < widths.len; ++j)
	{
		const int64_t from_end = (int64_t)(widths.len - j);
		const int64_t w = base + (from_end <= extra ? 1 : 0);
		widths.p[order.p[j]] = w > INT32_MAX ? INT32_MAX : (int32_t)w;
	}
	return DD_OK;
}

size_t txt_cell_codepoints(const dd_string text)
{
	size_t count = 0;
	size_t pos = 0;
	while (pos < text.len)
	{
		const size_t next = txt_utf8_step(text, pos);
		if (next == pos)
		{
			break;
		}
		pos = next;
		++count;
	}
	return count;
}

dd_status txt_word_breaks(const dd_string text, const int32_t max_cols, const txt_advance_fn advance, void* ctx,
                          const dd_slice_i32 breaks, size_t* count)
{
	LD_CHECK(count != NULL && advance != NULL);
	*count = 0;
	if (text.len > (size_t)INT32_MAX)
	{
		return DD_LIMIT;
	}
	if (max_cols <= 0)
	{
		return DD_OK;
	}
	if (breaks.len < text.len)
	{
		return DD_TOO_SMALL;
	}

	size_t n = 0;
	int32_t col = 0;
	int64_t last_break_opportunity = -1;
	int32_t col_at_break = 0;

	for (size_t i = 0; i < text.len; ++i)
	{
		const int32_t step = advance(ctx, text, i, col);
		if (text.p[i] == ' ' || text.p[i] == '\t')
		{
			last_break_opportunity = (int64_t)i + 1;
			col_at_break = col + step;
		}

		if (col > 0 && col + step > max_cols)
		{
			const int64_t previous = n == 0 ? 0 : breaks.p[n - 1];
			if (last_break_opportunity > previous)
			{
				breaks.p[n++] = (int32_t)last_break_opportunity;
				col = col - col_at_break + step;
			}
			else
			{
				breaks.p[n++] = (int32_t)i;
				col = step;
			}
			last_break_opportunity = -1;
			col_at_break = 0;
		}
		else
		{
			col += step;
		}
	}
	*count = n;
	return DD_OK;
}

// A word may break after any code point but a continuation byte: a cell is one character wide.
static int32_t tbl_cell_advance(void* ctx, const dd_string text, const size_t i, const int32_t col)
{
	(void)ctx;
	(void)col;
	return txt_utf8_is_continuation(text.p[i]) ? 0 : 1;
}

size_t txt_cell_visual_rows(const dd_string text, const int32_t col_w, const dd_slice_i32 breaks, size_t* break_count)
{
	LD_CHECK(break_count != NULL);
	*break_count = 0;
	if (text.len == 0 || col_w <= 0)
	{
		return 1;
	}
	if (txt_cell_codepoints(text) <= (size_t)col_w)
	{
		return 1;
	}

	size_t n = 0;
	const dd_status status = txt_word_breaks(text, col_w, tbl_cell_advance, NULL, breaks, &n);
	LD_CHECK(status == DD_OK);
	*break_count = n;
	return n + 1;
}

// ---- Measured text --------------------------------------------------------------------------------------------------

static int32_t tbl_width(const txt_measure* m, const dd_string text)
{
	return m->width(m->ctx, text);
}

dd_status txt_fit_text(const txt_measure* m, const dd_string text, const int32_t width, const dd_slice_u8 storage,
                       dd_string* out)
{
	LD_CHECK(m != NULL && out != NULL);
	if (text.len == 0 || tbl_width(m, text) <= width)
	{
		*out = text;
		return DD_OK;
	}

	static const uint8_t ellipsis_bytes[] = {0xE2, 0x80, 0xA6};
	const dd_string ellipsis = {ellipsis_bytes, sizeof ellipsis_bytes};
	const int32_t available = width - tbl_width(m, ellipsis);
	size_t fits = 0;
	size_t unfit = txt_utf8_count(text);

	while (fits + 1 < unfit)
	{
		const size_t mid = fits + (unfit - fits) / 2;
		const size_t bytes = txt_utf8_truncate(text, mid);
		if (tbl_width(m, (dd_string){text.p, bytes}) <= available)
		{
			fits = mid;
		}
		else
		{
			unfit = mid;
		}
	}

	const size_t kept = txt_utf8_truncate(text, fits);
	if (storage.len < kept + ellipsis.len)
	{
		return DD_TOO_SMALL;
	}
	memcpy(storage.p, text.p, kept);
	memcpy(storage.p + kept, ellipsis.p, ellipsis.len);
	*out = (dd_string){storage.p, kept + ellipsis.len};
	return DD_OK;
}

// The next word of text from pos: the bytes between its spaces, after the spaces that come first. Returns false when
// none is left.
static bool tbl_next_word(const dd_string text, size_t* pos, dd_string* word)
{
	while (*pos < text.len && text.p[*pos] == ' ')
	{
		++*pos;
	}
	if (*pos >= text.len)
	{
		return false;
	}
	size_t end = *pos;
	while (end < text.len && text.p[end] != ' ')
	{
		++end;
	}
	*word = (dd_string){text.p + *pos, end - *pos};
	*pos = end;
	return true;
}

// The lines are built in place in storage: a line's words with one space between them never take more bytes than the
// text they came from, so the line being built and the word tried after it always fit. Each line goes into lines while
// it has room; *count is how many there are, or 0 when a word is wider than width.
static void tbl_wrap_walk(const txt_measure* m, const dd_string text, const int32_t width, const dd_slice_u8 storage,
                          const dd_slice_string lines, size_t* count)
{
	size_t used = 0;
	size_t line_len = 0;
	size_t n = 0;
	size_t pos = 0;
	dd_string word;
	while (tbl_next_word(text, &pos, &word))
	{
		if (tbl_width(m, word) > width)
		{
			*count = 0;
			return;
		}

		if (line_len == 0)
		{
			memcpy(storage.p + used, word.p, word.len);
			line_len = word.len;
			continue;
		}

		LD_CHECK(used + line_len + 1 + word.len <= storage.len);
		storage.p[used + line_len] = ' ';
		memcpy(storage.p + used + line_len + 1, word.p, word.len);
		const dd_string joined = {storage.p + used, line_len + 1 + word.len};
		if (tbl_width(m, joined) <= width)
		{
			line_len = joined.len;
			continue;
		}

		if (n < lines.len)
		{
			lines.p[n] = (dd_string){storage.p + used, line_len};
		}
		++n;
		used += line_len;
		memmove(storage.p + used, storage.p + used + 1, word.len);
		line_len = word.len;
	}

	if (line_len != 0)
	{
		if (n < lines.len)
		{
			lines.p[n] = (dd_string){storage.p + used, line_len};
		}
		++n;
	}
	*count = n;
}

dd_status txt_wrap_words(const txt_measure* m, const dd_string text, const int32_t width, const dd_slice_u8 storage,
                         const dd_slice_string lines, size_t* count)
{
	LD_CHECK(m != NULL && count != NULL);
	if (storage.len < text.len)
	{
		return DD_TOO_SMALL;
	}
	// Words of one byte apart make the most lines. Fewer entries than that may be too few, which only a count can tell,
	// and a slice too small is left as it was.
	if (lines.len < (text.len + 1) / 2)
	{
		size_t needed = 0;
		tbl_wrap_walk(m, text, width, storage, (dd_slice_string){NULL, 0}, &needed);
		if (needed > lines.len)
		{
			*count = needed;
			return DD_TOO_SMALL;
		}
	}
	tbl_wrap_walk(m, text, width, storage, lines, count);
	return DD_OK;
}

int32_t txt_widest_word(const txt_measure* m, const dd_string text)
{
	int32_t widest = 0;
	size_t pos = 0;
	dd_string word;
	while (tbl_next_word(text, &pos, &word))
	{
		const int32_t width = tbl_width(m, word);
		if (width > widest)
		{
			widest = width;
		}
	}
	return widest;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: wrapped text lines - shaping a paragraph, wrapping it, and the caret and click lookups over the lines.

#include "libdesktop/text/lines.h"
#include "libdesktop/text/utf.h"

#include <string.h>

size_t txt_shape_paragraph_size(const dd_string text, const size_t start, const size_t end)
{
	LD_CHECK(start <= end && end <= text.len);
	size_t boundaries = 1;
	for (size_t i = start; i < end; i = txt_utf8_next(text, i))
	{
		++boundaries;
	}
	return boundaries;
}

dd_status txt_shape_paragraph(const txt_measure* m, const dd_string text, const size_t start, const size_t end,
                              const dd_string mask, dd_arena* scratch, const txt_slice_size offsets_out,
                              const dd_slice_i32 xs_out, txt_paragraph* out)
{
	LD_CHECK(m != NULL && scratch != NULL && out != NULL);
	LD_CHECK(start <= end && end <= text.len);

	size_t boundaries = 0;
	size_t shaped_len = 0;
	for (size_t i = start; i < end;)
	{
		const size_t next = txt_utf8_next(text, i);
		++boundaries;
		shaped_len += mask.len != 0 ? mask.len : next - i;
		i = next;
	}

	const size_t count = boundaries + 1;
	if (offsets_out.len < count || xs_out.len < count)
	{
		return DD_TOO_SMALL;
	}

	const dd_arena_mark mark = dd_arena_save(scratch);
	size_t* shaped_offsets = dd_arena_array(scratch, count, sizeof(size_t), _Alignof(size_t));
	uint8_t* shaped = dd_arena_alloc_uninit(scratch, shaped_len != 0 ? shaped_len : 1, 1);
	if (shaped_offsets == NULL || shaped == NULL)
	{
		dd_arena_restore(scratch, mark);
		return DD_NO_MEMORY;
	}

	size_t* offsets = offsets_out.p;
	int32_t* xs = xs_out.p;
	size_t k = 0;
	size_t at = 0;
	for (size_t i = start; i < end;)
	{
		const size_t next = txt_utf8_next(text, i);
		offsets[k] = i;
		shaped_offsets[k] = at;
		++k;
		if (mask.len != 0)
		{
			memcpy(shaped + at, mask.p, mask.len);
			at += mask.len;
		}
		else
		{
			memcpy(shaped + at, text.p + i, next - i);
			at += next - i;
		}
		i = next;
	}
	offsets[k] = end;
	shaped_offsets[k] = at;
	++k;

	// The engine lays the shaped text out in one pass when it can; otherwise each prefix is measured on its own.
	const dd_string shaped_text = {shaped, at};
	const txt_view_size shaped_at = {shaped_offsets, k};
	const dd_slice_i32 xs_written = {xs, k};
	if (m->offsets == NULL || !m->offsets(m->ctx, shaped_text, shaped_at, xs_written))
	{
		for (size_t j = 0; j < k; ++j)
		{
			xs[j] = shaped_offsets[j] == 0 ? 0 : m->width(m->ctx, (dd_string){shaped, shaped_offsets[j]});
		}
	}
	dd_arena_restore(scratch, mark);

	out->offsets = (txt_view_size){offsets, k};
	out->xs = (dd_view_i32){xs, k};
	return DD_OK;
}

// The wrap of one paragraph, run once to count and once to write, so the two cannot disagree.
typedef struct wrap_sink
{
	const size_t* o;
	const int32_t* x;
	txt_text_line* lines; /* null while counting */
	size_t* offsets;
	int32_t* xs;
	size_t line_n;
	size_t entry_n;
} wrap_sink;

static void wrap_emit(wrap_sink* s, const size_t first, const size_t last, const bool paragraph_end)
{
	const size_t count = last - first + 1;
	if (s->lines != NULL)
	{
		txt_text_line* line = &s->lines[s->line_n];
		line->start = s->o[first];
		line->end = s->o[last];
		line->paragraph_end = paragraph_end;
		line->first = s->entry_n;
		line->count = count;
		for (size_t i = first; i <= last; ++i)
		{
			s->offsets[s->entry_n] = s->o[i];
			s->xs[s->entry_n] = s->x[i] - s->x[first];
			++s->entry_n;
		}
	}
	else
	{
		s->entry_n += count;
	}
	++s->line_n;
}

// The lines paragraph wraps to at width: after the last space that fits, a space that would just overflow included, or
// mid-word where one word is wider than the line - or its one line where width is 0.
static void wrap_walk(const dd_string text, const txt_paragraph* paragraph, const int32_t width, wrap_sink* s)
{
	const size_t n = paragraph->offsets.len;
	s->o = paragraph->offsets.p;
	s->x = paragraph->xs.p;
	LD_CHECK(n >= 1);

	if (width <= 0)
	{
		wrap_emit(s, 0, n - 1, true);
		return;
	}

	size_t first = 0;
	for (;;)
	{
		size_t last = first;
		while (last + 1 < n && (int64_t)s->x[last + 1] - s->x[first] <= width)
		{
			++last;
		}

		if (last + 1 >= n)
		{
			wrap_emit(s, first, n - 1, true);
			break;
		}

		size_t wrap = 0;
		for (size_t k = last + 1 < n ? last + 1 : n - 1; k > first; --k)
		{
			if (s->o[k] > 0 && text.p[s->o[k] - 1] == ' ')
			{
				wrap = k;
				break;
			}
		}
		if (wrap == 0)
		{
			wrap = last > first + 1 ? last : first + 1;
		}

		wrap_emit(s, first, wrap, false);
		first = wrap;
	}
}

dd_status txt_wrap_paragraph_size(const dd_string text, const txt_paragraph* paragraph, const int32_t width,
                                  size_t* lines, size_t* entries)
{
	LD_CHECK(paragraph != NULL && lines != NULL && entries != NULL);
	wrap_sink count = {NULL, NULL, NULL, NULL, NULL, 0, 0};
	wrap_walk(text, paragraph, width, &count);
	*lines = count.line_n;
	*entries = count.entry_n;
	return DD_OK;
}

dd_status txt_wrap_paragraph(const dd_string text, const txt_paragraph* paragraph, const int32_t width,
                             const txt_slice_text_line out_lines, const txt_slice_size out_offsets,
                             const dd_slice_i32 out_xs, size_t* lines_written, size_t* entries_written)
{
	LD_CHECK(paragraph != NULL && lines_written != NULL && entries_written != NULL);
	size_t lines = 0;
	size_t entries = 0;
	txt_wrap_paragraph_size(text, paragraph, width, &lines, &entries);
	*lines_written = lines;
	*entries_written = entries;
	if (out_lines.len < lines || out_offsets.len < entries || out_xs.len < entries)
	{
		return DD_TOO_SMALL;
	}

	wrap_sink write = {paragraph->offsets.p, paragraph->xs.p, out_lines.p, out_offsets.p, out_xs.p, 0, 0};
	wrap_walk(text, paragraph, width, &write);
	LD_CHECK(write.line_n == lines && write.entry_n == entries);
	return DD_OK;
}

size_t txt_line_of(const txt_view_text_line lines, const size_t pos)
{
	for (size_t i = 0; i < lines.len; ++i)
	{
		const txt_text_line* l = &lines.p[i];
		if (pos >= l->start && (pos < l->end || (pos == l->end && l->paragraph_end)))
		{
			return i;
		}
	}
	return lines.len == 0 ? 0 : lines.len - 1;
}

// The first index in a sorted run of n offsets whose value is not below key.
static size_t lower_bound_size(const size_t* values, const size_t n, const size_t key)
{
	size_t lo = 0;
	size_t hi = n;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (values[mid] < key)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

static size_t lower_bound_i32(const int32_t* values, const size_t n, const int32_t key)
{
	size_t lo = 0;
	size_t hi = n;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (values[mid] < key)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

static txt_text_line line_at(const txt_wrapped* w, const size_t index)
{
	LD_CHECK(index < w->lines.len);
	return w->lines.p[index];
}

int32_t txt_x_of(const txt_wrapped* w, const size_t index, const size_t pos)
{
	const txt_text_line line = line_at(w, index);
	if (line.count == 0)
	{
		return 0;
	}
	const size_t* offsets = w->offsets.p + line.first;
	const int32_t* xs = w->xs.p + line.first;
	const size_t found = lower_bound_size(offsets, line.count, pos);
	const size_t i = found == line.count ? line.count - 1 : found;
	return xs[i];
}

size_t txt_offset_at(const txt_wrapped* w, const size_t index, const int32_t x)
{
	const txt_text_line line = line_at(w, index);
	if (line.count == 0)
	{
		return line.start;
	}

	const size_t* offsets = w->offsets.p + line.first;
	const int32_t* xs = w->xs.p + line.first;
	const size_t found = lower_bound_i32(xs, line.count, x);
	size_t result;
	if (found == 0)
	{
		result = offsets[0];
	}
	else if (found == line.count)
	{
		result = offsets[line.count - 1];
	}
	else
	{
		const size_t high = found;
		const size_t low = high - 1;
		result = (int64_t)x - xs[low] <= (int64_t)xs[high] - x ? offsets[low] : offsets[high];
	}

	if (!line.paragraph_end && result == line.end && line.count >= 2)
	{
		result = offsets[line.count - 2];
	}
	return result;
}

int32_t txt_text_width(const txt_wrapped* w, const size_t index)
{
	const txt_text_line line = line_at(w, index);
	if (line.count == 0)
	{
		return 0;
	}
	return w->xs.p[line.first + line.count - 1];
}

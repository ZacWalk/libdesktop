// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: wrapped text lines - a paragraph shaped at each code point, wrapped at the spaces that fit a width, and the
// lookups a caret and a click need: which line holds an offset, where an offset sits in its line, and which offset a
// click at an x is nearest. The widths come from the caller's measuring host.

#ifndef LIBDESKTOP_TEXT_LINES_H
#define LIBDESKTOP_TEXT_LINES_H

#include "libdesktop/base.h"
#include "libdesktop/text/measure.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A paragraph shaped on one line: every boundary of its text, the end included, and the x of each from the paragraph's
   start. Its arrays are views of the caller's slices the shaping wrote. */
typedef struct txt_paragraph
{
	txt_view_size offsets;
	dd_view_i32 xs;
} txt_paragraph;

/* The number of boundaries txt_shape_paragraph makes of text from start to end: one at each code point, and the end.
   start must not pass end, nor end text.len. Reads text. */
size_t txt_shape_paragraph_size(dd_string text, size_t start, size_t end);

/* Shapes text from start to end at its code point boundaries, into offsets and xs, which each need
   txt_shape_paragraph_size(text, start, end) entries: DD_TOO_SMALL, writing nothing, when either has fewer. When mask
   is not empty, each code point is shaped as mask instead of itself, as a password's dots are. The widths come from
   measure: its offsets function when it has one, otherwise width of each prefix. The text laid out is made in scratch,
   which is restored before the call returns: DD_NO_MEMORY, writing nothing, when it refuses. Reads text and mask,
   writes offsets, xs and out. */
dd_status txt_shape_paragraph(const txt_measure* measure, dd_string text, size_t start, size_t end, dd_string mask,
                              dd_arena* scratch, txt_slice_size offsets, dd_slice_i32 xs, txt_paragraph* out);

/* One line of wrapped text: the bytes from start to end, whether it ends its paragraph - a line break, or the end of
   the text, rather than a wrap - and its boundaries, which are offsets[first .. first + count) and xs of the same range
   in a txt_wrapped. */
typedef struct txt_text_line
{
	size_t start;
	size_t end;
	bool paragraph_end;
	size_t first;
	size_t count;
} txt_text_line;

typedef struct txt_slice_text_line
{
	txt_text_line* p;
	size_t len;
} txt_slice_text_line;

typedef struct txt_view_text_line
{
	const txt_text_line* p;
	size_t len;
} txt_view_text_line;

/* Wrapped lines and the boundaries they refer to, as a caller holds them after txt_wrap_paragraph. */
typedef struct txt_wrapped
{
	txt_view_text_line lines;
	txt_view_size offsets;
	dd_view_i32 xs;
} txt_wrapped;

/* How many lines and boundary entries paragraph wraps to at width. A line of a wrap keeps the boundary it wraps at, so
   a paragraph of n boundaries takes at most n + lines - 1 entries. */
dd_status txt_wrap_paragraph_size(dd_string text, const txt_paragraph* paragraph, int32_t width, size_t* lines,
                                  size_t* entries);
/* Writes the lines paragraph wraps to at width, from the start of the slices. Needs out_lines, out_offsets and out_xs
   as large as txt_wrap_paragraph_size gives, else DD_TOO_SMALL with nothing written; the counts written are returned.
   The slices of the lines, and the entries of a later paragraph, follow the ones of this call. */
dd_status txt_wrap_paragraph(dd_string text, const txt_paragraph* paragraph, int32_t width,
                             txt_slice_text_line out_lines, txt_slice_size out_offsets, dd_slice_i32 out_xs,
                             size_t* lines_written, size_t* entries_written);

/* The line that holds offset pos. Where a line wrapped, the offset it ends on starts the next. */
size_t txt_line_of(txt_view_text_line lines, size_t pos);
/* The x of offset pos within line index of wrapped. */
int32_t txt_x_of(const txt_wrapped* wrapped, size_t index, size_t pos);
/* The boundary of line index nearest x; past the end of a line that wrapped, the last one before its end. */
size_t txt_offset_at(const txt_wrapped* wrapped, size_t index, int32_t x);
/* The width of line index: the x of its last boundary. */
int32_t txt_text_width(const txt_wrapped* wrapped, size_t index);

#ifdef __cplusplus
}
#endif

#endif

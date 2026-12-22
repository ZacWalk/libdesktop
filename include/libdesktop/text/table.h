// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: table layout - the column widths a table is given, the drag that changes them, the cells of a Markdown pipe
// row or a CSV line, the alignment and fitting of their text, and the word breaks a cell wraps at. What a table draws
// is the caller's; the numbers it draws with are these.
//
// Each columns or table object holds slices of caller storage, sized by the function that says how much it needs. A
// layout never allocates: what it returns as text is a view of the text it was given, or is written into the caller's
// storage, whose size the text gives.

#ifndef LIBDESKTOP_TEXT_TABLE_H
#define LIBDESKTOP_TEXT_TABLE_H

#include "libdesktop/base.h"
#include "libdesktop/text/measure.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The widths of a set of columns. Content widths and the widths a user drags them to share one layout; user widths are
   in logical units, scaled to what is laid out. The storage is sized by txt_columns_bytes and must be 8-aligned. */
typedef struct txt_columns
{
	dd_slice_i32 natural; /* the content width of each column */
	dd_slice_i32 widths;  /* the width each column is given */
	dd_slice_f64 user;    /* the width the user gave each column; 0 for none */
	dd_slice_u8 fixed;    /* the columns that may not shrink */
	dd_slice_f64 before;  /* scratch: the user widths a resize compares against */
	size_t capacity;      /* the most columns it holds */
	size_t count;         /* the columns laid out */
	size_t user_count;    /* the user widths kept, which a layout with no columns leaves as they were */
	int32_t available;
	int32_t minimum;
	double scale;
	bool fill;
} txt_columns;

/* The storage a columns object of capacity columns needs. */
size_t txt_columns_bytes(size_t capacity);
/* Binds columns to storage, which must hold txt_columns_bytes(capacity) bytes and be 8-aligned. No columns are laid
   out. */
void txt_columns_init(txt_columns* columns, dd_slice_u8 storage, size_t capacity);
/* Lays natural out in available units, shrinking the widest columns that are not fixed or dragged, and filling the last
   when fill is set. minimum is the least a shrunk column keeps; scale maps user widths. natural has no more entries
   than the capacity. */
void txt_columns_layout(txt_columns* columns, dd_view_i32 natural, int32_t available, int32_t minimum, double scale,
                        bool fill, dd_view_u8 fixed);
/* The widths laid out, the content widths, and the user widths the columns are kept at. Valid until the next change. */
dd_view_i32 txt_columns_widths(const txt_columns* columns);
dd_view_i32 txt_columns_natural(const txt_columns* columns);
dd_view_f64 txt_columns_user(const txt_columns* columns);
/* Whether the user has dragged column. */
bool txt_columns_user_sized(const txt_columns* columns, int32_t column);
/* The widest column may be dragged to, with the columns to its right kept at their minimum. */
int32_t txt_columns_maximum(const txt_columns* columns, int32_t column);
/* Drags column to width, within its bounds. Reports whether any user width changed. */
bool txt_columns_resize(txt_columns* columns, int32_t column, int32_t width);
/* Gives column back its content width. */
bool txt_columns_fit(txt_columns* columns, int32_t column);
/* Restores the user widths to before, which may be shorter than the columns. */
void txt_columns_restore(txt_columns* columns, dd_view_f64 before);
/* Gives every column back its content width. */
void txt_columns_reset(txt_columns* columns);
/* The band of the divider after column in a band of rows, with gap between columns and grip wide on either side of
   it. */
ld_rect txt_columns_divider_bounds(const txt_columns* columns, int32_t column, ld_rect band, int32_t gap, int32_t grip);
/* The column whose divider point is on, or -1. */
int32_t txt_columns_divider_at(const txt_columns* columns, ld_point point, ld_rect band, int32_t gap, int32_t grip);

/* A drag of one divider. It keeps the user widths it began with, so cancelling restores them. The before storage is
   sized like the columns' capacity, as txt_resize_init takes it. */
typedef struct txt_resize
{
	int32_t column; /* -1 when no drag is in progress */
	int32_t start_x;
	int32_t start_width;
	dd_slice_f64 before;
	size_t before_count;
} txt_resize;

void txt_resize_init(txt_resize* resize, dd_slice_f64 before);
bool txt_resize_active(const txt_resize* resize);
/* Starts a drag of the divider after column at x. False, changing nothing, when the column has no divider. */
bool txt_resize_begin(txt_resize* resize, const txt_columns* columns, int32_t column, int32_t x);
/* Follows the pointer at x. False when the width did not change. */
bool txt_resize_update(txt_resize* resize, txt_columns* columns, int32_t x);
/* Ends the drag and keeps what it did. */
void txt_resize_finish(txt_resize* resize);
/* Ends the drag and restores the widths it began with. False when no drag was in progress. */
bool txt_resize_cancel(txt_resize* resize, txt_columns* columns);

/* A table: its lines in the document, and the widths of its columns. Storage is sized by txt_table_bytes. */
typedef struct txt_table
{
	int32_t start_line;
	int32_t end_line; /* exclusive */
	int32_t separator_line;
	dd_slice_i32 col_widths; /* the display width of each column, up to count of them */
	size_t count;
	dd_slice_i32 order; /* scratch for capping the widths */
	txt_columns sizing;
} txt_table;

size_t txt_table_bytes(size_t capacity);
void txt_table_init(txt_table* table, dd_slice_u8 storage, size_t capacity);
/* Sets the natural widths of the table's columns; widths has no more entries than the capacity. */
void txt_table_set_widths(txt_table* table, dd_view_i32 widths);
/* The widths the table lays out, and the columns it sizes. */
dd_view_i32 txt_table_widths(const txt_table* table);
txt_columns* txt_table_sizing(txt_table* table);
/* Caps the table's widths to available_columns character cells, and sizes its columns in the room that leaves. */
void txt_table_size(txt_table* table, int32_t available_columns);
/* The band a header row of the table occupies, from left at top, one character cell per column unit. */
ld_rect txt_table_header_band(const txt_table* table, int32_t left, int32_t top, int32_t char_width, int32_t height);
/* The column whose divider the point is over in the header band, or -1. */
int32_t txt_table_divider_at(const txt_table* table, ld_point point, ld_rect header, int32_t char_width);

/* The text of a cell without the spaces round it. A view of text. */
dd_string txt_trim_cell(dd_string text);
/* The cells of a Markdown pipe row, from its first, each a view of line. A row with a leading pipe has no empty first
   cell. cells needs room for line.len + 1 cells; otherwise DD_TOO_SMALL, nothing written, and *count is the room
   needed. The cells are views of line. */
dd_status txt_split_pipe_cells(dd_string line, dd_slice_string cells, size_t* count);
/* The fields of a CSV line. A quoted field's doubled quote stands for one quote: when unescape is set, such a field is
   rewritten into storage, which must be as long as line, and is a view of it; otherwise the field is the text as it
   stands. A line that ends with a delimiter ends with an empty field. cells needs line.len + 1 entries, as for
   pipes. */
dd_status txt_split_csv_cells(dd_string line, dd_slice_string cells, dd_slice_u8 storage, bool unescape, size_t* count);
/* Whether a cell looks numeric - an optional sign and currency, digits and separators, and a trailing % - so that it
   aligns to the right. */
bool txt_is_right_align_cell(dd_string text);
/* Narrows the widest of the widths so that the row fits avail_cols character cells, as Markdown tables do. order is
   scratch with one entry per width. */
dd_status txt_cap_col_widths(dd_slice_i32 widths, int32_t avail_cols, dd_slice_i32 order);
/* The code points of text, counted in the steps txt_utf8_step takes, so a malformed sequence counts as its steps do. */
size_t txt_cell_codepoints(dd_string text);

/* The breaks a word-wrapped text takes at max_cols, from an advance function: the cells code point i takes at column
   col. Each break is the offset the next line starts at. breaks needs text.len entries, else DD_TOO_SMALL with nothing
   written; count returns how many breaks there are. */
typedef int32_t (*txt_advance_fn)(void* ctx, dd_string text, size_t i, int32_t col);
dd_status txt_word_breaks(dd_string text, int32_t max_cols, txt_advance_fn advance, void* ctx, dd_slice_i32 breaks,
                          size_t* count);
/* The rows a cell takes when wrapped at col_w cells, one character cell to a code point, and its breaks in breaks. */
size_t txt_cell_visual_rows(dd_string text, int32_t col_w, dd_slice_i32 breaks, size_t* break_count);

/* The bytes of the ellipsis, U+2026, that txt_fit_text ends cut text with. */
enum
{
	TXT_ELLIPSIS_BYTES = 3
};

/* Text cut to width and ended with an ellipsis where it is wider. Text that fits is answered as it is, a view of text;
   text that is cut is written into storage, which text.len + TXT_ELLIPSIS_BYTES bytes always suffice for: DD_TOO_SMALL,
   writing nothing, when it is shorter than the cut text. storage must not overlap text. */
dd_status txt_fit_text(const txt_measure* measure, dd_string text, int32_t width, dd_slice_u8 storage, dd_string* out);
/* Text broken into lines at its spaces, as many words to a line as fit width, the words of a line joined by one space;
   no lines when a word is wider than width. The lines' text is written into storage, which needs text.len bytes
   (DD_TOO_SMALL, *count untouched, when it is shorter), and the lines, views of it, into lines, one entry each: when
   lines is shorter, DD_TOO_SMALL with *count the entries needed and lines untouched. (text.len + 1) / 2 entries always
   suffice. storage is working space and must not overlap text. */
dd_status txt_wrap_words(const txt_measure* measure, dd_string text, int32_t width, dd_slice_u8 storage,
                         dd_slice_string lines, size_t* count);
/* How wide the widest word of text is. */
int32_t txt_widest_word(const txt_measure* measure, dd_string text);

#ifdef __cplusplus
}
#endif

#endif

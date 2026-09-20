// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: table cells and text fitting - the cells of a Markdown pipe row or a CSV line, and cutting measured text
// with an ellipsis. What a table draws is the caller's; these never allocate.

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

/* The bytes of the ellipsis, U+2026, that txt_fit_text ends cut text with. */
enum
{
	TXT_ELLIPSIS_BYTES = 3
};

/* Text cut to width and ended with an ellipsis where it is wider. Text that fits is answered as it is, a view of text;
   text that is cut is written into storage, which text.len + TXT_ELLIPSIS_BYTES bytes always suffice for: DD_TOO_SMALL,
   writing nothing, when it is shorter than the cut text. storage must not overlap text. */
dd_status txt_fit_text(const txt_measure* measure, dd_string text, int32_t width, dd_slice_u8 storage, dd_string* out);

#ifdef __cplusplus
}
#endif

#endif

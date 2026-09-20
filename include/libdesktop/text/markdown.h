// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Markdown - a source line analysed for display and its inline spans. Nothing here draws. A line's spans go
// into the caller's slice.

#ifndef LIBDESKTOP_TEXT_MARKDOWN_H
#define LIBDESKTOP_TEXT_MARKDOWN_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* What a source line is. */
typedef enum txt_md_block
{
	TXT_MD_BLANK,
	TXT_MD_PARAGRAPH,
	TXT_MD_HEADING1,
	TXT_MD_HEADING2,
	TXT_MD_HEADING3,
	TXT_MD_QUOTE,
	TXT_MD_BULLET,
	TXT_MD_NUMBERED,
	TXT_MD_CODE,
	TXT_MD_RULE,
} txt_md_block;

/* A span of a line: text as the reader sees it, with the markup that styled it taken away. */
typedef struct txt_md_span
{
	dd_string text; /* the words, a view into the text they were parsed from */
	dd_string link; /* the target of a link, or empty when there is none */
	bool bold;
	bool italic;
	bool code;
} txt_md_span;

/* Spans the caller has room for. */
typedef struct txt_md_span_slice
{
	txt_md_span* p;
	size_t len;
} txt_md_span_slice;

/* The room a line of len bytes always suffices for. Every span consumes at least one byte of its line, so no line of
   len bytes holds more spans than len. */
static inline size_t txt_md_spans_for_line(size_t len)
{
	return len;
}

/* One source line, analysed. */
typedef struct txt_md_source_line
{
	txt_md_block kind;
	bool fence;           /* the line opens or closes a code fence: punctuation, not content */
	size_t content_start; /* where its content starts, as an offset into the line */
	size_t span_count;    /* how many spans were written */
} txt_md_source_line;

/* Analyses one line of source. in_fence is the fenced-code state the line before left and is updated for the next.
   Spans go into spans from its start, each a view into text, which must outlive them. A carriage return at the end of
   text is not content. Needs spans.len of at least txt_md_spans_for_line(text.len); otherwise DD_TOO_SMALL, with
   nothing written. text is read, not kept. */
dd_status txt_md_parse_source_line(dd_string text, bool* in_fence, txt_md_span_slice spans, txt_md_source_line* out);

/* The spans of inline Markdown in text, from its start, the same way: *count is how many were written. Needs spans.len
   of at least txt_md_spans_for_line(text.len). */
dd_status txt_md_parse_inline(dd_string text, txt_md_span_slice spans, size_t* count);

#ifdef __cplusplus
}
#endif

#endif

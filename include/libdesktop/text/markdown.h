// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Markdown - a source line analysed for display, a whole document parsed into a packed result, escaping for
// composing a document, and the reducer that turns HTML mail into the Markdown subset. Nothing here draws. A line's
// spans go into the caller's slice; a document is one packed block (dd.h's dd_pack); escaped and reduced text goes into
// the caller's slice, measured first, so a slice too short is DD_TOO_SMALL with nothing written and the length needed.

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

/* The packed document's identity, in its block's header. */
enum
{
	TXT_MD_MAGIC = 0x544D4431, /* "TMD1" */
	TXT_MD_VERSION = 2
};

/* A Markdown document, parsed: one packed block, which begins with this struct, read through the functions below. Its
   source is a copy of the text it was parsed from, with a zero byte after it, and its lines (16 bytes each) and spans
   (24 bytes each) refer to that copy. It holds no pointer, is immutable, and may be read from any number of threads. */
typedef struct txt_md_document
{
	dd_block block;
	dd_span lines;
	dd_span spans;
	dd_ref source;
} txt_md_document;

/* One line of a document: its kind, and its spans, which are txt_md_span_at's from first for count. */
typedef struct txt_md_line
{
	txt_md_block kind;
	size_t first;
	size_t count;
} txt_md_line;

/* Parses source into a document, which keeps a copy of source and nothing else of it. Interpreting uses scratch, which
   the call restores before it returns: DD_NO_MEMORY when it refuses. The document is packed as pack says (dd.h): into
   its buffer, else from its allocator, else DD_TOO_SMALL with pack->needed the size. On success *out is the document,
   and pack->allocated says whether it goes back with dd_block_free; on a failure *out is untouched. */
dd_status txt_md_parse(dd_string source, dd_arena* scratch, dd_pack* pack, const txt_md_document** out);

/* The number of lines of doc. */
size_t txt_md_line_count(const txt_md_document* doc);

/* Line index of doc: index must be below txt_md_line_count. */
txt_md_line txt_md_line_at(const txt_md_document* doc, size_t index);

/* The number of spans in doc, across all its lines. */
size_t txt_md_span_count(const txt_md_document* doc);

/* Span index of doc: index must be below txt_md_span_count. The views are valid while doc is. */
txt_md_span txt_md_span_at(const txt_md_document* doc, size_t index);

/* The text of the source doc was parsed from. Valid while doc is. */
dd_string txt_md_source(const txt_md_document* doc);

/* text made safe to compose into a document: control characters become spaces, the markers * ` [ and \ are escaped with
   a backslash, and trailing spaces go. Written to the start of out with its length in *len: DD_TOO_SMALL, writing
   nothing to out, when out is shorter, and *len is then the length it needs. Reads text. */
dd_status txt_md_escape(dd_string text, dd_slice_u8 out, size_t* len);

/* html reduced to the Markdown subset. Markup is discarded rather than interpreted, so nothing a message contains can
   be more than text and a link's target. The reduction is drafted in scratch, which is restored before the call returns
   (DD_NO_MEMORY when it refuses), and written to the start of out with its length in *len: DD_TOO_SMALL, writing
   nothing to out, when out is shorter, and *len is then the length it needs. Reads html. */
dd_status txt_html_to_markdown(dd_string html, dd_arena* scratch, dd_slice_u8 out, size_t* len);

#ifdef __cplusplus
}
#endif

#endif

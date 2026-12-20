// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: fuzzy matching of what was typed against names, as a quick open ranks files. Every character of a term must
// appear in the text in order; a match earns more at the start of a word, on a camelCase hump, after a path separator
// and for running on from the character before, so a few keystrokes pick a file out of thousands. An item - a file's
// name and its folder - is scored by its name first: a term matched in the name, best at its start, outranks one found
// across the folder. Case folds as txt_to_lower folds it, character by character; offsets are UTF-8 bytes.
//
// Nothing here allocates. A query is prepared into storage the caller passes, sized by txt_fuzzy_query_size. Scoring
// takes a scratch arena for its matrix, restored before the call returns. Positions and spans go into the caller's
// slices, whose sizes the text gives: a slice too short is DD_TOO_SMALL with nothing written and the count needed. C17
// that also compiles as C++.

#ifndef LIBDESKTOP_TEXT_FUZZY_H
#define LIBDESKTOP_TEXT_FUZZY_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Above every score a match inside a name can reach, and above that every match at a name's start. */
enum
{
	TXT_FUZZY_LABEL_SCORE = 65536,
	TXT_FUZZY_LABEL_PREFIX_SCORE = 131072
};

/* A run of matched bytes in the text scored: its offset and its length, 32 bits each. */
typedef struct txt_fuzzy_span
{
	uint32_t offset;
	uint32_t length;
} txt_fuzzy_span;

/* Spans the caller has room for. */
typedef struct txt_fuzzy_span_slice
{
	txt_fuzzy_span* p;
	size_t len;
} txt_fuzzy_span_slice;

/* One term of a query: as typed, its characters, the same folded to lower case, and whether every character is below
   0x80. Its text and both character lists lie in the storage the query was prepared in. */
typedef struct txt_fuzzy_term
{
	dd_string text;
	dd_view_u32 chars;
	dd_view_u32 lower;
	bool ascii;
} txt_fuzzy_term;

/* A read-only list of terms, in the query's storage. */
typedef struct txt_fuzzy_term_list
{
	const txt_fuzzy_term* p;
	size_t len;
} txt_fuzzy_term_list;

/* A query prepared once per keystroke: its text, and its terms split at spaces and tabs. Every term must match. It
   refers only to the storage it was prepared in, and lives as long as that does. */
typedef struct txt_fuzzy_query
{
	dd_string text;
	txt_fuzzy_term_list terms;
} txt_fuzzy_query;

/* What matched in an item's label and in its description: the caller's room for each, and what was written. */
typedef struct txt_fuzzy_item_spans
{
	txt_fuzzy_span_slice label;       /* read: room for the label's spans; label.len entries always suffice */
	txt_fuzzy_span_slice description; /* read: room for the description's; description.len entries always suffice */
	size_t label_count;               /* written: the spans of the label, or with DD_TOO_SMALL the room needed */
	size_t description_count;         /* written: the same, for the description */
} txt_fuzzy_item_spans;

/* The bytes of storage text needs as a query: its copy, its terms and their characters. SIZE_MAX when that does not fit
   a size_t. Reads text. */
size_t txt_fuzzy_query_size(dd_string text);

/* Prepares text as a query in storage, which must be aligned to 8, hold txt_fuzzy_query_size(text) bytes and outlive
   the query. DD_TOO_SMALL, writing nothing, when it is shorter; DD_INVALID_ARGUMENT when it is not aligned. Reads text,
   writes storage and out. */
dd_status txt_fuzzy_prepare(dd_string text, dd_slice_u8 storage, txt_fuzzy_query* out);

/* Scores text against one term: 0 when the term's characters are not all in the text in order. When positions is not
   empty it receives the offset of every byte of each character matched, ascending, and *count their number (0 when the
   score is 0); text.len entries always suffice, and fewer than the match needs is DD_TOO_SMALL, writing nothing to
   positions or *score, with *count the number needed. count may be null when positions is empty. Writes score; scratch
   is restored before it returns. DD_INVALID_ARGUMENT for text of 4 GB or more, which 32-bit offsets cannot name;
   DD_NO_MEMORY when scratch refuses. */
dd_status txt_fuzzy_score(dd_string text, const txt_fuzzy_term* term, dd_arena* scratch, int32_t* score,
                          dd_slice_u32 positions, size_t* count);

/* Scores an item - a label such as a file name and a description such as its folder, joined by separator when both are
   matched together - against every term of a query, adding the terms' scores. A term found in the label scores in the
   label's tiers; one that is not is matched across the description and label. Zero when any term matches nowhere, and
   then no spans are written. When spans is not null, the bytes matched in the label and in the description are written
   to its slices, each run as one span, with their counts; a slice with less room than its spans need is DD_TOO_SMALL,
   writing nothing to the slices or *score, with the counts needed. Ranking scores every candidate without spans, and
   asks for them only for those it shows. Reads query, label and description; writes score and spans, and restores
   scratch before it returns. DD_INVALID_ARGUMENT when the item is too long for 32-bit offsets; DD_NO_MEMORY when
   scratch refuses. */
dd_status txt_fuzzy_score_item(const txt_fuzzy_query* query, dd_string label, dd_string description, uint8_t separator,
                               dd_arena* scratch, int32_t* score, txt_fuzzy_item_spans* spans);

/* The runs of positions merged into spans: a position that continues the last span extends it, a position past its end
   starts a new span, and one before its end is skipped. Written to the start of spans with their number in *count;
   positions.len entries always suffice, and fewer than the spans need is DD_TOO_SMALL, writing nothing, with *count the
   number needed. Reads positions. */
dd_status txt_fuzzy_to_spans(dd_view_u32 positions, txt_fuzzy_span_slice spans, size_t* count);

/* Whether text starts with prefix, case folded as txt_fuzzy_score folds it, either path separator matching either.
   Reads text and prefix. */
bool txt_fuzzy_starts_with_folded(dd_string text, dd_string prefix);

#ifdef __cplusplus
}
#endif

#endif

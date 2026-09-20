// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: wildcards and the case-insensitive search that goes with them. A pattern's '*' matches any run of code
// points and its '?' any one code point; there is no escape, since a backslash separates the folders of a Windows path
// and no Windows file name holds '*' or '?'. Text compares code point by code point, each normalised for comparison, so case and the accented or
// fullwidth forms of Latin letters match their plain letters. The text part of a file selector is here too; the folder
// it names is the path layer's to normalise. Offsets are UTF-8 bytes. Nothing here allocates: a find's parts go into
// the caller's slice. C17 that also compiles as C++.

#ifndef LIBDESKTOP_TEXT_WILDCARD_H
#define LIBDESKTOP_TEXT_WILDCARD_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Comparison --------------------------------------------------------------------------------------------- */

/* The code point that comparison uses for cp: ASCII controls from tab to carriage return become a space, ASCII
   capitals their small letters, and a letter with a diacritic, a look-alike or a fullwidth form becomes the plain
   letter it shows. Anything else is lower-cased as txt_to_lower does it. Reads nothing. */
uint32_t txt_normalize_for_compare(uint32_t cp);

/* Whether text matches wildcard. A '*' in wildcard matches any run of code points, none included, and a '?' exactly one;
   every other code point, a backslash too, matches the code point in text that normalises to the same value. Malformed
   UTF-8 decodes as txt_utf8_pop decodes it, each bad byte one code point. Reads text and wildcard. */
bool txt_wildcard_icmp(dd_string text, dd_string wildcard);

/* Whether text holds a '*' or a '?', the characters txt_wildcard_icmp treats as wildcards, so that a file selector's
   pattern and a search term are recognised by the same rule. Reads text. */
bool txt_is_wildcard(dd_string text);

/* ---- Searching ---------------------------------------------------------------------------------------------- */

/* Finds the first place sub occurs in text, comparing code points as txt_normalize_for_compare does, and writes its
   byte offset, at the start of a code point, to *at. False, with *at untouched, when it does not occur. The empty text
   and the empty sub are never found. Reads text and sub. */
bool txt_ifind(dd_string text, dd_string sub, size_t* at);

/* Whether pattern occurs in text, as txt_ifind finds it. Reads text and pattern. */
bool txt_contains(dd_string text, dd_string pattern);

/* Whether text and pattern are the same under txt_icmp: equal once each code point is lower-cased. Reads text and
   pattern. */
bool txt_same(dd_string text, dd_string pattern);

/* The number of bytes of text, from offset on, that match the start of query code point by code point under
   txt_normalize_for_compare. An offset past the end of text is taken as the end, and gives 0. Reads text and query. */
size_t txt_matched_text_byte_length(dd_string text, size_t offset, dd_string query);

/* A run of bytes of the text searched: its offset and its length, 32 bits each. */
typedef struct txt_find_part
{
	uint32_t offset;
	uint32_t length;
} txt_find_part;

/* Parts the caller has room for. */
typedef struct txt_find_part_slice
{
	txt_find_part* p;
	size_t len;
} txt_find_part_slice;

typedef struct txt_find_result
{
	bool found;
	/* The runs of text that matched the words of sub, in order, at the start of the caller's parts: 0 unless found. */
	size_t count;
} txt_find_result;

/* Finds sub in text word by word: its first word where it first occurs, and each later word after the run before it, so
   "ab cd" finds "ab" and then "cd" after it. Each run's offset is moved on by parts_offset, and the runs are written to
   the start of parts. Reads text and sub, and writes parts and out. DD_TOO_SMALL, writing nothing to parts, when parts
   holds fewer than the runs found: out->count is then their number (sub's words always suffice). DD_INVALID_ARGUMENT,
   with out untouched, when text plus parts_offset is too large for the 32-bit offsets of a part. */
dd_status txt_ifind2(dd_string text, dd_string sub, size_t parts_offset, txt_find_part_slice parts,
                     txt_find_result* out);

/* ---- File selectors ----------------------------------------------------------------------------------------- */

/* The text part of a file selector: the folder it names, the wildcard its files match, and whether its subfolders are
   included. The root and the wildcard are views into the text it was parsed from, or static text for the default
   wildcard, and live as long as that text does. */
typedef struct txt_selector
{
	/* The folder as the text spells it. Not normalised: the path layer does that. */
	dd_string root;
	/* The pattern for the files: "*.*" unless the text names one. */
	dd_string wildcard;
	bool recursive;
} txt_selector;

/* The number of '*' that end text, counting past the separators among them. The first byte is never counted.
   *star_start is set to the index of the leftmost '*' counted, and is left alone when none is counted.
   Reads text. */
size_t txt_selector_count_ending_stars(dd_string text, size_t* star_start);

/* Splits text into a selector, with windows_path_semantics saying whether backslashes and drive letters are the path's.
   A text too short to hold a root gives an empty root, the default wildcard and no recursion. Reads text and writes
   out. */
void txt_selector_parse(dd_string text, bool windows_path_semantics, txt_selector* out);

/* The order of two selectors. folder_order is the path layer's comparison of the two roots, and decides when it is not
   zero. Otherwise a selector that does not recurse sorts first, and the wildcards then compare as txt_icmp orders them.
   Reads a and b. */
int32_t txt_selector_compare(int32_t folder_order, const txt_selector* a, const txt_selector* b);

#ifdef __cplusplus
}
#endif

#endif

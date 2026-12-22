// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the pure helpers for text that applications use: trimming, searching by prefix and suffix, splitting and
// joining, replacing, quoting, the words month names are written with, and the URLs in text. Numbers are in number.h.
//
// Nothing here allocates. A call that answers a view answers one of the text it was given. A call that makes text
// writes it into a slice the caller passes, out, and its length to *len, in one pass: when out is too short it answers
// DD_TOO_SMALL, leaves the bytes of out it wrote cleared to zeros, and *len is the length it needs, so a call with an
// empty out measures. out therefore holds no result, nor what it held before, after DD_TOO_SMALL, and must not overlap
// the text it is made from. A call that makes a list fills the caller's slice as list calls do: DD_TOO_SMALL writes
// nothing, with the count it needs. C17 that also compiles as C++.

#ifndef LIBDESKTOP_TEXT_STRINGS_H
#define LIBDESKTOP_TEXT_STRINGS_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The words month names and booleans are written with. An application that translates them passes its own set to the
   functions that take one. Every field is held by whoever holds the set. */
typedef struct txt_words
{
	dd_string month_january;
	dd_string month_february;
	dd_string month_march;
	dd_string month_april;
	dd_string month_may;
	dd_string month_june;
	dd_string month_july;
	dd_string month_august;
	dd_string month_september;
	dd_string month_october;
	dd_string month_november;
	dd_string month_december;
	dd_string month_short_jan;
	dd_string month_short_feb;
	dd_string month_short_mar;
	dd_string month_short_apr;
	dd_string month_short_may;
	dd_string month_short_jun;
	dd_string month_short_jul;
	dd_string month_short_aug;
	dd_string month_short_sep;
	dd_string month_short_oct;
	dd_string month_short_nov;
	dd_string month_short_dec;
	dd_string text_true;
	dd_string text_false;
} txt_words;

/* The English words. Static: never freed, never changed. */
const txt_words* txt_words_english(void);

/* The full name of month, 1 to 12 (clamped into that range): the English name, or with translate the name in words.
   Static or held by words. */
dd_string txt_month_name(const txt_words* words, int32_t month, bool translate);

/* The short name of month, under the same rules as txt_month_name. */
dd_string txt_month_short_name(const txt_words* words, int32_t month, bool translate);

/* The month, 1 to 12, that text names: its English full name, English short name, translated full name, or translated
   short name, each compared case-insensitively in that order. 0 when none matches. Reads text and words. */
int32_t txt_month_of(const txt_words* words, dd_string text);

/* ---- Trimming, prefixes and suffixes ------------------------------------------------------------------------ */

/* The text without its leading and trailing spaces, tabs, line feeds, carriage returns, form feeds, vertical tabs and
   zero bytes. Empty when nothing else is left. A view of s, which lives as long as s does. */
dd_string txt_str_trim(dd_string s);

/* Whether text holds at least one digit, and nothing but digits, points and commas. Reads text. */
bool txt_str_is_num(dd_string text);

/* Whether text begins with a digit, point, comma or minus sign. Reads text. */
bool txt_str_is_probably_num(dd_string text);

/* Whether text begins with prefix, each code point of prefix matching the code point of text that folds to the same
   value under txt_normalize_for_compare (wildcard.h). Malformed UTF-8 decodes as txt_utf8_pop decodes it. False when
   text is shorter in bytes than prefix. Reads text and prefix. */
bool txt_str_starts(dd_string text, dd_string prefix);

/* Whether text ends with suffix byte for byte, ASCII letters matched without regard to case. Reads text and suffix. */
bool txt_str_ends(dd_string text, dd_string suffix);

/* ---- Byte predicates and the words of a list ---------------------------------------------------------------- */

/* The byte predicates applied to text. Each tests one byte, and a byte of a multi-byte UTF-8 sequence matches none of
   the ASCII bytes named here. */
bool txt_str_is_separator(uint8_t c);        /* ';', ',', space, tab, carriage return or line feed */
bool txt_str_is_artist_separator(uint8_t c); /* ';', ',', tab, carriage return, line feed, backslash or slash */
bool txt_str_is_genre_separator(uint8_t c);  /* ';', tab, carriage return or line feed: genres keep '&' and spaces */
bool txt_str_is_white_space(uint8_t c);      /* space or tab */
bool txt_str_is_slash(uint8_t c);            /* backslash or slash */

/* Whether text, past its leading spaces and tabs, begins with '-'. Reads text. */
bool txt_str_is_exclude(dd_string text);

/* Whether every byte of text is below 0x80. Reads text. */
bool txt_str_is_ascii(dd_string text);

/* Whether text has no bytes, or begins with a zero byte. Reads text. */
bool txt_str_is_empty(dd_string text);

/* The text inside one pair of matching double or single quotes, or text itself. A view of text. */
dd_string txt_str_unquote(dd_string text);

/* A byte predicate that chooses where txt_str_split and txt_str_split_count cut a text. */
typedef bool (*txt_str_separator_fn)(uint8_t c);

/* The parts of text between the bytes pred names, as views of text in source order, written to the start of parts with
   their number in *count. A null pred means txt_str_is_separator. With detect_quotes, a double or single quote that
   opens a token is closed by the next matching quote that ends the token, and the text between them is the part. Empty
   parts are not made. DD_TOO_SMALL, writing nothing to parts, when parts holds fewer than the parts there are: *count
   is then their number. Reads text. */
dd_status txt_str_split(dd_string text, bool detect_quotes, txt_str_separator_fn pred, dd_slice_string parts,
                        size_t* count);

/* The number of parts txt_str_split makes of text with the same arguments. Reads text. */
size_t txt_str_split_count(dd_string text, bool detect_quotes, txt_str_separator_fn pred);

/* ---- Text built into the caller's storage ------------------------------------------------------------------ */

/* Text built by appending to it, in storage the caller passes. Every byte added is counted; those that fit are written
   and those past the end of storage dropped, so a builder over empty storage measures. The fields are the builder's. */
typedef struct txt_str_out
{
	dd_slice_u8 storage; /* where the text goes; may be empty */
	size_t len;          /* the bytes added so far, those that did not fit included; SIZE_MAX once that overflows */
} txt_str_out;

/* An empty text, to be built in storage, which the builder keeps a view of. Reads nothing. */
txt_str_out txt_str_out_make(dd_slice_u8 storage);

/* Appends s, or one byte. Reads s, writes out. */
void txt_str_out_add(txt_str_out* out, dd_string s);
void txt_str_out_byte(txt_str_out* out, uint8_t b);

/* Whether every byte added has fitted in the storage. Reads out. */
bool txt_str_out_fits(const txt_str_out* out);

/* The text built so far: the bytes that fitted, a view of the storage. Reads out. */
dd_string txt_str_out_text(const txt_str_out* out);

/* Appends s to out, after sep when out already holds text. With quote, and s needing quotes, s is wrapped in the quote
   its text does not hold - double quotes first - and added as it is when it holds both. An empty s adds nothing, not
   even sep. Reads s and sep, writes out. */
void txt_str_join(txt_str_out* out, dd_string s, dd_string sep, bool quote);

/* Every part joined in order with sep between them, as txt_str_join makes them, into out. Reads parts. */
dd_status txt_str_combine(dd_view_string parts, dd_string sep, bool quote, dd_slice_u8 out, size_t* len);

/* s1, then sep unless s1 is empty or already ends with sep, then s2; into out. Reads s1, s2 and sep. */
dd_status txt_str_combine2(dd_string s1, dd_string s2, dd_string sep, dd_slice_u8 out, size_t* len);

/* Whether s holds a colon, a space, a tab, or a quote. Reads s. */
bool txt_str_need_quotes(dd_string s);

/* s in the quote it does not hold when it needs quotes, and s itself otherwise or when it holds both kinds; into out.
   Reads s. */
dd_status txt_str_quote_if_white_space(dd_string s, dd_slice_u8 out, size_t* len);

/* s with every non-overlapping occurrence of find, from the left, replaced by replacement; into out. An empty find
   changes nothing. Reads s, find and replacement. */
dd_status txt_str_replace(dd_string s, dd_string find, dd_string replacement, dd_slice_u8 out, size_t* len);

/* The most bytes the hex text of a 64-bit value takes. */
enum
{
	TXT_STR_HEX_U64_MAX = 16
};

/* The hex text of bytes: two upper-case hex digits a byte. With significance_order the last byte comes first; with
   remove_leading_zeros the leading zero digits go, and text that is all zeros becomes "0". Into out. Reads data. */
dd_status txt_str_to_hex(dd_view_u8 data, bool significance_order, bool remove_leading_zeros, dd_slice_u8 out,
                         size_t* len);

/* The hex digits of a 32-bit or 64-bit value, most significant first, into out: TXT_STR_HEX_U64_MAX bytes always
   suffice. */
dd_status txt_str_to_hex_u32(uint32_t value, bool remove_leading_zeros, dd_slice_u8 out, size_t* len);
dd_status txt_str_to_hex_u64(uint64_t value, bool remove_leading_zeros, dd_slice_u8 out, size_t* len);

/* The value of the hex digits at the start of text, up to the first byte that is not one. Past eight digits the high
   bits are lost. Reads text. */
uint32_t txt_str_hex_to_num(dd_string text);

/* Appends the text for one token of txt_str_replace_tokens to out. It is called once for each token. A status other
   than DD_OK stops the replacement, and is the answer. */
typedef dd_status (*txt_str_substitute_fn)(void* ctx, dd_string token, txt_str_out* out);

/* text with each {token} replaced by what substitute appends for that token, into out. The token is the text between
   the braces, and a '{' with no '}' after it, and all that follows it, is copied as it is. Reads text. */
dd_status txt_str_replace_tokens(dd_string text, txt_str_substitute_fn substitute, void* ctx, dd_slice_u8 out,
                                 size_t* len);

/* The most bytes txt_str_format_count and txt_str_format_seconds write. */
enum
{
	TXT_STR_COUNT_MAX = 24,
	TXT_STR_SECONDS_MAX = 40
};

/* total in digits, or in thousands ("12k") or millions ("3m") above 900, rounded to the nearest unit. Zero is the empty
   text unless show_zero. Into out: TXT_STR_COUNT_MAX bytes always suffice. */
dd_status txt_str_format_count(uint64_t total, bool show_zero, dd_slice_u8 out, size_t* len);

/* "h:mm:ss" from an hour, "m:ss" from a minute, and the bare count below that. Into out: TXT_STR_SECONDS_MAX bytes
   always suffice. */
dd_status txt_str_format_seconds(int32_t seconds, dd_slice_u8 out, size_t* len);

/* ---- Links and user names in text --------------------------------------------------------------------------- */

/* The first link in text, which starts with https:// or http:// and runs to the first space, quote or the end. Empty
   when text holds none. A view of text. Reads text. */
dd_string txt_str_url_extract(dd_string text);

/* Where a link lies in its text: its first byte, and the byte after its last. */
typedef struct txt_str_range
{
	size_t start;
	size_t end;
} txt_str_range;

/* Ranges the caller has room for. */
typedef struct txt_str_range_slice
{
	txt_str_range* p;
	size_t len;
} txt_str_range_slice;

/* Where each link of text lies, in reading order: an http://, https:// or mailto: link at the start of a word, less the
   punctuation that ends a sentence and any closing bracket the link did not open. Written to the start of ranges, with
   their number in *count; DD_TOO_SMALL, writing nothing, when ranges holds fewer, and *count is their number. Reads
   text. */
dd_status txt_str_url_ranges(dd_string text, txt_str_range_slice ranges, size_t* count);

/* Each distinct link of text that txt_str_url_ranges finds, as a view of text, in reading order, written to the start
   of links with their number in *count. links must have room for every link txt_str_url_ranges finds, repeats
   included, and the entries the repeats held, after *count, are left empty: DD_TOO_SMALL, writing nothing, when it holds fewer, and *count is
   then that number. O(n log n) in the links, with no memory beyond links. Reads text. */
dd_status txt_str_url_extract_all(dd_string text, dd_slice_string links, size_t* count);

/* url percent-encoded for use in a query or a path: the unreserved characters (letters, digits, '~', '-', '_' and '.')
   pass, and every other byte becomes '%' and two upper-case hexadecimal digits. Into out. Reads url. */
dd_status txt_str_url_encode(dd_string url, dd_slice_u8 out, size_t* len);

/* message with the name after each \Users\, /Users/ and /home/ replaced by %user%, so text that leaves the machine does
   not carry the account; into out. The three are replaced in turn, each pass in scratch, which is restored before the
   call returns. DD_NO_MEMORY when scratch refuses. Reads message. */
dd_status txt_str_scrub_user_identity(dd_string message, dd_arena* scratch, dd_slice_u8 out, size_t* len);

#ifdef __cplusplus
}
#endif

#endif

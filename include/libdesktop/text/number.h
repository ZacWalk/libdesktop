// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: numbers and the text they are read from and written as: integers and doubles read from text, integers,
// booleans and doubles written as text, sizes rounded for display, rounding, and CRC-32C. Nothing here depends on the
// locale or allocates: text is written into the caller's slice, whose largest size is a constant here. C17 that also
// compiles as C++.

#ifndef LIBDESKTOP_TEXT_NUMBER_H
#define LIBDESKTOP_TEXT_NUMBER_H

#include "libdesktop/base.h"
#include "libdesktop/text/strings.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The most bytes an integer's text takes, a 64-bit value's with its sign; and the most a double's text takes, in the
   fixed form txt_number_double_text writes. */
enum
{
	TXT_NUMBER_INTEGER_TEXT_MAX = 20,
	TXT_NUMBER_DOUBLE_TEXT_MAX = 373
};

/* ---- Numbers as text ---------------------------------------------------------------------------------------- */

/* The decimal digits of value, with a minus sign before them when it is negative. Writes the text at the start of out
   and answers it in *text, which lies in out. TXT_NUMBER_INTEGER_TEXT_MAX bytes always suffice: DD_TOO_SMALL, writing
   nothing, when out holds fewer bytes than the text needs. Reads nothing. */
dd_status txt_number_int_text(int32_t value, dd_slice_u8 out, dd_string* text);
dd_status txt_number_uint_text(uint32_t value, dd_slice_u8 out, dd_string* text);
dd_status txt_number_int64_text(int64_t value, dd_slice_u8 out, dd_string* text);
dd_status txt_number_uint64_text(uint64_t value, dd_slice_u8 out, dd_string* text);

/* The true or the false word of words, which are English when words is null. The text is static, or held by words.
   Reads words. */
dd_string txt_number_bool_text(const txt_words* words, bool value);

/* value in fixed form with num_digits decimals, rounded to the nearest with ties to even from its exact binary value. A
   negative num_digits other than -1 counts as 0; -1 means six decimals with the trailing zeros dropped from a fraction.
   A value that is not finite, or whose text would pass TXT_NUMBER_DOUBLE_TEXT_MAX bytes, has the empty text. Writes the
   text at the start of out and answers it in *text, which lies in out; DD_TOO_SMALL, writing nothing, when out is
   shorter than the text. Reads nothing. */
dd_status txt_number_double_text(double value, int32_t num_digits, dd_slice_u8 out, dd_string* text);

/* ---- Numbers read from text --------------------------------------------------------------------------------- */

/* The integer the whole of text names: an optional '+' or '-', then one or more decimal digits, and nothing else, not
   even white space. Answers false, leaving *out as it was, for any other text and for a value past the range of
   int64. This is the reader for text that came from a person, a file or another program. Reads text, writes *out. */
bool txt_parse_int64(dd_string text, int64_t* out);

/* The integer the whole of text names by txt_parse_int64's rule, with no '-': false past UINT64_MAX. Reads text,
   writes *out. */
bool txt_parse_uint64(dd_string text, uint64_t* out);

/* The lenient readers below never fail and cannot tell 0 from text that names no number; each has its own rule, kept
   for the callers that rely on it. Prefer txt_parse_int64 and txt_parse_uint64. */

/* Lenient: the sign and the decimal digits at the start of text. 0 when there are none, or when they pass the range
   of int32. Reads text. */
int32_t txt_to_int(dd_string text);

/* Lenient: every decimal digit of text adds to the value, a '-' before the first digit makes it negative, and all else
   is passed over, so "2024-05-06" is 20240506. A value past the range of int64 is INT64_MAX, negated when the sign is
   minus. Reads text. */
int64_t txt_to_int64(dd_string text);

/* Lenient: every decimal digit of text adds to the value, and all else is passed over. A value past UINT32_MAX is
   UINT32_MAX. Reads text. */
uint32_t txt_to_uint(dd_string text);

/* The white space, sign, digits, point, fraction and exponent of text, read leniently: the digits are accumulated as
   doubles and scaled by repeated multiplication, so the result is not necessarily the nearest double to the decimal.
   Reads text. */
double txt_to_double(dd_string text);

/* The double the whole of text names, correctly rounded to the nearest double, ties to even, with no white space, no
   plus sign and no hexadecimal: the rules of C++'s from_chars. inf, infinity, nan and nan(...) are read in any case,
   and a minus sign is kept, as it is for -0. Answers false, leaving *out as it was, when text is not a number from its
   start to its end, when the number is past the range of a double, or when a nonzero text rounds to zero. Reads text,
   writes *out. */
bool txt_number_parse_double(dd_string text, double* out);

/* ---- Sizes and checksums ------------------------------------------------------------------------------------ */

/* A byte count in the largest unit it fills a fifth of, to one decimal place. */
typedef struct txt_number_size
{
	dd_string unit;       /* "KB", "MB", "GB" or "TB", static */
	dd_string short_unit; /* "K", "M", "G" or "T", static */
	uint64_t n;           /* the whole units */
	uint64_t dec;         /* the tenths of a unit, 0 to 9 */
	uint64_t div;         /* the bytes in one unit */
	int32_t rounded;      /* the count of units, rounded to the nearest whole */
} txt_number_size;

/* bytes as a count of the unit they fill a fifth of. Reads nothing. */
txt_number_size txt_number_round_size(uint64_t bytes);

/* The nearest integer to d, halves away from zero, and 0 for a value that is not normal. A value the 64-bit range
   cannot hold answers INT64_MIN, the value x86 converts it to. Reads d. */
int64_t txt_number_round64(double d);

/* (i + d / 2) / d: i divided by d, rounded to the nearest, halves up. d is not zero. Reads i and d. */
uint64_t txt_number_round64_u(uint64_t i, uint64_t d);

/* (i + d / 2) / d in signed arithmetic. d is not zero. Reads i and d. */
int64_t txt_number_round64_i(int64_t i, int64_t d);

/* The nearest integer to d as an int32, halves away from zero, and 0 for a value that is not normal. A value the 32-bit
   range cannot hold answers INT32_MIN, the value x86 converts it to. Reads d. */
int32_t txt_number_round32(double d);

/* txt_number_round32 of a float's value. Reads f. */
int32_t txt_number_round32_f(float f);

/* (i + d / 2) / d: i divided by d, rounded to the nearest, halves up. d is not zero. Reads i and d. */
int32_t txt_number_round32_i(int32_t i, int32_t d);

/* The bytes size stands for: n * div + dec * div / 10. Reads size. */
uint64_t txt_number_size_total(txt_number_size size);

/* The value a CRC-32C run starts from. */
static const uint32_t TXT_NUMBER_CRC32C_INIT = UINT32_C(0xFFFFFFFF);

/* CRC-32C (Castagnoli) of bytes, continued from crc with no inversion before or after. Reads bytes. */
uint32_t txt_number_crc32c_update(uint32_t crc, dd_view_u8 bytes);

/* CRC-32C of bytes: a run from TXT_NUMBER_CRC32C_INIT, inverted at the end. Reads bytes. */
uint32_t txt_number_crc32c(dd_view_u8 bytes);

#ifdef __cplusplus
}
#endif

#endif

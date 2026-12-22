// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: order and equality of text: the case-insensitive comparison, the natural order in which a run of digits
// compares by its value, a sort key that orders as the natural order does, and the case-insensitive FNV-1a hash that
// goes with them. Case is folded by case.h's tables, the same on every system, and malformed UTF-8 decodes by utf.h's
// rules. C17 that also compiles as C++.

#ifndef LIBDESKTOP_TEXT_COMPARE_H
#define LIBDESKTOP_TEXT_COMPARE_H

#include "libdesktop/base.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Compares a and b code point by code point with each lower-cased. Negative, zero or positive as a sorts before, equal
   to, or after b: -1 or 1 at the first code point that differs; where one text ends first, the difference of the last
   code points compared, the text that ran out counting as 0. The empty text sorts after every other. Reads a and b. */
int32_t txt_icmp(dd_string a, dd_string b);

/* The natural order of a and b: case-insensitive, except that a run of digits in each compares by its numeric value, so
   "file9" sorts before "file10". Leading zeros sort after a run without them. Texts that are otherwise equal, such as
   "File" and "file", order by their bytes, so only equal texts answer 0 and a sort's result does not depend on its
   input's order. -1, 0 or 1; the empty text sorts after every other. Reads a and b. */
int32_t txt_natural_cmp(dd_string a, dd_string b);

/* The sort key of s, written to the start of out, and its length in *len: the keys of two texts compare with memcmp,
   the shorter first where one is a prefix of the other, as txt_natural_cmp compares the texts, so a long list is folded
   once rather than at every comparison. The key holds the folded text and then s itself, so it is a little over twice
   s's length (a run of digits adds about 4 bytes). Written in one pass: DD_TOO_SMALL, with out cleared to zeros, when
   out is shorter, and *len is then the length it needs, so an empty out measures. Reads s. out must not overlap s. */
dd_status txt_natural_key(dd_string s, dd_slice_u8 out, size_t* len);

/* FNV-1a over the lower-cased code points of s, so spellings that differ only in case hash alike. The hash of the empty
   text is the FNV-1a offset basis. Reads s. */
uint32_t txt_fnv1a_i(dd_string s);

#ifdef __cplusplus
}
#endif

#endif

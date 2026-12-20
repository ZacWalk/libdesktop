// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: order and equality of text: the case-insensitive comparison, the natural order in which a run of digits
// compares by its value, and the case-insensitive FNV-1a hash that goes with them. C17 that also compiles as C++.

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
   "file9" sorts before "file10". Leading zeros sort after a run without them. -1, 0 or 1; the empty text sorts after
   every other. Reads a and b. */
int32_t txt_natural_cmp(dd_string a, dd_string b);

/* FNV-1a over the lower-cased code points of s, so spellings that differ only in case hash alike. The hash of the empty
   text is the FNV-1a offset basis. Reads s. */
uint32_t txt_fnv1a_i(dd_string s);

#ifdef __cplusplus
}
#endif

#endif

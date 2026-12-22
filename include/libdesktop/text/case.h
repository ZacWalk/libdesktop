// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: case mapping. txt_to_lower and txt_to_upper map one code point: ASCII by rule, the Basic Multilingual Plane
// by a table of the Unicode simple case mappings, and anything above U+FFFF unchanged. The mappings are libdesktop's
// own, not the C runtime's, so text compares, sorts and hashes alike on every system. The text forms map every code
// point of a UTF-8 text into the caller's slice, malformed bytes as U+FFFD (utf.h). Nothing here allocates. C17 that
// also compiles as C++.

#ifndef LIBDESKTOP_TEXT_CASE_H
#define LIBDESKTOP_TEXT_CASE_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The lower-case form of cp. Reads nothing. */
uint32_t txt_to_lower(uint32_t cp);

/* The upper-case form of cp. Reads nothing. */
uint32_t txt_to_upper(uint32_t cp);

/* s with every code point lower-cased, written to the start of out, and its length in *len. A code point's mapping may
   take more or fewer bytes than the code point, so the length can differ from s's. DD_TOO_SMALL, writing nothing to
   out, when out is shorter: *len is then the length it needs, so an empty out measures. Reads s. out must not overlap
   s. */
dd_status txt_lower_string(dd_string s, dd_slice_u8 out, size_t* len);

/* s with every code point upper-cased, into out in the same way. */
dd_status txt_upper_string(dd_string s, dd_slice_u8 out, size_t* len);

#ifdef __cplusplus
}
#endif

#endif

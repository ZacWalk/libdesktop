// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UTF-8 and UTF-16 - stepping through text by code point, counting and truncating it, validating it, and
// converting between the two forms. Malformed text has one rule everywhere: a byte that opens no well-formed sequence
// (by the Unicode Standard's table of well-formed byte sequences - no overlong form, surrogate, value above U+10FFFF or
// sequence cut short) decodes as U+FFFD on its own, and the text resumes at the next byte; a lone surrogate in UTF-16
// is U+FFFD. Every function here steps, counts and decodes by that rule, so they agree on any text. Positions are byte offsets into the text. Nothing here allocates: a conversion
// writes into the caller's slice, sized by the function beside it. C17 that also compiles as C++.

#ifndef LIBDESKTOP_TEXT_UTF_H
#define LIBDESKTOP_TEXT_UTF_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- UTF-8: code points, boundaries and stepping ------------------------------------------------------------ */

/* Whether b is a continuation byte of a UTF-8 sequence: (b & 0xC0) == 0x80. */
bool txt_utf8_is_continuation(uint8_t b);

/* The number of code points in s, as txt_utf8_pop reads them. Reads s. */
size_t txt_utf8_count(dd_string s);

/* The byte length of the first max_codepoints code points of s, or of all of s when it holds no more. Reads s. */
size_t txt_utf8_truncate(dd_string s, size_t max_codepoints);

/* The position just after the code point at pos, under the decoding rules of txt_utf8_pop: the length of the
   well-formed sequence at pos, or one byte when none starts there. pos must be at most s.len; at s.len the answer is
   s.len. Reads s. */
size_t txt_utf8_step(dd_string s, size_t pos);

/* The code point at pos, under the decoding rules of txt_utf8_pop: U+FFFD where no well-formed sequence starts, and 0
   at s.len. pos must be at most s.len. Reads s. */
uint32_t txt_utf8_decode(dd_string s, size_t pos);

/* The code point at *pos, which then moves past it by txt_utf8_step. At the end of s, returns 0 and leaves *pos.
   Reads s and writes *pos. */
uint32_t txt_utf8_pop(dd_string s, size_t* pos);

/* The code point boundary at or before pos: pos itself when it is one, else the start of the well-formed sequence that
   holds it. A boundary is a position txt_utf8_pop reaches from 0. pos must be at most s.len. Reads s. */
size_t txt_utf8_floor(dd_string s, size_t pos);

/* The first code point boundary after pos. At the end of s it answers pos. pos must be at most s.len. Reads s. */
size_t txt_utf8_next(dd_string s, size_t pos);

/* The last code point boundary before pos. At 0 it answers 0. pos must be at most s.len. Reads s. */
size_t txt_utf8_prev(dd_string s, size_t pos);

/* Writes the UTF-8 bytes of cp to out and answers their number, 1 to 4. A surrogate or a value above U+10FFFF is not a
   scalar value and is written as U+FFFD, so the bytes are always well-formed. Answers 0, with nothing written, when
   out holds fewer bytes than that needs. */
size_t txt_utf8_encode(uint32_t cp, dd_slice_u8 out);

/* Whether s is well-formed UTF-8: no overlong forms, no surrogates, nothing above U+10FFFF and no truncated sequence.
   The empty text is well-formed. Reads s. */
bool txt_utf8_valid(dd_string s);

/* ---- UTF-16 and UTF-8 conversion ---------------------------------------------------------------------------- */

/* The number of UTF-16 units that s converts to. Reads s. */
size_t txt_utf8_to_utf16_size(dd_string s);

/* Writes the UTF-16 units of s to out and answers their number in *units. A supplementary code point becomes a pair of
   units, and a byte that opens no well-formed sequence U+FFFD. Answers DD_TOO_SMALL, writing nothing to out and the units it needs to
   *units, when out is smaller than txt_utf8_to_utf16_size(s). Reads s, writes out and *units. */
dd_status txt_utf8_to_utf16(dd_string s, dd_slice_u16 out, size_t* units);

/* The number of UTF-8 bytes that s converts to. Reads s. */
size_t txt_utf16_to_utf8_size(dd_view_u16 s);

/* Writes the UTF-8 bytes of s to out and answers their number in *bytes. A pair of units becomes one code point, and a
   lone surrogate becomes U+FFFD. Answers DD_TOO_SMALL, writing nothing to out and the bytes it needs to *bytes, when
   out is smaller than txt_utf16_to_utf8_size(s). Reads s, writes out and *bytes. */
dd_status txt_utf16_to_utf8(dd_view_u16 s, dd_slice_u8 out, size_t* bytes);

/* Whether bytes hold UTF-16: a byte-order mark settles it, and without one the side the zero
   bytes of Latin text fall on says the byte order. Reads bytes. */
bool txt_utf16_detect(dd_view_u8 bytes);

/* The number of UTF-16 units that txt_utf16_from_bytes makes of bytes: its length less any byte-order mark, halved. */
size_t txt_utf16_from_bytes_size(dd_view_u8 bytes);

/* Writes the units of bytes to out, with any byte-order mark dropped: FE FF reads big-endian and FF FE little-endian.
   Without a mark they read big-endian when the first and third bytes are zero and the second and fourth are not both
   zero, and little-endian otherwise. Answers DD_TOO_SMALL, writing nothing, when out is smaller than
   txt_utf16_from_bytes_size(bytes). Reads bytes and writes out. */
dd_status txt_utf16_from_bytes(dd_view_u8 bytes, dd_slice_u16 out);

#ifdef __cplusplus
}
#endif

#endif

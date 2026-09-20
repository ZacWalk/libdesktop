// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: base64 text: RFC 4648's alphabet, padded. A decoder stops at the first '=' or byte outside the alphabet and
// is never an error, so any text decodes to the bytes before that point. Nothing here allocates: both write into the
// caller's slice, sized by the function beside each. C17 that also compiles as C++.

#ifndef LIBDESKTOP_TEXT_BASE64_H
#define LIBDESKTOP_TEXT_BASE64_H

#include "libdesktop/base.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The length of the base64 text of len bytes: four characters for each group of three bytes, a partial group padded.
   SIZE_MAX when that does not fit a size_t. Reads nothing. */
size_t txt_base64_encoded_size(size_t len);

/* Writes the base64 text of bytes to out, padding included, and answers its length in *written. out must hold
   txt_base64_encoded_size(bytes.len) bytes: DD_TOO_SMALL, writing nothing to out and that size to *written, when it
   holds fewer; DD_TOO_LARGE when the size does not fit a size_t. Reads bytes and writes out and *written. */
dd_status txt_base64_encode(dd_view_u8 bytes, dd_slice_u8 out, size_t* written);

/* The number of bytes txt_base64_decode writes for text. Reads text. */
size_t txt_base64_decoded_size(dd_string text);

/* Writes the bytes text decodes to, and answers their number in *written. Decoding reads the characters before the
   first '=' or the first byte that is not an ASCII letter or digit, '+' or '/', in groups of four: a group of four
   gives three bytes, a partial group of two or three gives one or two, and a single character gives none. DD_TOO_SMALL,
   writing nothing to out and that size to *written, when out holds fewer bytes than txt_base64_decoded_size(text).
   Reads text and writes out and *written. */
dd_status txt_base64_decode(dd_string text, dd_slice_u8 out, size_t* written);

#ifdef __cplusplus
}
#endif

#endif

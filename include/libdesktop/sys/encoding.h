// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: text encodings: UTF-8 and UTF-16 both ways, the Windows code page a web charset label names, bytes in a code
// page made UTF-8 (by the system's converter where it has one, and in UTF-16 here), and percent-encoding of a URL part.
// Results that are text are copied into an arena the caller passes, with a terminator kept past the end.

#ifndef LIBDESKTOP_SYS_ENCODING_H
#define LIBDESKTOP_SYS_ENCODING_H

#include "libdesktop/base.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The UTF-16 units of text, in the order they are written: the UTF-8 bytes of text decoded, a surrogate pair for each
// code point above U+FFFF. A malformed UTF-8 byte is written as U+FFFD. The result is a copy in arena.
dd_status sys_utf8_to_utf16(dd_string text, dd_arena* arena, dd_view_u16* units);
// The UTF-8 text of units, with the lone surrogates written as U+FFFD. A copy in arena.
dd_status sys_utf16_to_utf8(dd_view_u16 units, dd_arena* arena, dd_string* text);

// The Windows code page a charset label names (as web pages write it: "utf-8", "latin1", "shift_jis" and so on, in any
// case). Zero for an unknown label, so a caller applies its own default. UTF-8 is 65001.
uint32_t sys_charset_to_codepage(dd_string charset);

// The bytes in codepage made UTF-8, in arena. Code page 0 and UTF-8 leave them as they are; UTF-16 (1200 and 1201) is
// decoded here; any other code page is converted by the system where it has a converter, and what it cannot convert is
// left as it is.
dd_status sys_transcode_to_utf8(dd_view_u8 bytes, uint32_t codepage, dd_arena* arena, dd_string* text);

// The text with every byte outside RFC 3986's unreserved characters percent-encoded (uppercase hex), in arena.
dd_status sys_url_encode(dd_string text, dd_arena* arena, dd_string* encoded);

// The text in Unicode's composed form (NFC), in arena: by the system's normalizer on Windows; elsewhere the Hangul
// syllables composed from their conjoining jamo, and the rest left as it is. ASCII is copied as it is. Text the
// normalizer refuses is copied as it is.
dd_status sys_normalize_nfc(dd_string text, dd_arena* arena, dd_string* normalized);

#ifdef __cplusplus
}
#endif

#endif

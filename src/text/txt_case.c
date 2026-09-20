// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: case mapping: ASCII by rule, the rest of the Basic Multilingual Plane by the Unicode table in
// txt_case_table.c, the same on every host, and nothing above U+FFFF. The text forms map every code point into the
// caller's slice.

#include "libdesktop/text/case.h"

#include "txt_internal.h"

#include "libdesktop/text/utf.h"

uint32_t txt_to_lower(uint32_t cp)
{
	if (cp < 0x80)
	{
		return cp >= 'A' && cp <= 'Z' ? cp + ('a' - 'A') : cp;
	}
	if (cp > 0xFFFF)
	{
		return cp;
	}
	return txt_case_table_lower(cp);
}

uint32_t txt_to_upper(uint32_t cp)
{
	if (cp < 0x80)
	{
		return cp >= 'a' && cp <= 'z' ? cp - ('a' - 'A') : cp;
	}
	if (cp > 0xFFFF)
	{
		return cp;
	}
	return txt_case_table_upper(cp);
}

/* The length of s once every code point is mapped. */
static size_t txt_case_size(const dd_string s, const bool lower)
{
	size_t total = 0;
	size_t pos = 0;
	uint8_t scratch[4];
	while (pos < s.len)
	{
		const uint32_t cp = txt_utf8_pop(s, &pos);
		total += txt_utf8_encode(lower ? txt_to_lower(cp) : txt_to_upper(cp),
		                         ld_slice_u8_make(scratch, sizeof scratch));
	}
	return total;
}

static dd_status txt_case_text(const dd_string s, const bool lower, const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(len != NULL);
	const size_t total = txt_case_size(s, lower);
	if (total > out.len)
	{
		*len = total;
		return DD_TOO_SMALL;
	}
	size_t written = 0;
	size_t pos = 0;
	while (pos < s.len)
	{
		const uint32_t cp = txt_utf8_pop(s, &pos);
		written += txt_utf8_encode(lower ? txt_to_lower(cp) : txt_to_upper(cp),
		                           ld_slice_u8_sub(out, written, total - written));
	}
	LD_CHECK(written == total);
	*len = total;
	return DD_OK;
}

dd_status txt_lower_string(dd_string s, dd_slice_u8 out, size_t* len)
{
	return txt_case_text(s, true, out, len);
}

dd_status txt_upper_string(dd_string s, dd_slice_u8 out, size_t* len)
{
	return txt_case_text(s, false, out, len);
}

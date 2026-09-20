// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UTF-8 and UTF-16 read and written. Malformed text has one rule everywhere: a byte that opens no well-formed
// sequence decodes as U+FFFD on its own, and the text resumes at the next byte; a lone surrogate in UTF-16 is U+FFFD.

#include "libdesktop/text/utf.h"

/* The length of the well-formed sequence at pos, by the Unicode Standard's table of well-formed byte sequences, or 0
   when the bytes there do not open one: a stray continuation byte, C0, C1 or F5 to FF, a lead without the bytes it
   needs, an overlong form, a surrogate, or a value above U+10FFFF. pos must be below s.len. */
static size_t txt_utf8_sequence_at(dd_string s, size_t pos)
{
	const uint8_t lead = s.p[pos];
	if (lead < 0x80)
	{
		return 1;
	}
	size_t need = 0;
	uint8_t low = 0x80;
	uint8_t high = 0xBF;
	if (lead < 0xC2)
	{
		return 0;
	}
	if (lead < 0xE0)
	{
		need = 2;
	}
	else if (lead < 0xF0)
	{
		need = 3;
		low = lead == 0xE0 ? 0xA0 : 0x80;
		high = lead == 0xED ? 0x9F : 0xBF;
	}
	else if (lead < 0xF5)
	{
		need = 4;
		low = lead == 0xF0 ? 0x90 : 0x80;
		high = lead == 0xF4 ? 0x8F : 0xBF;
	}
	else
	{
		return 0;
	}
	if (need > s.len - pos || s.p[pos + 1] < low || s.p[pos + 1] > high)
	{
		return 0;
	}
	for (size_t i = 2; i < need; ++i)
	{
		if ((s.p[pos + i] & 0xC0) != 0x80)
		{
			return 0;
		}
	}
	return need;
}

/* The code point of the well-formed sequence of len bytes at b. */
static uint32_t txt_utf8_value(const uint8_t* b, size_t len)
{
	if (len == 1)
	{
		return b[0];
	}
	if (len == 2)
	{
		return ((uint32_t)(b[0] & 0x1F) << 6) | (uint32_t)(b[1] & 0x3F);
	}
	if (len == 3)
	{
		return ((uint32_t)(b[0] & 0x0F) << 12) | ((uint32_t)(b[1] & 0x3F) << 6) | (uint32_t)(b[2] & 0x3F);
	}
	return ((uint32_t)(b[0] & 0x07) << 18) | ((uint32_t)(b[1] & 0x3F) << 12) | ((uint32_t)(b[2] & 0x3F) << 6) |
	       (uint32_t)(b[3] & 0x3F);
}

/* The bytes cp takes in UTF-8, one to four. A value above U+10FFFF takes four. */
static size_t txt_utf8_width(uint32_t cp)
{
	if (cp < 0x80)
	{
		return 1;
	}
	if (cp < 0x800)
	{
		return 2;
	}
	if (cp < 0x10000)
	{
		return 3;
	}
	return 4;
}

/* Writes the txt_utf8_width(cp) bytes of cp to out, which must hold them. */
static void txt_utf8_write(uint32_t cp, uint8_t* out)
{
	if (cp < 0x80)
	{
		out[0] = (uint8_t)cp;
	}
	else if (cp < 0x800)
	{
		out[0] = (uint8_t)(0xC0 | (cp >> 6));
		out[1] = (uint8_t)(0x80 | (cp & 0x3F));
	}
	else if (cp < 0x10000)
	{
		out[0] = (uint8_t)(0xE0 | (cp >> 12));
		out[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (uint8_t)(0x80 | (cp & 0x3F));
	}
	else
	{
		out[0] = (uint8_t)((cp >> 18) | 0xF0);
		out[1] = (uint8_t)(((cp >> 12) & 0x3F) | 0x80);
		out[2] = (uint8_t)(((cp >> 6) & 0x3F) | 0x80);
		out[3] = (uint8_t)((cp & 0x3F) | 0x80);
	}
}

static bool txt_utf16_is_lead(uint32_t unit)
{
	return unit >= 0xD800 && unit <= 0xDBFF;
}

static bool txt_utf16_is_trail(uint32_t unit)
{
	return unit >= 0xDC00 && unit <= 0xDFFF;
}

/* The code point at *pos, which moves past it. A lead and a trail that follow each other are one code point, and a
   surrogate on its own is U+FFFD. */
static uint32_t txt_utf16_read(dd_view_u16 s, size_t* pos)
{
	LD_CHECK(*pos < s.len);
	const uint32_t unit = s.p[(*pos)++];
	if (txt_utf16_is_lead(unit))
	{
		if (*pos < s.len && txt_utf16_is_trail(s.p[*pos]))
		{
			const uint32_t trail = s.p[(*pos)++];
			return 0x10000 + ((unit - 0xD800) << 10) + (trail - 0xDC00);
		}
		return 0xFFFD;
	}
	return txt_utf16_is_trail(unit) ? 0xFFFD : unit;
}

/* The one or two units of the code point at *pos in s, which moves past what it read: a supplementary code point is a
   pair, and a byte that opens no well-formed sequence is U+FFFD. */
static size_t txt_utf8_units_at(dd_string s, size_t* pos, uint16_t units[2])
{
	const uint32_t cp = txt_utf8_pop(s, pos);
	if (cp > 0xFFFF)
	{
		units[0] = (uint16_t)((cp >> 10) + 0xD7C0);
		units[1] = (uint16_t)((cp & 0x3FF) + 0xDC00);
		return 2;
	}
	units[0] = (uint16_t)cp;
	return 1;
}

/* The byte-order mark of bytes: 2 when they open with FE FF or FF FE, and 0 otherwise. */
static size_t txt_utf16_mark_len(dd_view_u8 bytes)
{
	if (bytes.len < 2)
	{
		return 0;
	}
	if ((bytes.p[0] == 0xFE && bytes.p[1] == 0xFF) || (bytes.p[0] == 0xFF && bytes.p[1] == 0xFE))
	{
		return 2;
	}
	return 0;
}

bool txt_utf8_is_continuation(uint8_t b)
{
	return (b & 0xC0) == 0x80;
}

size_t txt_utf8_count(dd_string s)
{
	size_t count = 0;
	size_t pos = 0;
	while (pos < s.len)
	{
		pos = s.p[pos] < 0x80 ? pos + 1 : txt_utf8_step(s, pos);
		++count;
	}
	return count;
}

size_t txt_utf8_truncate(dd_string s, size_t max_codepoints)
{
	size_t pos = 0;
	for (size_t counted = 0; counted < max_codepoints && pos < s.len; ++counted)
	{
		pos = txt_utf8_step(s, pos);
	}
	return pos;
}

size_t txt_utf8_step(dd_string s, size_t pos)
{
	LD_CHECK(pos <= s.len);
	if (pos == s.len)
	{
		return s.len;
	}
	const size_t len = txt_utf8_sequence_at(s, pos);
	return pos + (len == 0 ? 1 : len);
}

uint32_t txt_utf8_decode(dd_string s, size_t pos)
{
	LD_CHECK(pos <= s.len);
	if (pos == s.len)
	{
		return 0;
	}
	const size_t len = txt_utf8_sequence_at(s, pos);
	return len == 0 ? 0xFFFD : txt_utf8_value(s.p + pos, len);
}

uint32_t txt_utf8_pop(dd_string s, size_t* pos)
{
	LD_CHECK(pos != NULL && *pos <= s.len);
	const size_t at = *pos;
	if (at == s.len)
	{
		return 0;
	}
	const uint8_t lead = s.p[at];
	if (lead < 0x80)
	{
		*pos = at + 1;
		return lead;
	}
	const size_t len = txt_utf8_sequence_at(s, at);
	if (len == 0)
	{
		*pos = at + 1;
		return 0xFFFD;
	}
	*pos = at + len;
	return txt_utf8_value(s.p + at, len);
}

size_t txt_utf8_floor(dd_string s, size_t pos)
{
	LD_CHECK(pos <= s.len);
	if (pos == s.len || !txt_utf8_is_continuation(s.p[pos]))
	{
		return pos;
	}
	/* A byte that is not a continuation always starts a code point, so only the sequence that may hold pos - one whose
	   lead is at most three bytes back - is looked at. */
	size_t lead = pos;
	for (size_t back = 0; back < 3 && lead > 0 && txt_utf8_is_continuation(s.p[lead]); ++back)
	{
		--lead;
	}
	if (lead != pos && txt_utf8_sequence_at(s, lead) > pos - lead)
	{
		return lead;
	}
	return pos;
}

size_t txt_utf8_next(dd_string s, size_t pos)
{
	LD_CHECK(pos <= s.len);
	if (pos == s.len)
	{
		return pos;
	}
	return txt_utf8_step(s, txt_utf8_floor(s, pos));
}

size_t txt_utf8_prev(dd_string s, size_t pos)
{
	LD_CHECK(pos <= s.len);
	if (pos == 0)
	{
		return 0;
	}
	return txt_utf8_floor(s, pos - 1);
}

size_t txt_utf8_encode(uint32_t cp, dd_slice_u8 out)
{
	const uint32_t scalar = cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF) ? 0xFFFD : cp;
	const size_t width = txt_utf8_width(scalar);
	if (out.len < width)
	{
		return 0;
	}
	txt_utf8_write(scalar, out.p);
	return width;
}

bool txt_utf8_valid(dd_string s)
{
	size_t pos = 0;
	while (pos < s.len)
	{
		const size_t len = txt_utf8_sequence_at(s, pos);
		if (len == 0)
		{
			return false;
		}
		pos += len;
	}
	return true;
}

size_t txt_utf8_to_utf16_size(dd_string s)
{
	size_t units = 0;
	size_t pos = 0;
	uint16_t pair[2];
	while (pos < s.len)
	{
		units += txt_utf8_units_at(s, &pos, pair);
	}
	return units;
}

dd_status txt_utf8_to_utf16(dd_string s, dd_slice_u16 out, size_t* units)
{
	const size_t need = txt_utf8_to_utf16_size(s);
	if (out.len < need)
	{
		*units = need;
		return DD_TOO_SMALL;
	}
	size_t written = 0;
	size_t pos = 0;
	uint16_t pair[2];
	while (pos < s.len)
	{
		const size_t count = txt_utf8_units_at(s, &pos, pair);
		LD_CHECK(count <= out.len - written);
		for (size_t i = 0; i < count; ++i)
		{
			out.p[written++] = pair[i];
		}
	}
	*units = written;
	return DD_OK;
}

size_t txt_utf16_to_utf8_size(dd_view_u16 s)
{
	size_t bytes = 0;
	size_t pos = 0;
	while (pos < s.len)
	{
		bytes += txt_utf8_width(txt_utf16_read(s, &pos));
	}
	return bytes;
}

dd_status txt_utf16_to_utf8(dd_view_u16 s, dd_slice_u8 out, size_t* bytes)
{
	const size_t need = txt_utf16_to_utf8_size(s);
	if (out.len < need)
	{
		*bytes = need;
		return DD_TOO_SMALL;
	}
	size_t written = 0;
	size_t pos = 0;
	while (pos < s.len)
	{
		const uint32_t cp = txt_utf16_read(s, &pos);
		const size_t width = txt_utf8_width(cp);
		LD_CHECK(width <= out.len - written);
		txt_utf8_write(cp, out.p + written);
		written += width;
	}
	*bytes = written;
	return DD_OK;
}

bool txt_utf16_detect(dd_view_u8 bytes)
{
	if (bytes.len < 2)
	{
		return false;
	}
	if (bytes.p[0] == 0xFF && bytes.p[1] == 0xFE)
	{
		/* UTF-32 little-endian opens with the same two bytes, so its mark is told apart before this one is believed. */
		return !(bytes.len >= 4 && bytes.p[2] == 0 && bytes.p[3] == 0);
	}
	if (bytes.p[0] == 0xFE && bytes.p[1] == 0xFF)
	{
		return true;
	}
	if (bytes.len < 4)
	{
		return false;
	}
	return (bytes.p[0] == 0 && bytes.p[2] == 0) || (bytes.p[1] == 0 && bytes.p[3] == 0);
}

size_t txt_utf16_from_bytes_size(dd_view_u8 bytes)
{
	if (bytes.len < 2)
	{
		return 0;
	}
	return (bytes.len - txt_utf16_mark_len(bytes)) / 2;
}

dd_status txt_utf16_from_bytes(dd_view_u8 bytes, dd_slice_u16 out)
{
	const size_t units = txt_utf16_from_bytes_size(bytes);
	if (out.len < units)
	{
		return DD_TOO_SMALL;
	}
	if (units == 0)
	{
		return DD_OK;
	}
	const size_t mark = txt_utf16_mark_len(bytes);
	/* Without a mark, the bytes read big-endian when the first and third bytes are zero and the second and fourth are
	   not both zero, so "00 00 00 00" reads little-endian. */
	bool big_endian;
	if (mark != 0)
	{
		big_endian = bytes.p[0] == 0xFE;
	}
	else
	{
		big_endian = bytes.len >= 4 && bytes.p[0] == 0 && bytes.p[2] == 0 && !(bytes.p[1] == 0 && bytes.p[3] == 0);
	}
	for (size_t i = 0; i < units; ++i)
	{
		const uint8_t first = bytes.p[mark + 2 * i];
		const uint8_t second = bytes.p[mark + 2 * i + 1];
		out.p[i] = big_endian ? (uint16_t)(((uint32_t)first << 8) | second)
		                      : (uint16_t)(((uint32_t)second << 8) | first);
	}
	return DD_OK;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UTF-8 and UTF-16 read and written. Malformed text takes fixed replacements: a stray byte
// decodes as '?', a sequence cut short by the end of the text as 0, and a lone surrogate as U+FFFD.

#include "libdesktop/text/utf.h"

/* The states of the validating automaton: S between code points, A to G while a sequence still owes bytes,
   and X once a byte cannot follow. */
enum txt_utf8_state
{
	TXT_UTF8_S,
	TXT_UTF8_A,
	TXT_UTF8_B,
	TXT_UTF8_C,
	TXT_UTF8_D,
	TXT_UTF8_E,
	TXT_UTF8_F,
	TXT_UTF8_G,
	TXT_UTF8_X,
	TXT_UTF8_STATES
};

/* The row of the automaton a byte reads: ASCII, the continuation bytes by the range a second byte may take, and each
   lead byte by the sequence it opens. */
static uint8_t txt_utf8_class_of(uint8_t b)
{
	if (b < 0x80)
	{
		return 0;
	}
	if (b < 0x90)
	{
		return 1;
	}
	if (b < 0xA0)
	{
		return 2;
	}
	if (b < 0xC0)
	{
		return 3;
	}
	if (b < 0xC2)
	{
		return 4;
	}
	if (b < 0xE0)
	{
		return 5;
	}
	if (b == 0xE0)
	{
		return 6;
	}
	if (b < 0xED)
	{
		return 7;
	}
	if (b == 0xED)
	{
		return 8;
	}
	if (b < 0xF0)
	{
		return 7;
	}
	if (b == 0xF0)
	{
		return 9;
	}
	if (b < 0xF4)
	{
		return 10;
	}
	if (b == 0xF4)
	{
		return 11;
	}
	return 4;
}

/* The state each class moves to from each state: a row per class, a column per state. */
// clang-format off
static const uint8_t txt_utf8_transition[12][TXT_UTF8_STATES] = {
	{TXT_UTF8_S, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_X, TXT_UTF8_S, TXT_UTF8_A, TXT_UTF8_X, TXT_UTF8_A, TXT_UTF8_B, TXT_UTF8_X, TXT_UTF8_B, TXT_UTF8_X},
	{TXT_UTF8_X, TXT_UTF8_S, TXT_UTF8_A, TXT_UTF8_X, TXT_UTF8_A, TXT_UTF8_B, TXT_UTF8_B, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_X, TXT_UTF8_S, TXT_UTF8_A, TXT_UTF8_A, TXT_UTF8_X, TXT_UTF8_B, TXT_UTF8_B, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_A, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_C, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_B, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_D, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_F, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_E, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X},
	{TXT_UTF8_G, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X, TXT_UTF8_X},
};
// clang-format on

/* The bytes the sequence a lead byte opens takes: 2, 3 or 4 for a lead, and 1 for ASCII and for a
   stray byte, which decodes alone. */
static size_t txt_utf8_sequence_len(uint8_t lead)
{
	if ((lead & 0xE0) == 0xC0)
	{
		return 2;
	}
	if ((lead & 0xF0) == 0xE0)
	{
		return 3;
	}
	if ((lead & 0xF8) == 0xF0)
	{
		return 4;
	}
	return 1;
}

/* The low six bits of a continuation byte, taken as they are: the byte is not checked to be one. */
static uint32_t txt_utf8_payload(uint8_t b)
{
	return (uint32_t)(b & 0x3F);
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

/* The one or two units of the code point at *pos in s, which moves past what it read. A supplementary code point is a
   pair. A surrogate written in UTF-8 is U+FFFD, unless it leads a pair with a trail after it: text from Java tools
   encodes a pair as two surrogates (CESU-8), and that pair keeps its meaning. */
static size_t txt_utf8_units_at(dd_string s, size_t* pos, uint16_t units[2])
{
	const uint32_t cp = txt_utf8_pop(s, pos);
	if (cp > 0xFFFF)
	{
		units[0] = (uint16_t)((cp >> 10) + 0xD7C0);
		units[1] = (uint16_t)((cp & 0x3FF) + 0xDC00);
		return 2;
	}
	if (txt_utf16_is_lead(cp) || txt_utf16_is_trail(cp))
	{
		if (txt_utf16_is_lead(cp) && *pos < s.len && txt_utf16_is_trail(txt_utf8_decode(s, *pos)))
		{
			units[0] = (uint16_t)cp;
			units[1] = (uint16_t)txt_utf8_pop(s, pos);
			return 2;
		}
		units[0] = 0xFFFD;
		return 1;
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
	for (size_t i = 0; i < s.len; ++i)
	{
		if (!txt_utf8_is_continuation(s.p[i]))
		{
			++count;
		}
	}
	return count;
}

size_t txt_utf8_truncate(dd_string s, size_t max_codepoints)
{
	size_t counted = 0;
	for (size_t i = 0; i < s.len; ++i)
	{
		if (txt_utf8_is_continuation(s.p[i]))
		{
			continue;
		}
		if (counted >= max_codepoints)
		{
			return i;
		}
		++counted;
	}
	return s.len;
}

size_t txt_utf8_step(dd_string s, size_t pos)
{
	LD_CHECK(pos <= s.len);
	if (pos == s.len)
	{
		return s.len;
	}
	const size_t need = txt_utf8_sequence_len(s.p[pos]);
	return need > s.len - pos ? s.len : pos + need;
}

uint32_t txt_utf8_decode(dd_string s, size_t pos)
{
	LD_CHECK(pos <= s.len);
	if (pos == s.len)
	{
		return 0;
	}
	const uint8_t lead = s.p[pos];
	const size_t need = txt_utf8_sequence_len(lead);
	if (need == 1)
	{
		return lead < 0x80 ? lead : '?';
	}
	if (need > s.len - pos)
	{
		return 0;
	}
	const uint8_t* b = s.p + pos;
	if (need == 2)
	{
		return ((uint32_t)(lead & 0x1F) << 6) | txt_utf8_payload(b[1]);
	}
	if (need == 3)
	{
		return ((uint32_t)(lead & 0x0F) << 12) | (txt_utf8_payload(b[1]) << 6) | txt_utf8_payload(b[2]);
	}
	return ((uint32_t)(lead & 0x0F) << 18) | (txt_utf8_payload(b[1]) << 12) | (txt_utf8_payload(b[2]) << 6) |
	       txt_utf8_payload(b[3]);
}

uint32_t txt_utf8_pop(dd_string s, size_t* pos)
{
	const uint32_t cp = txt_utf8_decode(s, *pos);
	*pos = txt_utf8_step(s, *pos);
	return cp;
}

size_t txt_utf8_next(dd_string s, size_t pos)
{
	LD_CHECK(pos <= s.len);
	if (pos >= s.len)
	{
		return pos;
	}
	++pos;
	while (pos < s.len && txt_utf8_is_continuation(s.p[pos]))
	{
		++pos;
	}
	return pos;
}

size_t txt_utf8_prev(dd_string s, size_t pos)
{
	LD_CHECK(pos <= s.len);
	if (pos == 0)
	{
		return 0;
	}
	--pos;
	while (pos > 0 && txt_utf8_is_continuation(s.p[pos]))
	{
		--pos;
	}
	return pos;
}

size_t txt_utf8_encode(uint32_t cp, dd_slice_u8 out)
{
	const size_t width = txt_utf8_width(cp);
	if (out.len < width)
	{
		return 0;
	}
	txt_utf8_write(cp, out.p);
	return width;
}

bool txt_utf8_valid(dd_string s)
{
	uint8_t state = TXT_UTF8_S;
	for (size_t i = 0; i < s.len && state != TXT_UTF8_X; ++i)
	{
		state = txt_utf8_transition[txt_utf8_class_of(s.p[i])][state];
	}
	return state == TXT_UTF8_S;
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

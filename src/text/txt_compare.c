// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: order and hashing of text: the case-insensitive comparison, the natural order in which runs of digits
// compare by value, its sort key, and the FNV-1a hash over lower-cased code points. ASCII is folded a byte at a time.

#include "libdesktop/text/compare.h"

#include "txt_internal.h"

#include "libdesktop/text/case.h"
#include "libdesktop/text/utf.h"

#include <string.h>

static bool txt_compare_is_digit(uint32_t cp)
{
	return cp >= '0' && cp <= '9';
}

/* Compares the digit runs that start at *ia and *ib, moving both past them. Leading zeros are skipped and counted
   first: a longer run is the larger number, runs of equal length compare digit by digit, and of equal runs the one
   with fewer leading zeros comes first. */
static int32_t txt_compare_digit_runs(dd_string a, size_t* ia, dd_string b, size_t* ib)
{
	size_t i = *ia;
	size_t j = *ib;
	size_t zeros_a = 0;
	size_t zeros_b = 0;
	while (i < a.len && a.p[i] == '0')
	{
		++i;
		++zeros_a;
	}
	while (j < b.len && b.p[j] == '0')
	{
		++j;
		++zeros_b;
	}
	const size_t start_a = i;
	const size_t start_b = j;
	while (i < a.len && txt_compare_is_digit(a.p[i]))
	{
		++i;
	}
	while (j < b.len && txt_compare_is_digit(b.p[j]))
	{
		++j;
	}
	*ia = i;
	*ib = j;

	const size_t digits_a = i - start_a;
	const size_t digits_b = j - start_b;
	if (digits_a != digits_b)
	{
		return digits_a < digits_b ? -1 : 1;
	}
	for (size_t k = 0; k < digits_a; ++k)
	{
		const uint8_t da = a.p[start_a + k];
		const uint8_t db = b.p[start_b + k];
		if (da != db)
		{
			return da < db ? -1 : 1;
		}
	}
	if (zeros_a != zeros_b)
	{
		return zeros_a < zeros_b ? -1 : 1;
	}
	return 0;
}

static uint32_t txt_compare_ascii_lower(const uint8_t b)
{
	return b >= 'A' && b <= 'Z' ? (uint32_t)b + ('a' - 'A') : b;
}

/* The lower-cased code point at *pos, moving past it: a byte at a time while the text is ASCII. */
static uint32_t txt_compare_pop_lower(const dd_string s, size_t* pos)
{
	const uint8_t b = s.p[*pos];
	if (b < 0x80)
	{
		++*pos;
		return txt_compare_ascii_lower(b);
	}
	return txt_to_lower(txt_utf8_pop(s, pos));
}

int32_t txt_icmp(dd_string a, dd_string b)
{
	if (a.len == 0 && b.len == 0)
	{
		return 0;
	}
	if (a.len == 0)
	{
		return 1;
	}
	if (b.len == 0)
	{
		return -1;
	}

	uint32_t cl = 0;
	uint32_t cr = 0;
	size_t ia = 0;
	size_t ib = 0;
	while (ia < a.len && ib < b.len)
	{
		cl = txt_compare_pop_lower(a, &ia);
		cr = txt_compare_pop_lower(b, &ib);
		if (cl < cr)
		{
			return -1;
		}
		if (cl > cr)
		{
			return 1;
		}
	}
	/* The text that runs out answers with the last code point of the other, so the value says more than its sign. If
	   that code point was 0 (an embedded NUL), still order the shorter text before the longer one so the relation stays
	   transitive. */
	if (ia == a.len && ib == b.len)
	{
		return 0;
	}
	if (ia == a.len)
	{
		return cr != 0 ? -(int32_t)cr : -1;
	}
	return cl != 0 ? (int32_t)cl : 1;
}

/* The natural order before its tie-break: runs of digits by value, the rest case-insensitively. A digit is an ASCII
   byte, since no other byte decodes to one. */
static int32_t txt_natural_primary(dd_string a, dd_string b)
{
	size_t ia = 0;
	size_t ib = 0;
	while (ia < a.len && ib < b.len)
	{
		if (txt_compare_is_digit(a.p[ia]) && txt_compare_is_digit(b.p[ib]))
		{
			const int32_t order = txt_compare_digit_runs(a, &ia, b, &ib);
			if (order != 0)
			{
				return order;
			}
			continue;
		}
		const uint32_t cl = txt_compare_pop_lower(a, &ia);
		const uint32_t cr = txt_compare_pop_lower(b, &ib);
		if (cl < cr)
		{
			return -1;
		}
		if (cl > cr)
		{
			return 1;
		}
	}
	if (ia < a.len)
	{
		return 1;
	}
	if (ib < b.len)
	{
		return -1;
	}
	return 0;
}

int32_t txt_natural_cmp(dd_string a, dd_string b)
{
	if (a.len == 0 || b.len == 0)
	{
		return a.len == b.len ? 0 : a.len == 0 ? 1 : -1;
	}
	const int32_t order = txt_natural_primary(a, b);
	if (order != 0)
	{
		return order;
	}
	/* Texts the order holds equal, such as "File" and "file", fall back to their bytes, so a sort is the same every
	   time whatever order its input came in. */
	const size_t common = a.len < b.len ? a.len : b.len;
	const int bytes = memcmp(a.p, b.p, common);
	if (bytes != 0)
	{
		return bytes < 0 ? -1 : 1;
	}
	return a.len == b.len ? 0 : a.len < b.len ? -1 : 1;
}

/* The sort key is written through an escape, so that a byte of the order's part can never be mistaken for the end
   of it: 00 is written 00 FF, and the part ends with 00 00, which sorts before anything that continues it. */
static void txt_natural_key_byte(txt_str_out* out, const uint8_t b)
{
	txt_str_out_byte(out, b);
	if (b == 0)
	{
		txt_str_out_byte(out, 0xFF);
	}
}

/* A count, in an order-preserving form with no zero byte: the number of its base-255 digits, then each digit plus 1,
   most significant first. */
static void txt_natural_key_count(txt_str_out* out, const size_t value)
{
	uint8_t digits[sizeof(size_t) + 1];
	size_t n = 0;
	size_t rest = value;
	do
	{
		digits[n++] = (uint8_t)(rest % 255 + 1);
		rest /= 255;
	} while (rest != 0);
	txt_str_out_byte(out, (uint8_t)n);
	while (n > 0)
	{
		txt_str_out_byte(out, digits[--n]);
	}
}

static dd_status txt_natural_key_build(txt_str_out* out, const void* args)
{
	const dd_string s = *(const dd_string*)args;
	if (s.len == 0)
	{
		/* The empty text sorts after every other, and every other's key starts below FF. */
		txt_str_out_byte(out, 0xFF);
	}
	size_t pos = 0;
	while (pos < s.len)
	{
		if (txt_compare_is_digit(s.p[pos]))
		{
			/* A run: the byte '0', which sorts among the other code points where the run's first digit does, then
			   the count of its digits past its leading zeros, those digits, and the count of its leading zeros. */
			size_t zeros = 0;
			while (pos < s.len && s.p[pos] == '0')
			{
				++pos;
				++zeros;
			}
			const size_t start = pos;
			while (pos < s.len && txt_compare_is_digit(s.p[pos]))
			{
				++pos;
			}
			txt_natural_key_byte(out, '0');
			txt_natural_key_count(out, pos - start);
			txt_str_out_add(out, ld_string_make(s.p + start, pos - start));
			txt_natural_key_count(out, zeros);
			continue;
		}
		uint8_t bytes[4];
		const uint32_t cp = txt_compare_pop_lower(s, &pos);
		const size_t n = txt_utf8_encode(cp, ld_slice_u8_make(bytes, sizeof bytes));
		for (size_t i = 0; i < n; ++i)
		{
			txt_natural_key_byte(out, bytes[i]);
		}
	}
	txt_str_out_byte(out, 0);
	txt_str_out_byte(out, 0);
	txt_str_out_add(out, s);
	return DD_OK;
}

dd_status txt_natural_key(dd_string s, dd_slice_u8 out, size_t* len)
{
	return txt_build(txt_natural_key_build, &s, out, len);
}

uint32_t txt_fnv1a_i(dd_string s)
{
	uint32_t hash = UINT32_C(2166136261);
	size_t pos = 0;
	while (pos < s.len)
	{
		hash ^= txt_compare_pop_lower(s, &pos);
		hash *= UINT32_C(16777619);
	}
	return hash;
}

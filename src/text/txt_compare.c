// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: order and hashing of text: the case-insensitive comparison, the natural order in which runs of digits
// compare by value, and the FNV-1a hash over lower-cased code points.

#include "libdesktop/text/compare.h"

#include "libdesktop/text/case.h"
#include "libdesktop/text/utf.h"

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
		cl = txt_to_lower(txt_utf8_pop(a, &ia));
		cr = txt_to_lower(txt_utf8_pop(b, &ib));
		if (cl < cr)
		{
			return -1;
		}
		if (cl > cr)
		{
			return 1;
		}
	}
	/* The text that runs out answers with the last code point of the other, so the value says more than its sign. */
	if (ia == a.len)
	{
		cl = 0;
	}
	if (ib == b.len)
	{
		cr = 0;
	}
	return (int32_t)cl - (int32_t)cr;
}

int32_t txt_natural_cmp(dd_string a, dd_string b)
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

	size_t ia = 0;
	size_t ib = 0;
	while (ia < a.len && ib < b.len)
	{
		if (txt_compare_is_digit(txt_utf8_decode(a, ia)) && txt_compare_is_digit(txt_utf8_decode(b, ib)))
		{
			const size_t before_a = ia;
			const size_t before_b = ib;
			const int32_t order = txt_compare_digit_runs(a, &ia, b, &ib);
			if (order != 0)
			{
				return order;
			}
			/* A pair of empty runs moves nothing: a lead byte such as C0 B0 decodes to a digit without being a digit
			   byte. Such a pair is compared as characters instead, so the loop always moves on. */
			if (ia != before_a || ib != before_b)
			{
				continue;
			}
		}
		const uint32_t cl = txt_to_lower(txt_utf8_pop(a, &ia));
		const uint32_t cr = txt_to_lower(txt_utf8_pop(b, &ib));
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

uint32_t txt_fnv1a_i(dd_string s)
{
	uint32_t hash = UINT32_C(2166136261);
	size_t pos = 0;
	while (pos < s.len)
	{
		hash ^= txt_to_lower(txt_utf8_pop(s, &pos));
		hash *= UINT32_C(16777619);
	}
	return hash;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: numbers: integers and doubles read from text, integers, bools and doubles written as text, size rounding and
// CRC-32C. A double is written from its exact binary value by a small big-integer
// arithmetic, so no floating-point rounding and no locale takes part.

#include "libdesktop/text/number.h"
#include "txt_internal.h"

#include <float.h>
#include <string.h>

/* Big unsigned integers, for the exact arithmetic of a double's digits and of its binary value. A number is its words,
   least significant first, and n of them are in use: the top one is not zero, and n is zero for zero. 160 words hold
   5120 bits, the largest product a parse forms. */
enum
{
	TXT_NUMBER_BIG_WORDS = 160,
	TXT_NUMBER_DECIMAL_MAX = 9 * 180
};

typedef struct txt_number_big
{
	uint32_t w[TXT_NUMBER_BIG_WORDS];
	size_t n;
} txt_number_big;

static void txt_number_big_trim(txt_number_big* b)
{
	while (b->n != 0 && b->w[b->n - 1] == 0)
	{
		--b->n;
	}
}

static void txt_number_big_set(txt_number_big* b, const uint64_t value)
{
	b->w[0] = (uint32_t)value;
	b->w[1] = (uint32_t)(value >> 32);
	b->n = 2;
	txt_number_big_trim(b);
}

static void txt_number_big_copy(txt_number_big* out, const txt_number_big* in)
{
	out->n = in->n;
	if (in->n != 0)
	{
		memcpy(out->w, in->w, in->n * sizeof(uint32_t));
	}
}

/* b = b * m + add, for m and add below 2^32. */
static void txt_number_big_mul_add(txt_number_big* b, const uint32_t m, const uint32_t add)
{
	uint64_t carry = add;
	for (size_t i = 0; i < b->n; ++i)
	{
		const uint64_t t = (uint64_t)b->w[i] * m + carry;
		b->w[i] = (uint32_t)t;
		carry = t >> 32;
	}
	if (carry != 0)
	{
		LD_CHECK(b->n < TXT_NUMBER_BIG_WORDS);
		b->w[b->n++] = (uint32_t)carry;
	}
	txt_number_big_trim(b);
}

/* b times 10^k. */
static void txt_number_big_mul_pow10(txt_number_big* b, size_t k)
{
	for (; k >= 9; k -= 9)
	{
		txt_number_big_mul_add(b, 1000000000u, 0);
	}
	uint32_t p = 1;
	for (size_t i = 0; i < k; ++i)
	{
		p *= 10u;
	}
	if (k != 0)
	{
		txt_number_big_mul_add(b, p, 0);
	}
}

/* out = a << bits. out and a are distinct. */
static void txt_number_big_shl(txt_number_big* out, const txt_number_big* a, const size_t bits)
{
	LD_CHECK(out != a);
	if (a->n == 0)
	{
		out->n = 0;
		return;
	}
	const size_t words = bits / 32;
	const uint32_t shift = (uint32_t)(bits % 32);
	const size_t n = a->n + words + 1;
	LD_CHECK(n <= TXT_NUMBER_BIG_WORDS);
	for (size_t i = 0; i < n; ++i)
	{
		out->w[i] = 0;
	}
	for (size_t i = 0; i < a->n; ++i)
	{
		const uint64_t v = (uint64_t)a->w[i] << shift;
		out->w[i + words] |= (uint32_t)v;
		out->w[i + words + 1] |= (uint32_t)(v >> 32);
	}
	out->n = n;
	txt_number_big_trim(out);
}

/* out = a >> bits: the whole part of a / 2^bits. out and a are distinct. */
static void txt_number_big_shr(txt_number_big* out, const txt_number_big* a, const size_t bits)
{
	LD_CHECK(out != a);
	const size_t words = bits / 32;
	if (words >= a->n)
	{
		out->n = 0;
		return;
	}
	const uint32_t shift = (uint32_t)(bits % 32);
	const size_t n = a->n - words;
	for (size_t i = 0; i < n; ++i)
	{
		uint64_t v = a->w[i + words];
		if (i + words + 1 < a->n)
		{
			v |= (uint64_t)a->w[i + words + 1] << 32;
		}
		out->w[i] = (uint32_t)(v >> shift);
	}
	out->n = n;
	txt_number_big_trim(out);
}

/* The number of bits b needs: 0 for zero. */
static int64_t txt_number_big_bits(const txt_number_big* b)
{
	if (b->n == 0)
	{
		return 0;
	}
	uint32_t top = b->w[b->n - 1];
	int64_t bits = (int64_t)(b->n - 1) * 32;
	while (top != 0)
	{
		++bits;
		top >>= 1;
	}
	return bits;
}

/* -1, 0 or 1 as a is below, equal to or above b. */
static int32_t txt_number_big_cmp(const txt_number_big* a, const txt_number_big* b)
{
	if (a->n != b->n)
	{
		return a->n < b->n ? -1 : 1;
	}
	for (size_t i = a->n; i-- > 0;)
	{
		if (a->w[i] != b->w[i])
		{
			return a->w[i] < b->w[i] ? -1 : 1;
		}
	}
	return 0;
}

/* a = a - b, where a is not below b. */
static void txt_number_big_sub(txt_number_big* a, const txt_number_big* b)
{
	uint64_t borrow = 0;
	for (size_t i = 0; i < a->n; ++i)
	{
		const uint64_t take = (i < b->n ? b->w[i] : 0) + borrow;
		const uint64_t lhs = a->w[i];
		if (lhs >= take)
		{
			a->w[i] = (uint32_t)(lhs - take);
			borrow = 0;
		}
		else
		{
			a->w[i] = (uint32_t)(lhs + ((uint64_t)1 << 32) - take);
			borrow = 1;
		}
	}
	LD_CHECK(borrow == 0);
	txt_number_big_trim(a);
}

static bool txt_number_big_bit(const txt_number_big* b, const size_t pos)
{
	const size_t word = pos / 32;
	return word < b->n && ((b->w[word] >> (pos % 32)) & 1u) != 0;
}

/* Whether any bit of b below pos is set. */
static bool txt_number_big_any_below(const txt_number_big* b, const size_t pos)
{
	const size_t word = pos / 32;
	for (size_t i = 0; i < word && i < b->n; ++i)
	{
		if (b->w[i] != 0)
		{
			return true;
		}
	}
	const uint32_t bit = (uint32_t)(pos % 32);
	return word < b->n && bit != 0 && (b->w[word] & ((UINT32_C(1) << bit) - 1)) != 0;
}

/* Writes the decimal digits of b into digits, most significant first and without leading zeros, and answers their
   number. digits must hold TXT_NUMBER_DECIMAL_MAX bytes. */
static size_t txt_number_big_decimal(const txt_number_big* b, uint8_t* digits)
{
	txt_number_big t;
	txt_number_big_copy(&t, b);
	uint8_t least_first[TXT_NUMBER_DECIMAL_MAX];
	size_t n = 0;
	do
	{
		uint64_t rem = 0;
		for (size_t i = t.n; i-- > 0;)
		{
			const uint64_t cur = (rem << 32) | t.w[i];
			t.w[i] = (uint32_t)(cur / 1000000000u);
			rem = cur % 1000000000u;
		}
		txt_number_big_trim(&t);
		LD_CHECK(n + 9 <= sizeof least_first);
		for (int k = 0; k < 9; ++k)
		{
			least_first[n++] = (uint8_t)('0' + rem % 10);
			rem /= 10;
		}
	} while (t.n != 0);

	size_t len = n;
	while (len > 1 && least_first[len - 1] == '0')
	{
		--len;
	}
	for (size_t i = 0; i < len; ++i)
	{
		digits[i] = least_first[len - 1 - i];
	}
	return len;
}

/* Writes the decimal text of magnitude at the end of buf, a minus sign before it when negative, and answers where it
   starts. */
static size_t txt_number_write_integer(uint64_t magnitude, const bool negative,
                                       uint8_t buf[TXT_NUMBER_INTEGER_TEXT_MAX])
{
	size_t at = TXT_NUMBER_INTEGER_TEXT_MAX;
	do
	{
		buf[--at] = (uint8_t)('0' + magnitude % 10);
		magnitude /= 10;
	} while (magnitude != 0);
	if (negative)
	{
		buf[--at] = '-';
	}
	return at;
}

static dd_status txt_number_integer_text(const uint64_t magnitude, const bool negative, const dd_slice_u8 out,
                                         dd_string* text)
{
	uint8_t buf[TXT_NUMBER_INTEGER_TEXT_MAX];
	const size_t at = txt_number_write_integer(magnitude, negative, buf);
	const size_t len = TXT_NUMBER_INTEGER_TEXT_MAX - at;
	if (out.len < len)
	{
		return DD_TOO_SMALL;
	}
	ld_slice_u8_copy(out, ld_view_u8_make(buf + at, len));
	*text = ld_string_make(out.p, len);
	return DD_OK;
}

dd_status txt_number_int_text(const int32_t value, const dd_slice_u8 out, dd_string* text)
{
	const bool negative = value < 0;
	const uint64_t magnitude = negative ? (uint64_t)0 - (uint64_t)value : (uint64_t)value;
	return txt_number_integer_text(magnitude, negative, out, text);
}

dd_status txt_number_uint_text(const uint32_t value, const dd_slice_u8 out, dd_string* text)
{
	return txt_number_integer_text(value, false, out, text);
}

dd_status txt_number_int64_text(const int64_t value, const dd_slice_u8 out, dd_string* text)
{
	const bool negative = value < 0;
	const uint64_t magnitude = negative ? (uint64_t)0 - (uint64_t)value : (uint64_t)value;
	return txt_number_integer_text(magnitude, negative, out, text);
}

dd_status txt_number_uint64_text(const uint64_t value, const dd_slice_u8 out, dd_string* text)
{
	return txt_number_integer_text(value, false, out, text);
}

dd_string txt_number_bool_text(const txt_words* words, const bool value)
{
	const txt_words* const w = words != NULL ? words : txt_words_english();
	return value ? w->text_true : w->text_false;
}

static bool txt_number_is_finite(const double value)
{
	uint64_t bits;
	memcpy(&bits, &value, sizeof bits);
	return ((bits >> 52) & 0x7FF) != 0x7FF;
}

/* The sign, the significand and the binary exponent of a finite double: value is significand times 2^exponent. */
static void txt_number_double_parts(const double value, bool* negative, uint64_t* significand, int32_t* exponent)
{
	uint64_t bits;
	memcpy(&bits, &value, sizeof bits);
	const uint64_t fraction = bits & ((UINT64_C(1) << 52) - 1);
	const uint32_t biased = (uint32_t)((bits >> 52) & 0x7FF);
	*negative = (bits >> 63) != 0;
	if (biased == 0)
	{
		*significand = fraction;
		*exponent = -1074;
	}
	else
	{
		*significand = fraction | (UINT64_C(1) << 52);
		*exponent = (int32_t)biased - 1075;
	}
}

/* A double in fixed form with num_digits decimals written into out, which holds TXT_NUMBER_DOUBLE_TEXT_MAX bytes; *len
   is the length of the text, zero when the text is empty. */
static void txt_number_double_fixed(const double value, const int32_t num_digits, uint8_t* out, size_t* len)
{
	*len = 0;
	if (!txt_number_is_finite(value))
	{
		return;
	}

	bool strip = false;
	int32_t decimals = num_digits;
	if (decimals == -1)
	{
		decimals = 6;
		strip = true;
	}
	else if (decimals < 0)
	{
		decimals = 0;
	}
	/* A point and one integer digit take two bytes, so any larger count has no text that fits. */
	if (decimals > TXT_NUMBER_DOUBLE_TEXT_MAX - 2)
	{
		return;
	}

	bool negative = false;
	uint64_t significand = 0;
	int32_t exponent = 0;
	txt_number_double_parts(value == 0.0 ? 0.0 : value, &negative, &significand, &exponent);

	uint8_t digits[TXT_NUMBER_DECIMAL_MAX];
	size_t int_len = 0;
	if (exponent >= 0)
	{
		txt_number_big base;
		txt_number_big whole;
		txt_number_big_set(&base, significand);
		txt_number_big_shl(&whole, &base, (size_t)exponent);
		int_len = txt_number_big_decimal(&whole, digits);
	}
	else
	{
		/* value * 10^decimals, rounded to the nearest integer with ties to even: the exact value is significand /
		   2^shift. */
		txt_number_big scaled;
		txt_number_big q;
		txt_number_big_set(&scaled, significand);
		txt_number_big_mul_pow10(&scaled, (size_t)decimals);
		const size_t shift = (size_t)-exponent;
		txt_number_big_shr(&q, &scaled, shift);
		const bool half = txt_number_big_bit(&scaled, shift - 1);
		const bool sticky = txt_number_big_any_below(&scaled, shift - 1);
		if (half && (sticky || txt_number_big_bit(&q, 0)))
		{
			txt_number_big_mul_add(&q, 1, 1);
		}

		size_t count = txt_number_big_decimal(&q, digits);
		if (count < (size_t)decimals + 1)
		{
			const size_t pad = (size_t)decimals + 1 - count;
			memmove(digits + pad, digits, count);
			memset(digits, '0', pad);
			count = (size_t)decimals + 1;
		}
		int_len = count - (size_t)decimals;
	}

	/* A negative value keeps its sign even when it rounds to zero, as to_chars keeps it. */
	size_t total = (negative ? 1u : 0u) + int_len + (decimals > 0 ? 1u + (size_t)decimals : 0u);
	if (total > TXT_NUMBER_DOUBLE_TEXT_MAX)
	{
		return;
	}

	size_t at = 0;
	if (negative)
	{
		out[at++] = '-';
	}
	for (size_t i = 0; i < int_len; ++i)
	{
		out[at++] = digits[i];
	}
	if (decimals > 0)
	{
		out[at++] = '.';
		for (size_t i = 0; i < (size_t)decimals; ++i)
		{
			out[at++] = (uint8_t)(exponent >= 0 ? '0' : digits[int_len + i]);
		}
	}

	/* -1 drops the trailing zeros of a fraction, but a whole number keeps its point and its zeros. */
	size_t kept = total;
	if (strip)
	{
		while (kept > 0 && out[kept - 1] == '0')
		{
			--kept;
		}
		if (kept > 0 && out[kept - 1] != '.')
		{
			total = kept;
		}
	}
	*len = total;
}

dd_status txt_number_double_text(const double value, const int32_t num_digits, const dd_slice_u8 out, dd_string* text)
{
	uint8_t buf[TXT_NUMBER_DOUBLE_TEXT_MAX];
	size_t len = 0;
	txt_number_double_fixed(value, num_digits, buf, &len);
	if (out.len < len)
	{
		return DD_TOO_SMALL;
	}
	ld_slice_u8_copy(out, ld_view_u8_make(buf, len));
	*text = ld_string_make(out.p, len);
	return DD_OK;
}

/* ---- Doubles read as from_chars reads them, correctly rounded ----------------------------------------------- */

static bool txt_number_is_digit(const uint8_t c)
{
	return c >= '0' && c <= '9';
}

void txt_number_digits_add(txt_number_digits* g, const uint8_t v, const size_t keep)
{
	if (g->n == 0 && v == 0)
	{
		return;
	}
	if (g->n < keep)
	{
		g->d[g->n++] = v;
		return;
	}
	++g->dropped;
	if (v != 0)
	{
		g->sticky = true;
	}
}

static const uint64_t txt_number_inf_bits = UINT64_C(0x7FF0000000000000);
static const uint64_t txt_number_nan_bits = UINT64_C(0x7FF8000000000000);
static const uint64_t txt_number_sign_bit = UINT64_C(0x8000000000000000);

/* Powers of ten that are exact in IEEE-754 binary64 (10^0 through 10^22). */
static const double txt_number_pow10_exact[23] = {
	1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
	1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22,
};

/* The bits of the binary64 nearest to num / den, which is positive, rounded as an IEEE conversion rounds: to even, into
   the subnormals where the exponent runs out, and to infinity past the largest finite value. */
static uint64_t txt_number_round_ratio(const txt_number_big* num, const txt_number_big* den)
{
	int64_t b = txt_number_big_bits(num) - txt_number_big_bits(den);
	txt_number_big t;
	if (b >= 0)
	{
		txt_number_big_shl(&t, den, (size_t)b);
		if (txt_number_big_cmp(num, &t) < 0)
		{
			--b;
		}
	}
	else
	{
		txt_number_big_shl(&t, num, (size_t)-b);
		if (txt_number_big_cmp(&t, den) < 0)
		{
			--b;
		}
	}

	const bool subnormal = b < -1022;
	const int64_t unit = subnormal ? -1074 : b - 52;
	txt_number_big scaled_num;
	txt_number_big scaled_den;
	const txt_number_big* a = num;
	const txt_number_big* d = den;
	if (unit < 0)
	{
		txt_number_big_shl(&scaled_num, num, (size_t)-unit);
		a = &scaled_num;
	}
	else if (unit > 0)
	{
		txt_number_big_shl(&scaled_den, den, (size_t)unit);
		d = &scaled_den;
	}

	/* The quotient of the scaled values is below 2^53: long division, one bit at a time, from the top. */
	txt_number_big r;
	txt_number_big_copy(&r, a);
	uint64_t q = 0;
	for (int i = 53; i >= 0; --i)
	{
		txt_number_big_shl(&t, d, (size_t)i);
		if (txt_number_big_cmp(&r, &t) >= 0)
		{
			txt_number_big_sub(&r, &t);
			q |= UINT64_C(1) << i;
		}
	}
	txt_number_big_shl(&t, &r, 1);
	const int32_t half = txt_number_big_cmp(&t, d);
	if (half > 0 || (half == 0 && (q & 1) != 0))
	{
		++q;
	}

	if (subnormal)
	{
		return q;
	}
	if (q == UINT64_C(1) << 53)
	{
		q = UINT64_C(1) << 52;
		++b;
	}
	if (b > 1023)
	{
		return txt_number_inf_bits;
	}
	return ((uint64_t)(b + 1023) << 52) | (q - (UINT64_C(1) << 52));
}

/* The bits of the binary64 nearest to digits * 10^e10: infinity when the value is past the range, and zero when it is
   below the smallest subnormal's half. The sticky tail is the digit 1 one place past the kept digits, so the value is
   just above them, as the tail is. */
uint64_t txt_number_decimal_bits(txt_number_digits* g, int64_t e10)
{
	if (g->n == 0)
	{
		return 0;
	}
	/* Clinger's fast path: <= 15 decimal digits and |e10| <= 22 are both exact in binary64, so a single IEEE-754
	   multiply or divide yields the correctly rounded result. */
	if (!g->sticky && g->n <= 15 && e10 >= -22 && e10 <= 22)
	{
		uint64_t mantissa = 0;
		for (size_t i = 0; i < g->n; ++i)
		{
			mantissa = mantissa * 10 + g->d[i];
		}
		double value = (double)mantissa;
		if (e10 > 0)
		{
			value *= txt_number_pow10_exact[(size_t)e10];
		}
		else if (e10 < 0)
		{
			value /= txt_number_pow10_exact[(size_t)(-e10)];
		}
		uint64_t bits = 0;
		memcpy(&bits, &value, sizeof bits);
		return bits;
	}
	if (g->sticky)
	{
		g->d[g->n++] = 1;
		--e10;
	}
	const int64_t count = (int64_t)g->n;
	if (count + e10 >= 310)
	{
		return txt_number_inf_bits;
	}
	if (count + e10 <= -330)
	{
		return 0;
	}

	txt_number_big num;
	txt_number_big den;
	txt_number_big_set(&num, 0);
	for (size_t i = 0; i < g->n; ++i)
	{
		txt_number_big_mul_add(&num, 10, g->d[i]);
	}
	txt_number_big_set(&den, 1);
	if (e10 >= 0)
	{
		txt_number_big_mul_pow10(&num, (size_t)e10);
	}
	else
	{
		txt_number_big_mul_pow10(&den, (size_t)-e10);
	}
	return txt_number_round_ratio(&num, &den);
}

/* The bits of digits * 2^e2, rounded: the hexadecimal form of txt_number_decimal_bits. */
uint64_t txt_number_binary_bits(txt_number_digits* g, int64_t e2)
{
	if (g->n == 0)
	{
		return 0;
	}
	txt_number_big num;
	txt_number_big_set(&num, 0);
	for (size_t i = 0; i < g->n; ++i)
	{
		txt_number_big_mul_add(&num, 16, g->d[i]);
	}
	if (g->sticky)
	{
		txt_number_big_mul_add(&num, 2, 1);
		--e2;
	}

	const int64_t bits = txt_number_big_bits(&num);
	if (bits + e2 >= 1025)
	{
		return txt_number_inf_bits;
	}
	if (bits + e2 <= -1076)
	{
		return 0;
	}

	txt_number_big one;
	txt_number_big_set(&one, 1);
	if (e2 >= 0)
	{
		txt_number_big scaled;
		txt_number_big_shl(&scaled, &num, (size_t)e2);
		return txt_number_round_ratio(&scaled, &one);
	}
	txt_number_big den;
	txt_number_big_shl(&den, &one, (size_t)-e2);
	return txt_number_round_ratio(&num, &den);
}

static bool txt_number_is_word(const uint8_t c)
{
	return txt_number_is_digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

/* Whether text holds word at at, letters of either case alike. */
static bool txt_number_word_at(const dd_string text, const size_t at, const char* word)
{
	const size_t n = strlen(word);
	if (text.len - at < n)
	{
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		uint8_t c = text.p[at + i];
		if (c >= 'A' && c <= 'Z')
		{
			c = (uint8_t)(c + ('a' - 'A'));
		}
		if (c != (uint8_t)word[i])
		{
			return false;
		}
	}
	return true;
}

/* inf, infinity, nan and nan(n-char-sequence) at start, in any case, as from_chars reads them. */
static bool txt_number_scan_special(const dd_string text, const size_t start, uint64_t* bits, size_t* end)
{
	if (txt_number_word_at(text, start, "infinity"))
	{
		*bits = txt_number_inf_bits;
		*end = start + 8;
		return true;
	}
	if (txt_number_word_at(text, start, "inf"))
	{
		*bits = txt_number_inf_bits;
		*end = start + 3;
		return true;
	}
	if (txt_number_word_at(text, start, "nan"))
	{
		*bits = txt_number_nan_bits;
		*end = start + 3;
		const size_t open = start + 3;
		if (open < text.len && text.p[open] == '(')
		{
			size_t k = open + 1;
			while (k < text.len && txt_number_is_word(text.p[k]))
			{
				++k;
			}
			if (k < text.len && text.p[k] == ')')
			{
				*end = k + 1;
			}
		}
		return true;
	}
	return false;
}

/* A decimal number at start: digits with an optional point and fraction, then an exponent, which is read only when a
   digit follows its sign. Answers false when no digit begins it, or when its value is out of the range of a double. */
static bool txt_number_scan_decimal(const dd_string text, const size_t start, uint64_t* bits, size_t* end)
{
	size_t i = start;
	const size_t int_start = i;
	while (i < text.len && txt_number_is_digit(text.p[i]))
	{
		++i;
	}
	const size_t int_end = i;
	size_t frac_start = i;
	size_t frac_end = i;
	if (i < text.len && text.p[i] == '.')
	{
		frac_start = ++i;
		while (i < text.len && txt_number_is_digit(text.p[i]))
		{
			++i;
		}
		frac_end = i;
	}
	if (int_end == int_start && frac_end == frac_start)
	{
		return false;
	}

	int64_t exponent = 0;
	if (i < text.len && (text.p[i] == 'e' || text.p[i] == 'E'))
	{
		size_t k = i + 1;
		const bool negative = k < text.len && text.p[k] == '-';
		if (k < text.len && (text.p[k] == '+' || text.p[k] == '-'))
		{
			++k;
		}
		if (k < text.len && txt_number_is_digit(text.p[k]))
		{
			/* Past a billion the exponent is out of range whatever its digits, so the count stops there. */
			int64_t magnitude = 0;
			while (k < text.len && txt_number_is_digit(text.p[k]))
			{
				if (magnitude < INT64_C(1000000000))
				{
					magnitude = magnitude * 10 + (text.p[k] - '0');
				}
				++k;
			}
			exponent = negative ? -magnitude : magnitude;
			i = k;
		}
	}
	*end = i;

	txt_number_digits g;
	g.n = 0;
	g.dropped = 0;
	g.sticky = false;
	for (size_t k = int_start; k < int_end; ++k)
	{
		txt_number_digits_add(&g, (uint8_t)(text.p[k] - '0'), TXT_NUMBER_KEPT_DIGITS);
	}
	for (size_t k = frac_start; k < frac_end; ++k)
	{
		txt_number_digits_add(&g, (uint8_t)(text.p[k] - '0'), TXT_NUMBER_KEPT_DIGITS);
	}
	if (g.n == 0)
	{
		*bits = 0;
		return true;
	}

	const int64_t fraction = (int64_t)(frac_end - frac_start);
	const uint64_t value = txt_number_decimal_bits(&g, exponent - fraction + g.dropped);
	if (value == 0 || value == txt_number_inf_bits)
	{
		return false;
	}
	*bits = value;
	return true;
}

bool txt_number_parse_double(const dd_string text, double* out)
{
	LD_CHECK(out != NULL);
	const bool negative = text.len != 0 && text.p[0] == '-';
	const size_t start = negative ? 1 : 0;
	uint64_t bits = 0;
	size_t end = 0;
	if (!txt_number_scan_special(text, start, &bits, &end) && !txt_number_scan_decimal(text, start, &bits, &end))
	{
		return false;
	}
	if (end != text.len)
	{
		return false;
	}
	if (negative)
	{
		bits |= txt_number_sign_bit;
	}
	memcpy(out, &bits, sizeof bits);
	return true;
}

static bool txt_number_is_white_space(const uint8_t c)
{
	return c == ' ' || c == '\t';
}

static bool txt_number_parse_magnitude(const dd_string text, size_t i, const uint64_t limit, uint64_t* out)
{
	if (i == text.len)
	{
		return false;
	}
	uint64_t magnitude = 0;
	for (; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (!txt_number_is_digit(c))
		{
			return false;
		}
		const uint64_t digit = (uint64_t)(c - '0');
		if (magnitude > (limit - digit) / 10)
		{
			return false;
		}
		magnitude = magnitude * 10 + digit;
	}
	*out = magnitude;
	return true;
}

bool txt_parse_int64(const dd_string text, int64_t* out)
{
	LD_CHECK(out != NULL);
	const bool negative = text.len > 0 && text.p[0] == '-';
	const size_t start = text.len > 0 && (text.p[0] == '-' || text.p[0] == '+') ? 1 : 0;
	const uint64_t limit = negative ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
	uint64_t magnitude = 0;
	if (!txt_number_parse_magnitude(text, start, limit, &magnitude))
	{
		return false;
	}
	*out = negative ? (int64_t)(0 - magnitude) : (int64_t)magnitude;
	return true;
}

bool txt_parse_uint64(const dd_string text, uint64_t* out)
{
	LD_CHECK(out != NULL);
	const size_t start = text.len > 0 && text.p[0] == '+' ? 1 : 0;
	return txt_number_parse_magnitude(text, start, UINT64_MAX, out);
}

int32_t txt_to_int(const dd_string text)
{
	size_t i = 0;
	bool negative = false;
	if (i < text.len && text.p[i] == '-')
	{
		negative = true;
		++i;
	}
	if (i == text.len || !txt_number_is_digit(text.p[i]))
	{
		return 0;
	}

	const uint64_t limit = negative ? (uint64_t)INT32_MAX + 1 : (uint64_t)INT32_MAX;
	uint64_t magnitude = 0;
	for (; i < text.len && txt_number_is_digit(text.p[i]); ++i)
	{
		magnitude = magnitude * 10 + (uint64_t)(text.p[i] - '0');
		if (magnitude > limit)
		{
			return 0;
		}
	}
	const int64_t value = negative ? -(int64_t)magnitude : (int64_t)magnitude;
	return (int32_t)value;
}

int64_t txt_to_int64(const dd_string text)
{
	int64_t result = 0;
	bool negative = false;
	bool seen_digit = false;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (txt_number_is_digit(c))
		{
			const int64_t digit = c - '0';
			if (result > (INT64_MAX - digit) / 10)
			{
				result = INT64_MAX;
				break;
			}
			result = result * 10 + digit;
			seen_digit = true;
		}
		else if (c == '-' && !seen_digit)
		{
			negative = true;
		}
	}
	return negative ? -result : result;
}

uint32_t txt_to_uint(const dd_string text)
{
	uint32_t result = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (txt_number_is_digit(c))
		{
			const uint32_t digit = (uint32_t)(c - '0');
			if (result > (UINT32_MAX - digit) / 10)
			{
				return UINT32_MAX;
			}
			result = result * 10 + digit;
		}
	}
	return result;
}

double txt_to_double(const dd_string text)
{
	enum
	{
		TXT_NUMBER_MAX_ABS_EXPONENT = 400 /* a double saturates to zero or infinity well before this */
	};
	double a = 0.0;
	int64_t e = 0;
	size_t c = 0;
	int32_t top_sign = 1;

	while (c < text.len && txt_number_is_white_space(text.p[c]))
	{
		++c;
	}
	if (c < text.len)
	{
		if (text.p[c] == '+')
		{
			++c;
		}
		else if (text.p[c] == '-')
		{
			top_sign = -1;
			++c;
		}
	}
	while (c < text.len && txt_number_is_white_space(text.p[c]))
	{
		++c;
	}

	while (c < text.len && txt_number_is_digit(text.p[c]))
	{
		a = a * 10.0 + (text.p[c] - '0');
		++c;
	}
	if (c < text.len && text.p[c] == '.')
	{
		++c;
		while (c < text.len && txt_number_is_digit(text.p[c]))
		{
			a = a * 10.0 + (text.p[c] - '0');
			e = e - 1;
			++c;
		}
	}
	if (c < text.len && (text.p[c] == 'e' || text.p[c] == 'E'))
	{
		int32_t sign = 1;
		int32_t i = 0;
		++c;
		if (c < text.len)
		{
			if (text.p[c] == '+')
			{
				++c;
			}
			else if (text.p[c] == '-')
			{
				sign = -1;
				++c;
			}
			/* Digits past the double range are not counted: an unbounded run would only spin the scaling below. */
			while (c < text.len && txt_number_is_digit(text.p[c]))
			{
				if (i < TXT_NUMBER_MAX_ABS_EXPONENT)
				{
					i = i * 10 + (text.p[c] - '0');
				}
				++c;
			}
			e += (int64_t)i * sign;
		}
	}

	if (e < -TXT_NUMBER_MAX_ABS_EXPONENT)
	{
		e = -TXT_NUMBER_MAX_ABS_EXPONENT;
	}
	if (e > TXT_NUMBER_MAX_ABS_EXPONENT)
	{
		e = TXT_NUMBER_MAX_ABS_EXPONENT;
	}

	while (e > 0)
	{
		a *= 10.0;
		e--;
	}
	while (e < 0)
	{
		a *= 0.1;
		e++;
	}
	return a * top_sign;
}

/* The rounding for the values round_size passes: half away from zero, 0 for a value that is not normal, and INT32_MAX
   for one that reaches it. round_size's largest, UINT64_MAX bytes in tenths of a TB, is under 2^28. */
static int32_t txt_number_round(const double d)
{
	if (!(d >= DBL_MIN))
	{
		return 0;
	}
	if (d >= (double)INT32_MAX)
	{
		return INT32_MAX;
	}
	int32_t t = (int32_t)d;
	if (d - (double)t >= 0.5)
	{
		++t;
	}
	return t;
}

txt_number_size txt_number_round_size(const uint64_t bytes)
{
	const uint64_t kb = UINT64_C(1024);
	const uint64_t mb = kb * 1024;
	const uint64_t gb = mb * 1024;
	const uint64_t tb = gb * 1024;

	txt_number_size result;
	result.unit = dd_string_cstr("KB");
	result.short_unit = dd_string_cstr("K");
	result.div = kb;

	if (bytes > tb / 5)
	{
		result.div = tb;
		result.unit = dd_string_cstr("TB");
		result.short_unit = dd_string_cstr("T");
	}
	else if (bytes > gb / 5)
	{
		result.div = gb;
		result.unit = dd_string_cstr("GB");
		result.short_unit = dd_string_cstr("G");
	}
	else if (bytes > mb / 5)
	{
		result.div = mb;
		result.unit = dd_string_cstr("MB");
		result.short_unit = dd_string_cstr("M");
	}

	if (bytes < kb)
	{
		result.div = kb;
	}

	const int32_t tenths = txt_number_round((double)bytes * 10.0 / (double)result.div);
	result.n = (uint64_t)(tenths / 10);
	result.dec = (uint64_t)(tenths % 10);
	result.rounded = txt_number_round((double)bytes / (double)result.div);
	return result;
}

uint64_t txt_number_size_total(const txt_number_size size)
{
	return size.n * size.div + size.dec * size.div / 10;
}

/* The CRC-32C table for the reflected polynomial 0x82f63b78: the remainder of each
   byte. */
static const uint32_t txt_number_crc32c_table[256] = {
	0x00000000u, 0xf26b8303u, 0xe13b70f7u, 0x1350f3f4u, 0xc79a971fu, 0x35f1141cu, 0x26a1e7e8u, 0xd4ca64ebu, 0x8ad958cfu,
	0x78b2dbccu, 0x6be22838u, 0x9989ab3bu, 0x4d43cfd0u, 0xbf284cd3u, 0xac78bf27u, 0x5e133c24u, 0x105ec76fu, 0xe235446cu,
	0xf165b798u, 0x030e349bu, 0xd7c45070u, 0x25afd373u, 0x36ff2087u, 0xc494a384u, 0x9a879fa0u, 0x68ec1ca3u, 0x7bbcef57u,
	0x89d76c54u, 0x5d1d08bfu, 0xaf768bbcu, 0xbc267848u, 0x4e4dfb4bu, 0x20bd8edeu, 0xd2d60dddu, 0xc186fe29u, 0x33ed7d2au,
	0xe72719c1u, 0x154c9ac2u, 0x061c6936u, 0xf477ea35u, 0xaa64d611u, 0x580f5512u, 0x4b5fa6e6u, 0xb93425e5u, 0x6dfe410eu,
	0x9f95c20du, 0x8cc531f9u, 0x7eaeb2fau, 0x30e349b1u, 0xc288cab2u, 0xd1d83946u, 0x23b3ba45u, 0xf779deaeu, 0x05125dadu,
	0x1642ae59u, 0xe4292d5au, 0xba3a117eu, 0x4851927du, 0x5b016189u, 0xa96ae28au, 0x7da08661u, 0x8fcb0562u, 0x9c9bf696u,
	0x6ef07595u, 0x417b1dbcu, 0xb3109ebfu, 0xa0406d4bu, 0x522bee48u, 0x86e18aa3u, 0x748a09a0u, 0x67dafa54u, 0x95b17957u,
	0xcba24573u, 0x39c9c670u, 0x2a993584u, 0xd8f2b687u, 0x0c38d26cu, 0xfe53516fu, 0xed03a29bu, 0x1f682198u, 0x5125dad3u,
	0xa34e59d0u, 0xb01eaa24u, 0x42752927u, 0x96bf4dccu, 0x64d4cecfu, 0x77843d3bu, 0x85efbe38u, 0xdbfc821cu, 0x2997011fu,
	0x3ac7f2ebu, 0xc8ac71e8u, 0x1c661503u, 0xee0d9600u, 0xfd5d65f4u, 0x0f36e6f7u, 0x61c69362u, 0x93ad1061u, 0x80fde395u,
	0x72966096u, 0xa65c047du, 0x5437877eu, 0x4767748au, 0xb50cf789u, 0xeb1fcbadu, 0x197448aeu, 0x0a24bb5au, 0xf84f3859u,
	0x2c855cb2u, 0xdeeedfb1u, 0xcdbe2c45u, 0x3fd5af46u, 0x7198540du, 0x83f3d70eu, 0x90a324fau, 0x62c8a7f9u, 0xb602c312u,
	0x44694011u, 0x5739b3e5u, 0xa55230e6u, 0xfb410cc2u, 0x092a8fc1u, 0x1a7a7c35u, 0xe811ff36u, 0x3cdb9bddu, 0xceb018deu,
	0xdde0eb2au, 0x2f8b6829u, 0x82f63b78u, 0x709db87bu, 0x63cd4b8fu, 0x91a6c88cu, 0x456cac67u, 0xb7072f64u, 0xa457dc90u,
	0x563c5f93u, 0x082f63b7u, 0xfa44e0b4u, 0xe9141340u, 0x1b7f9043u, 0xcfb5f4a8u, 0x3dde77abu, 0x2e8e845fu, 0xdce5075cu,
	0x92a8fc17u, 0x60c37f14u, 0x73938ce0u, 0x81f80fe3u, 0x55326b08u, 0xa759e80bu, 0xb4091bffu, 0x466298fcu, 0x1871a4d8u,
	0xea1a27dbu, 0xf94ad42fu, 0x0b21572cu, 0xdfeb33c7u, 0x2d80b0c4u, 0x3ed04330u, 0xccbbc033u, 0xa24bb5a6u, 0x502036a5u,
	0x4370c551u, 0xb11b4652u, 0x65d122b9u, 0x97baa1bau, 0x84ea524eu, 0x7681d14du, 0x2892ed69u, 0xdaf96e6au, 0xc9a99d9eu,
	0x3bc21e9du, 0xef087a76u, 0x1d63f975u, 0x0e330a81u, 0xfc588982u, 0xb21572c9u, 0x407ef1cau, 0x532e023eu, 0xa145813du,
	0x758fe5d6u, 0x87e466d5u, 0x94b49521u, 0x66df1622u, 0x38cc2a06u, 0xcaa7a905u, 0xd9f75af1u, 0x2b9cd9f2u, 0xff56bd19u,
	0x0d3d3e1au, 0x1e6dcdeeu, 0xec064eedu, 0xc38d26c4u, 0x31e6a5c7u, 0x22b65633u, 0xd0ddd530u, 0x0417b1dbu, 0xf67c32d8u,
	0xe52cc12cu, 0x1747422fu, 0x49547e0bu, 0xbb3ffd08u, 0xa86f0efcu, 0x5a048dffu, 0x8ecee914u, 0x7ca56a17u, 0x6ff599e3u,
	0x9d9e1ae0u, 0xd3d3e1abu, 0x21b862a8u, 0x32e8915cu, 0xc083125fu, 0x144976b4u, 0xe622f5b7u, 0xf5720643u, 0x07198540u,
	0x590ab964u, 0xab613a67u, 0xb831c993u, 0x4a5a4a90u, 0x9e902e7bu, 0x6cfbad78u, 0x7fab5e8cu, 0x8dc0dd8fu, 0xe330a81au,
	0x115b2b19u, 0x020bd8edu, 0xf0605beeu, 0x24aa3f05u, 0xd6c1bc06u, 0xc5914ff2u, 0x37faccf1u, 0x69e9f0d5u, 0x9b8273d6u,
	0x88d28022u, 0x7ab90321u, 0xae7367cau, 0x5c18e4c9u, 0x4f48173du, 0xbd23943eu, 0xf36e6f75u, 0x0105ec76u, 0x12551f82u,
	0xe03e9c81u, 0x34f4f86au, 0xc69f7b69u, 0xd5cf889du, 0x27a40b9eu, 0x79b737bau, 0x8bdcb4b9u, 0x988c474du, 0x6ae7c44eu,
	0xbe2da0a5u, 0x4c4623a6u, 0x5f16d052u, 0xad7d5351u,
};

uint32_t txt_number_crc32c_update(uint32_t crc, const dd_view_u8 bytes)
{
	for (size_t i = 0; i < bytes.len; ++i)
	{
		crc = txt_number_crc32c_table[(crc ^ bytes.p[i]) & 0xFF] ^ (crc >> 8);
	}
	return crc;
}

uint32_t txt_number_crc32c(const dd_view_u8 bytes)
{
	return ~txt_number_crc32c_update(TXT_NUMBER_CRC32C_INIT, bytes);
}

int64_t txt_number_round64(const double d)
{
	uint64_t bits;
	memcpy(&bits, &d, sizeof bits);
	const uint64_t biased = (bits >> 52) & 0x7FF;
	if (biased == 0 || biased == 0x7FF)
	{
		return 0;
	}
	if (!(d < 9223372036854775808.0 && d > -9223372036854775808.0))
	{
		return INT64_MIN;
	}
	const int64_t whole = (int64_t)d;
	const double rest = d - (double)whole;
	if (rest >= 0.5)
	{
		return whole + 1;
	}
	if (rest <= -0.5)
	{
		return whole - 1;
	}
	return whole;
}

uint64_t txt_number_round64_u(const uint64_t i, const uint64_t d)
{
	LD_CHECK(d != 0);
	const uint64_t q = i / d;
	const uint64_t r = i % d;
	return q + (r >= d - d / 2 ? UINT64_C(1) : UINT64_C(0));
}

int64_t txt_number_round64_i(const int64_t i, const int64_t d)
{
	LD_CHECK(d != 0);
	if (d == -1)
	{
		return (int64_t)(0 - (uint64_t)i);
	}
	const int64_t half = d / 2;
	return (int64_t)((uint64_t)i + (uint64_t)half) / d;
}

int32_t txt_number_round32(const double d)
{
	const int64_t rounded = txt_number_round64(d);
	if (rounded < INT32_MIN || rounded > INT32_MAX)
	{
		return INT32_MIN;
	}
	return (int32_t)rounded;
}

int32_t txt_number_round32_f(const float f)
{
	return txt_number_round32((double)f);
}

int32_t txt_number_round32_i(const int32_t i, const int32_t d)
{
	LD_CHECK(d != 0);
	return (int32_t)(((int64_t)i + (int64_t)(d / 2)) / d);
}

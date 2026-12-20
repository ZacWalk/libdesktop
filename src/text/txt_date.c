// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: dates as a count of intervals since 1601, and the reading of them from text. The calendar is the proleptic
// Gregorian arithmetic, which agrees with Windows' FILETIME conversion on every date both can write. The readers read a
// date as glibc's sscanf does: its seconds field is read by the rules of strtod, and its value is rounded here by
// exact big-integer arithmetic, so the same text reads the same date on every platform and no locale is consulted.

#include "libdesktop/text/date.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const int64_t TXT_DATE_SECONDS_1601_TO_1970 = INT64_C(11644473600);
static const int64_t TXT_DATE_SECONDS_PER_DAY = INT64_C(86400);
enum
{
	TXT_DATE_LAST_YEAR = 30827,
	TXT_DATE_BIG_WORDS = 160,
	TXT_DATE_DIGITS_KEPT = 800,
	TXT_DATE_HEX_DIGITS_KEPT = 32,
};
static const int64_t TXT_DATE_EXPONENT_LIMIT = INT64_C(1000000000000000);
static const uint64_t TXT_DATE_SIGN_BIT = UINT64_C(0x8000000000000000);
static const uint64_t TXT_DATE_INF_BITS = UINT64_C(0x7FF0000000000000);
static const uint64_t TXT_DATE_NAN_BITS = UINT64_C(0x7FF8000000000000);
static const uint64_t TXT_DATE_ONE_52 = UINT64_C(0x0010000000000000);
static const uint64_t TXT_DATE_ONE_53 = UINT64_C(0x0020000000000000);

_Static_assert(sizeof(double) == sizeof(uint64_t), "a double is 64 bits");

/* ---- The calendar ------------------------------------------------------------------------------------------- */

/* Days from 1970-01-01 to the civil date. Arithmetic rather than the C library's time functions, which differ by
   platform outside the years they were written for. */
static int64_t txt_date_days_from_civil(int64_t y, uint32_t m, uint32_t d)
{
	if (m <= 2)
	{
		--y;
	}
	const int64_t era = (y >= 0 ? y : y - 399) / 400;
	const uint32_t yoe = (uint32_t)(y - era * 400);
	const uint32_t doy = (153u * (m > 2 ? m - 3u : m + 9u) + 2u) / 5u + d - 1u;
	const uint32_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
	return era * 146097 + (int64_t)doe - 719468;
}

/* The civil date z days after 1970-01-01, with the time of day given. */
static txt_day txt_date_civil_from_days(int64_t z, int32_t hour, int32_t minute, int32_t second)
{
	z += 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const uint32_t doe = (uint32_t)(z - era * 146097);
	const uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
	const int64_t y = (int64_t)yoe + era * 400;
	const uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
	const uint32_t mp = (5u * doy + 2u) / 153u;
	const uint32_t d = doy - (153u * mp + 2u) / 5u + 1u;
	const uint32_t m = mp < 10u ? mp + 3u : mp - 9u;

	txt_day day;
	day.year = (int32_t)(y + (m <= 2u ? 1 : 0));
	day.month = (int32_t)m;
	day.day = (int32_t)d;
	day.hour = hour;
	day.minute = minute;
	day.second = second;
	return day;
}

bool txt_day_is_empty(const txt_day day)
{
	return day.year == 0 && day.month == 0 && day.day == 0;
}

txt_day txt_date_to_day(const txt_date date)
{
	/* Windows reads a FILETIME as a signed count and refuses one past 2^63, so the zero date is the answer there on
	   every system, since the arithmetic would name a year the platforms cannot agree on. */
	if (date.intervals >= TXT_DATE_SIGN_BIT)
	{
		txt_day none = {0, 0, 0, 0, 0, 0};
		return none;
	}
	const int64_t seconds = (int64_t)(date.intervals / TXT_DATE_INTERVALS_PER_SECOND) - TXT_DATE_SECONDS_1601_TO_1970;
	int64_t days = seconds / TXT_DATE_SECONDS_PER_DAY;
	int64_t rem = seconds % TXT_DATE_SECONDS_PER_DAY;
	if (rem < 0)
	{
		rem += TXT_DATE_SECONDS_PER_DAY;
		--days;
	}
	return txt_date_civil_from_days(days, (int32_t)(rem / 3600), (int32_t)((rem % 3600) / 60), (int32_t)(rem % 60));
}

txt_date txt_date_from_day(const txt_day day)
{
	static const uint8_t days_in_month[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	const uint16_t year = (uint16_t)day.year;
	uint16_t month = (uint16_t)day.month;
	uint16_t dom = (uint16_t)day.day;
	const uint16_t hour = (uint16_t)day.hour;
	const uint16_t minute = (uint16_t)day.minute;
	const uint16_t second = (uint16_t)day.second;
	txt_date date = {0};

	if (month == 0)
	{
		month = 1;
	}
	if (dom == 0)
	{
		dom = 1;
	}
	if (year < 1601 || year > TXT_DATE_LAST_YEAR || month > 12 || hour > 23 || minute > 59 || second > 59)
	{
		return date;
	}

	const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
	if (dom > days_in_month[month - 1] + (month == 2 && leap ? 1 : 0))
	{
		return date;
	}

	const int64_t days = txt_date_days_from_civil(year, month, dom);
	const int64_t seconds = days * TXT_DATE_SECONDS_PER_DAY + hour * 3600 + minute * 60 + second;
	date.intervals = (uint64_t)(seconds + TXT_DATE_SECONDS_1601_TO_1970) * TXT_DATE_INTERVALS_PER_SECOND;
	return date;
}

/* ---- Day arithmetic ----------------------------------------------------------------------------------------- */

uint32_t txt_date_to_days(const txt_date date)
{
	return (uint32_t)(date.intervals / TXT_DATE_INTERVALS_PER_DAY);
}

txt_date txt_date_from_days(const uint32_t days)
{
	txt_date date;
	date.intervals = (uint64_t)days * TXT_DATE_INTERVALS_PER_DAY;
	return date;
}

txt_date txt_date_previous_day(const txt_date date)
{
	const uint64_t days = date.intervals / TXT_DATE_INTERVALS_PER_DAY;
	txt_date previous;
	previous.intervals = days == 0 ? 0 : (days - 1) * TXT_DATE_INTERVALS_PER_DAY;
	return previous;
}

txt_date txt_date_add_day(const txt_date date, const int32_t days)
{
	return txt_date_from_days(txt_date_to_days(date) + (uint32_t)days);
}

uint64_t txt_date_to_seconds(const txt_date date)
{
	return date.intervals / TXT_DATE_INTERVALS_PER_SECOND;
}

bool txt_date_matches(const txt_date a, const txt_date b)
{
	return txt_date_to_days(a) == txt_date_to_days(b);
}

uint64_t txt_date_to_int64(const txt_date date)
{
	return date.intervals;
}

bool txt_date_is_valid(const txt_date date, const int64_t utc_now)
{
	if (date.intervals == 0)
	{
		return false;
	}

	const txt_day first = {1800, 1, 1, 0, 0, 0};
	const txt_day unix_epoch = {1970, 1, 1, 0, 0, 0};
	const txt_day mac_epoch = {1904, 1, 1, 0, 0, 0};
	const txt_date now = {(uint64_t)utc_now};

	const uint32_t min = txt_date_to_days(txt_date_from_day(first));
	const uint32_t null_unix = txt_date_to_days(txt_date_from_day(unix_epoch));
	const uint32_t null_mac = txt_date_to_days(txt_date_from_day(mac_epoch));
	const uint32_t max = txt_date_to_days(now) + 1u;

	const uint32_t days = txt_date_to_days(date);
	return days >= min && days <= max && days != null_unix && days != null_mac;
}

/* ---- Text as the parser reads it ---------------------------------------------------------------------------- */

/* A cursor over text up to its first NUL, which a C reader of the text also stops at. */
typedef struct txt_date_cursor
{
	dd_string s;
	size_t at;
} txt_date_cursor;

/* A word of up to three bytes, which the %3s of the formats reads a month or a weekday as. */
typedef struct txt_date_word
{
	uint8_t text[3];
	size_t len;
} txt_date_word;

typedef struct txt_date_fields
{
	int32_t year;
	int32_t month;
	int32_t day;
	int32_t hour;
	int32_t minute;
	int32_t whole_second;
	double seconds;
	txt_date_word weekday;
	txt_date_word month_word;
} txt_date_fields;

static txt_date_cursor txt_date_cursor_make(const dd_string text)
{
	size_t n = 0;
	while (n < text.len && text.p[n] != 0)
	{
		++n;
	}
	txt_date_cursor c;
	c.s = ld_string_sub(text, 0, n);
	c.at = 0;
	return c;
}

static int32_t txt_date_peek(const txt_date_cursor* c)
{
	return c->at < c->s.len ? (int32_t)c->s.p[c->at] : -1;
}

static int32_t txt_date_lower(const int32_t c)
{
	return c >= 'A' && c <= 'Z' ? c | 0x20 : c;
}

static bool txt_date_is_space(const int32_t c)
{
	return c == ' ' || (c >= '\t' && c <= '\r');
}

static bool txt_date_is_digit(const int32_t c)
{
	return c >= '0' && c <= '9';
}

static bool txt_date_is_hex(const int32_t c)
{
	return txt_date_is_digit(c) || (txt_date_lower(c) >= 'a' && txt_date_lower(c) <= 'f');
}

static int32_t txt_date_hex_value(const int32_t c)
{
	return txt_date_is_digit(c) ? c - '0' : txt_date_lower(c) - 'a' + 10;
}

static void txt_date_spaces(txt_date_cursor* c)
{
	while (txt_date_is_space(txt_date_peek(c)))
	{
		++c->at;
	}
}

/* An ordinary character of a format: white space before it is not skipped. */
static bool txt_date_is(txt_date_cursor* c, const int32_t ch)
{
	if (txt_date_peek(c) != ch)
	{
		return false;
	}
	++c->at;
	return true;
}

/* A word of one to three bytes after white space: the %3s. */
static bool txt_date_read_word(txt_date_cursor* c, txt_date_word* out)
{
	txt_date_spaces(c);
	out->len = 0;
	while (out->len < 3 && txt_date_peek(c) >= 0 && !txt_date_is_space(txt_date_peek(c)))
	{
		out->text[out->len++] = c->s.p[c->at++];
	}
	return out->len != 0;
}

/* A 32-bit two's complement word as the int it holds. */
static int32_t txt_date_word_to_int32(const uint32_t low)
{
	return low <= (uint32_t)INT32_MAX ? (int32_t)low : -(int32_t)(UINT32_MAX - low) - 1;
}

/* %d, or %Nd for a width: after white space, a sign and digits within the width. The value is held in 64 bits, as
   strtol holds it, and cut to 32 bits on assignment, so a very large field wraps. */
static bool txt_date_read_integer(txt_date_cursor* c, int32_t* out, const size_t width)
{
	txt_date_spaces(c);
	size_t left = width == 0 ? SIZE_MAX : width;
	bool negative = false;
	if (left != 0 && (txt_date_peek(c) == '+' || txt_date_peek(c) == '-'))
	{
		negative = txt_date_peek(c) == '-';
		++c->at;
		--left;
	}

	uint64_t magnitude = 0;
	bool digits = false;
	bool past = false;
	while (left != 0 && txt_date_is_digit(txt_date_peek(c)))
	{
		const uint64_t d = (uint64_t)(txt_date_peek(c) - '0');
		if (magnitude > (UINT64_MAX - d) / 10)
		{
			past = true;
		}
		else
		{
			magnitude = magnitude * 10 + d;
		}
		digits = true;
		++c->at;
		--left;
	}
	if (!digits)
	{
		return false;
	}

	const uint64_t long_max = (uint64_t)INT64_MAX;
	uint32_t low;
	if (negative)
	{
		low = past || magnitude > long_max + 1 ? 0 : 0u - (uint32_t)magnitude;
	}
	else
	{
		low = past || magnitude > long_max ? UINT32_MAX : (uint32_t)magnitude;
	}
	*out = txt_date_word_to_int32(low);
	return true;
}

/* Whether the text from the cursor starts with word, a lower-case word, ignoring case. The cursor moves past it. */
static bool txt_date_take_word(txt_date_cursor* c, const char* word)
{
	const size_t n = strlen(word);
	for (size_t i = 0; i < n; ++i)
	{
		if (txt_date_lower(txt_date_peek(c)) != (int32_t)(uint8_t)word[i])
		{
			return false;
		}
		++c->at;
	}
	return true;
}

static bool txt_date_starts_with(const dd_string s, const char* word)
{
	const size_t n = strlen(word);
	if (s.len < n)
	{
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		if (txt_date_lower(s.p[i]) != (int32_t)(uint8_t)word[i])
		{
			return false;
		}
	}
	return true;
}

/* ---- Big integers, for rounding a number from text exactly -------------------------------------------------- */

/* An unsigned integer in 32-bit words, least significant first. n is the word count, and the top word is not zero. */
typedef struct txt_date_big
{
	uint32_t w[TXT_DATE_BIG_WORDS];
	size_t n;
} txt_date_big;

static void txt_date_big_set(txt_date_big* b, const uint32_t v)
{
	b->w[0] = v;
	b->n = v != 0 ? 1 : 0;
}

static void txt_date_big_trim(txt_date_big* b)
{
	while (b->n != 0 && b->w[b->n - 1] == 0)
	{
		--b->n;
	}
}

/* b = b * m + add, for m and add below 2^32. */
static void txt_date_big_mul_add(txt_date_big* b, const uint32_t m, const uint32_t add)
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
		LD_CHECK(b->n < TXT_DATE_BIG_WORDS);
		b->w[b->n++] = (uint32_t)carry;
	}
}

/* b = b * 10^k. */
static void txt_date_big_mul_pow10(txt_date_big* b, size_t k)
{
	for (; k >= 9; k -= 9)
	{
		txt_date_big_mul_add(b, 1000000000u, 0);
	}
	uint32_t p = 1;
	for (size_t i = 0; i < k; ++i)
	{
		p *= 10u;
	}
	if (k != 0)
	{
		txt_date_big_mul_add(b, p, 0);
	}
}

/* out = in << bits. out and in are distinct. */
static void txt_date_big_shl(txt_date_big* out, const txt_date_big* in, const size_t bits)
{
	LD_CHECK(out != in);
	if (in->n == 0)
	{
		out->n = 0;
		return;
	}
	const size_t words = bits / 32;
	const uint32_t shift = (uint32_t)(bits % 32);
	const size_t n = in->n + words + 1;
	LD_CHECK(n <= TXT_DATE_BIG_WORDS);
	for (size_t i = 0; i < n; ++i)
	{
		out->w[i] = 0;
	}
	for (size_t i = 0; i < in->n; ++i)
	{
		const uint64_t v = (uint64_t)in->w[i] << shift;
		out->w[i + words] |= (uint32_t)v;
		out->w[i + words + 1] |= (uint32_t)(v >> 32);
	}
	out->n = n;
	txt_date_big_trim(out);
}

static int32_t txt_date_big_cmp(const txt_date_big* a, const txt_date_big* b)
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
static void txt_date_big_sub(txt_date_big* a, const txt_date_big* b)
{
	uint64_t borrow = 0;
	for (size_t i = 0; i < a->n; ++i)
	{
		const uint64_t take = (i < b->n ? b->w[i] : 0) + borrow;
		const uint64_t t = (uint64_t)a->w[i] - take;
		a->w[i] = (uint32_t)t;
		borrow = t >> 63;
	}
	LD_CHECK(borrow == 0);
	txt_date_big_trim(a);
}

static int64_t txt_date_big_bits(const txt_date_big* b)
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

/* The bits of the binary64 nearest to num / den, which is positive, rounded as an IEEE conversion rounds: to even, into
   the subnormals where the exponent runs out, and to infinity past the largest finite value. */
static uint64_t txt_date_round(const txt_date_big* num, const txt_date_big* den)
{
	int64_t b = txt_date_big_bits(num) - txt_date_big_bits(den);
	txt_date_big t = {{0}, 0};
	if (b >= 0)
	{
		txt_date_big_shl(&t, den, (size_t)b);
		if (txt_date_big_cmp(num, &t) < 0)
		{
			--b;
		}
	}
	else
	{
		txt_date_big_shl(&t, num, (size_t)-b);
		if (txt_date_big_cmp(&t, den) < 0)
		{
			--b;
		}
	}

	const bool subnormal = b < -1022;
	const int64_t unit = subnormal ? -1074 : b - 52;
	txt_date_big scaled_num = {{0}, 0};
	txt_date_big scaled_den = {{0}, 0};
	const txt_date_big* a = num;
	const txt_date_big* d = den;
	if (unit < 0)
	{
		txt_date_big_shl(&scaled_num, num, (size_t)-unit);
		a = &scaled_num;
	}
	else if (unit > 0)
	{
		txt_date_big_shl(&scaled_den, den, (size_t)unit);
		d = &scaled_den;
	}

	txt_date_big r = *a;
	uint64_t q = 0;
	for (int i = 53; i >= 0; --i)
	{
		txt_date_big_shl(&t, d, (size_t)i);
		if (txt_date_big_cmp(&r, &t) >= 0)
		{
			txt_date_big_sub(&r, &t);
			q |= UINT64_C(1) << i;
		}
	}

	txt_date_big_shl(&t, &r, 1);
	const int32_t half = txt_date_big_cmp(&t, d);
	if (half > 0 || (half == 0 && (q & 1) != 0))
	{
		++q;
	}

	if (subnormal)
	{
		return q;
	}
	LD_CHECK(q >= TXT_DATE_ONE_52 && q <= TXT_DATE_ONE_53);
	if (q == TXT_DATE_ONE_53)
	{
		q = TXT_DATE_ONE_52;
		++b;
	}
	if (b > 1023)
	{
		return TXT_DATE_INF_BITS;
	}
	return ((uint64_t)(b + 1023) << 52) | (q - TXT_DATE_ONE_52);
}

/* The significant digits of a number, most significant first. A digit past the kept ones is counted, and a nonzero one
   is remembered as sticky: the kept digits then stand for a value just above them, which rounds as the true value
   does. */
typedef struct txt_date_digits
{
	uint8_t d[TXT_DATE_DIGITS_KEPT + 1];
	size_t n;
	int64_t dropped;
	bool sticky;
} txt_date_digits;

static void txt_date_digits_add(txt_date_digits* g, const uint8_t v, const size_t keep)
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

/* The bits of digits * 10^e10, rounded. Eight hundred kept digits, and a one for a sticky tail, are enough for the
   rounding of any binary64 to be the rounding of the whole number. */
static uint64_t txt_date_decimal_bits(txt_date_digits* g, int64_t e10)
{
	if (g->n == 0)
	{
		return 0;
	}
	if (g->sticky)
	{
		g->d[g->n++] = 1;
		--e10;
	}
	const int64_t digits = (int64_t)g->n;
	if (digits + e10 >= 310)
	{
		return TXT_DATE_INF_BITS;
	}
	if (digits + e10 <= -330)
	{
		return 0;
	}

	txt_date_big num = {{0}, 0};
	txt_date_big den = {{0}, 0};
	txt_date_big_set(&num, 0);
	for (size_t i = 0; i < g->n; ++i)
	{
		txt_date_big_mul_add(&num, 10, g->d[i]);
	}
	txt_date_big_set(&den, 1);
	if (e10 >= 0)
	{
		txt_date_big_mul_pow10(&num, (size_t)e10);
	}
	else
	{
		txt_date_big_mul_pow10(&den, (size_t)-e10);
	}
	return txt_date_round(&num, &den);
}

/* The bits of digits * 2^e2, rounded: the hexadecimal form of txt_date_decimal_bits. */
static uint64_t txt_date_binary_bits(txt_date_digits* g, int64_t e2)
{
	if (g->n == 0)
	{
		return 0;
	}
	txt_date_big num = {{0}, 0};
	txt_date_big one = {{0}, 0};
	txt_date_big scaled = {{0}, 0};
	txt_date_big den = {{0}, 0};
	txt_date_big_set(&num, 0);
	for (size_t i = 0; i < g->n; ++i)
	{
		txt_date_big_mul_add(&num, 16, g->d[i]);
	}
	if (g->sticky)
	{
		txt_date_big_mul_add(&num, 2, 1);
		--e2;
	}

	const int64_t bits = txt_date_big_bits(&num);
	if (bits + e2 >= 1025)
	{
		return TXT_DATE_INF_BITS;
	}
	if (bits + e2 <= -1076)
	{
		return 0;
	}

	txt_date_big_set(&one, 1);
	if (e2 >= 0)
	{
		txt_date_big_shl(&scaled, &num, (size_t)e2);
		return txt_date_round(&scaled, &one);
	}
	txt_date_big_shl(&den, &one, (size_t)-e2);
	return txt_date_round(&num, &den);
}

/* The magnitude of the number that begins text, as from_chars reads it: a run of digits with an optional point and
   exponent, in hexadecimal after 0x, or inf and nan. False when no digit begins it. The text after the number is
   ignored, as strtod ignores it. */
static bool txt_date_scan(const dd_string s, const bool hex, uint64_t* bits)
{
	if (!hex)
	{
		if (txt_date_starts_with(s, "inf"))
		{
			*bits = TXT_DATE_INF_BITS;
			return true;
		}
		if (txt_date_starts_with(s, "nan"))
		{
			*bits = TXT_DATE_NAN_BITS;
			return true;
		}
	}

	txt_date_digits g = {{0}, 0, 0, false};
	const size_t keep = hex ? TXT_DATE_HEX_DIGITS_KEPT : TXT_DATE_DIGITS_KEPT;
	size_t i = 0;
	size_t count = 0;
	int64_t fraction = 0;

	while (i < s.len && (hex ? txt_date_is_hex(s.p[i]) : txt_date_is_digit(s.p[i])))
	{
		txt_date_digits_add(&g, (uint8_t)(hex ? txt_date_hex_value(s.p[i]) : s.p[i] - '0'), keep);
		++i;
		++count;
	}
	if (i < s.len && s.p[i] == '.')
	{
		for (++i; i < s.len && (hex ? txt_date_is_hex(s.p[i]) : txt_date_is_digit(s.p[i])); ++i)
		{
			txt_date_digits_add(&g, (uint8_t)(hex ? txt_date_hex_value(s.p[i]) : s.p[i] - '0'), keep);
			++count;
			++fraction;
		}
	}
	if (count == 0)
	{
		return false;
	}

	int64_t exponent = 0;
	if (i < s.len && txt_date_lower(s.p[i]) == (hex ? 'p' : 'e'))
	{
		size_t j = i + 1;
		bool negative = false;
		if (j < s.len && (s.p[j] == '+' || s.p[j] == '-'))
		{
			negative = s.p[j] == '-';
			++j;
		}
		for (; j < s.len && txt_date_is_digit(s.p[j]); ++j)
		{
			if (exponent < TXT_DATE_EXPONENT_LIMIT)
			{
				exponent = exponent * 10 + (s.p[j] - '0');
			}
		}
		if (negative)
		{
			exponent = -exponent;
		}
	}

	if (hex)
	{
		*bits = txt_date_binary_bits(&g, exponent - 4 * fraction + 4 * g.dropped);
	}
	else
	{
		*bits = txt_date_decimal_bits(&g, exponent - fraction + g.dropped);
	}
	return true;
}

/* The value of item, which may carry a sign. A hexadecimal item with no digit reads as zero,
   as strtod reads "0x.". */
static bool txt_date_convert(const dd_string item, double* out)
{
	LD_CHECK(item.p != NULL || item.len == 0);
	const bool negative = item.len != 0 && item.p[0] == '-';
	const size_t skip = (item.len != 0 && (item.p[0] == '-' || item.p[0] == '+')) ? 1 : 0;
	const dd_string text = ld_string_sub(item, skip, item.len - skip);
	const bool hex = text.len >= 2 && text.p[0] == '0' && txt_date_lower(text.p[1]) == 'x';
	const dd_string number = hex ? ld_string_sub(text, 2, text.len - 2) : text;

	uint64_t bits = 0;
	if (!txt_date_scan(number, hex, &bits))
	{
		if (!hex)
		{
			return false;
		}
		bits = 0;
	}
	if (negative)
	{
		bits |= TXT_DATE_SIGN_BIT;
	}
	memcpy(out, &bits, sizeof bits);
	return true;
}

static dd_string txt_date_span(const txt_date_cursor* c, const size_t start)
{
	return ld_string_sub(c->s, start, c->at - start);
}

/* %lg: after white space, a sign, then nan, inf or infinity, or the longest run that a number could go on from, read by
   the rules of strtod. A run that holds no digit fails, and so does a sign or 0x with nothing after it. */
static bool txt_date_read_real(txt_date_cursor* c, double* out)
{
	txt_date_spaces(c);
	const size_t start = c->at;
	int32_t ch = txt_date_peek(c);
	if (ch < 0)
	{
		return false;
	}

	const bool signed_item = ch == '-' || ch == '+';
	if (signed_item)
	{
		++c->at;
		ch = txt_date_peek(c);
		if (ch < 0)
		{
			return false;
		}
	}

	if (txt_date_lower(ch) == 'n')
	{
		return txt_date_take_word(c, "nan") && txt_date_convert(txt_date_span(c, start), out);
	}

	if (txt_date_lower(ch) == 'i')
	{
		if (!txt_date_take_word(c, "inf"))
		{
			return false;
		}
		if (txt_date_lower(txt_date_peek(c)) == 'i' && !txt_date_take_word(c, "inity"))
		{
			return false;
		}
		return txt_date_convert(txt_date_span(c, start), out);
	}

	bool hex = false;
	bool got_digit = false;
	bool got_dot = false;
	bool got_e = false;
	int32_t exp_char = 'e';

	if (ch == '0')
	{
		++c->at;
		ch = txt_date_peek(c);
		if (txt_date_lower(ch) == 'x')
		{
			++c->at;
			ch = txt_date_peek(c);
			hex = true;
			exp_char = 'p';
		}
		else
		{
			got_digit = true;
		}
	}

	for (; ch >= 0; ++c->at, ch = txt_date_peek(c))
	{
		const bool exponent_sign = got_e && txt_date_lower(c->s.p[c->at - 1]) == exp_char && (ch == '-' || ch == '+');
		if (txt_date_is_digit(ch) || (hex && !got_e && txt_date_is_hex(ch)))
		{
			got_digit = true;
		}
		else if (exponent_sign)
		{
			continue;
		}
		else if (got_digit && !got_e && txt_date_lower(ch) == exp_char)
		{
			got_e = true;
			got_dot = true;
		}
		else if (!got_dot && ch == '.')
		{
			got_dot = true;
		}
		else
		{
			break;
		}
	}

	const size_t sign = signed_item ? 1 : 0;
	const size_t size = c->at - start;
	if (size == sign || (hex && size == 2 + sign))
	{
		return false;
	}
	return txt_date_convert(txt_date_span(c, start), out);
}

/* A separator of a format: 0 is none, a space is any white space, and any other byte is itself. */
static bool txt_date_separator(txt_date_cursor* t, const int32_t s)
{
	if (s == 0)
	{
		return true;
	}
	if (s == ' ')
	{
		txt_date_spaces(t);
		return true;
	}
	return txt_date_is(t, s);
}

/* "THU OCT 26 16:46:04 2006", or with a colon before the year: the camera forms. */
static bool txt_date_camera(const dd_string r, const bool colon, txt_date_fields* f)
{
	txt_date_cursor t = txt_date_cursor_make(r);
	return txt_date_read_word(&t, &f->weekday) && txt_date_read_word(&t, &f->month_word) &&
	       txt_date_read_integer(&t, &f->day, 0) && txt_date_read_integer(&t, &f->hour, 0) && txt_date_is(&t, ':') &&
	       txt_date_read_integer(&t, &f->minute, 0) && txt_date_is(&t, ':') &&
	       txt_date_read_integer(&t, &f->whole_second, 0) && (!colon || txt_date_is(&t, ':')) &&
	       txt_date_read_integer(&t, &f->year, 0);
}

/* "%4d<a>%2d<a>%2d<b>%2d<c>%2d<c>%lg": numbers with separators, as the ISO and EXIF forms write them. */
static bool txt_date_numeric(const dd_string r, const int32_t a, const int32_t b, const int32_t c, txt_date_fields* f)
{
	txt_date_cursor t = txt_date_cursor_make(r);
	return txt_date_read_integer(&t, &f->year, 4) && txt_date_separator(&t, a) &&
	       txt_date_read_integer(&t, &f->month, 2) && txt_date_separator(&t, a) &&
	       txt_date_read_integer(&t, &f->day, 2) && txt_date_separator(&t, b) &&
	       txt_date_read_integer(&t, &f->hour, 2) && txt_date_separator(&t, c) &&
	       txt_date_read_integer(&t, &f->minute, 2) && txt_date_separator(&t, c) && txt_date_read_real(&t, &f->seconds);
}

/* "%4d-%2d-%2d", or with the month's name: "%4d-%3s-%2d". */
static bool txt_date_date_only(const dd_string r, const bool named, txt_date_fields* f)
{
	txt_date_cursor t = txt_date_cursor_make(r);
	return txt_date_read_integer(&t, &f->year, 4) && txt_date_is(&t, '-') &&
	       (named ? txt_date_read_word(&t, &f->month_word) : txt_date_read_integer(&t, &f->month, 2)) &&
	       txt_date_is(&t, '-') && txt_date_read_integer(&t, &f->day, 2);
}

static int32_t txt_date_month_of(const txt_words* words, const txt_date_word* name)
{
	return txt_month_of(words, ld_string_make(name->text, name->len));
}

/* The fields of the date r reads, the first form that reads it taking it: the camera forms, the numeric forms, then a
   date alone. Each form reads from the start of r and ignores what follows. */
static bool txt_date_parse_iso(const dd_string r, const txt_words* words, txt_day* out)
{
	txt_date_fields f;
	memset(&f, 0, sizeof f);
	bool success = false;

	if (r.len != 0)
	{
		if (txt_date_camera(r, false, &f) || txt_date_camera(r, true, &f))
		{
			f.month = txt_date_month_of(words, &f.month_word);
			f.seconds = f.whole_second;
			success = f.month != 0;
		}
		else if (txt_date_numeric(r, '-', ' ', ':', &f) || txt_date_numeric(r, ':', ' ', ':', &f) ||
		         txt_date_numeric(r, '-', 'T', ':', &f) || txt_date_numeric(r, 0, 'T', 0, &f) ||
		         txt_date_numeric(r, 0, 0, 0, &f))
		{
			success = true;
		}
		else if (txt_date_date_only(r, false, &f))
		{
			f.hour = 0;
			f.minute = 0;
			success = true;
		}
		else if (txt_date_date_only(r, true, &f))
		{
			f.month = txt_date_month_of(words, &f.month_word);
			f.hour = 0;
			f.minute = 0;
			success = true;
		}
	}

	if (!success)
	{
		return false;
	}
	if (!isfinite(f.seconds) || f.seconds < 0.0 || f.seconds >= 61.0)
	{
		return false;
	}

	out->year = f.year;
	out->month = f.month;
	out->day = f.day;
	out->hour = f.hour;
	out->minute = f.minute;
	out->second = (int32_t)(f.seconds + 0.1);
	return true;
}

bool txt_date_parse(txt_date* date, const dd_string text, const txt_words* words)
{
	LD_CHECK(date != NULL && words != NULL);
	txt_day day = {0, 0, 0, 0, 0, 0};
	if (!txt_date_parse_iso(text, words, &day))
	{
		return false;
	}
	*date = txt_date_from_day(day);
	return true;
}

bool txt_date_parse_exif(txt_date* date, const dd_string text, const txt_words* words)
{
	LD_CHECK(date != NULL && words != NULL);
	txt_day day = {0, 0, 0, 0, 0, 0};
	if (!txt_date_parse_iso(text, words, &day))
	{
		return false;
	}
	*date = txt_date_from_day(day);
	return date->intervals != 0;
}

bool txt_date_parse_xml(txt_date* date, const dd_string text, const txt_words* words)
{
	return txt_date_parse_exif(date, text, words);
}

txt_date txt_date_from_text(const dd_string text, const txt_words* words)
{
	txt_date date = {0};
	(void)txt_date_parse(&date, text, words);
	return date;
}

dd_status txt_date_to_xmp(const txt_date date, const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(len != NULL);
	const txt_day st = txt_date_to_day(date);
	char text[64];
	const int n = snprintf(text, sizeof text,
	                       "%04" PRId32 "-%02" PRId32 "-%02" PRId32 "T%02" PRId32 ":%02" PRId32 ":%02" PRId32, st.year,
	                       st.month, st.day, st.hour, st.minute, st.second);
	LD_CHECK(n > 0 && (size_t)n <= TXT_DATE_XMP_MAX);
	*len = (size_t)n;
	if ((size_t)n > out.len)
	{
		return DD_TOO_SMALL;
	}
	memcpy(out.p, text, (size_t)n);
	return DD_OK;
}

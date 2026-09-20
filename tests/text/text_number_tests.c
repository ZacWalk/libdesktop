// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the number suite: the readers, the fixed text of a double and the sizes against an earlier implementation's
// answers on the suite's corpora in golden/text_number.txt, bit for bit; by hand, the integers' text, the words of a
// boolean, the bounds of a double's text, the rounding, and CRC-32C against the RFC 3720 vectors and a bitwise
// reference.

#include "text_tests.h"

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static uint64_t number_bits(const double v)
{
	uint64_t bits = 0;
	memcpy(&bits, &v, sizeof bits);
	return bits;
}

static double number_from_bits(const uint64_t bits)
{
	double v = 0.0;
	memcpy(&v, &bits, sizeof v);
	return v;
}

static dd_string number_cstr(const char* text)
{
	return dd_string_cstr(text);
}

/* ---- Integers as text --------------------------------------------------------------------------------------- */

/* text is read through a pointer, after the call that wrote it: an argument beside the call could be read before it. */
static void number_expect_text(dd_test* t, const char* expected, const dd_status status, const dd_string* text)
{
	if (DD_EXPECT_OK(t, status))
	{
		DD_EXPECT_STR(t, expected, *text);
	}
}

static void integers_are_written_in_decimal(dd_test* t)
{
	static const int32_t ints[] = {0, 1, -1, 9, 10, -10, 2147483647, -2147483647 - 1, 123456789, -987654321};
	static const uint32_t uints[] = {0, 1, 4294967295u, 4000000000u};
	static const int64_t int64s[] = {0, -1, INT64_MAX, INT64_MIN, INT64_C(-4611686018427387904)};
	static const uint64_t uint64s[] = {0, 1, UINT64_MAX, UINT64_C(10000000000000000000)};
	uint8_t buf[TXT_NUMBER_INTEGER_TEXT_MAX];
	char expected[32];
	dd_string text = dd_string_make(NULL, 0);
	for (size_t i = 0; i < sizeof ints / sizeof ints[0]; ++i)
	{
		(void)snprintf(expected, sizeof expected, "%" PRId32, ints[i]);
		number_expect_text(t, expected, txt_number_int_text(ints[i], dd_slice_u8_make(buf, sizeof buf), &text), &text);
	}
	for (size_t i = 0; i < sizeof uints / sizeof uints[0]; ++i)
	{
		(void)snprintf(expected, sizeof expected, "%" PRIu32, uints[i]);
		number_expect_text(t, expected, txt_number_uint_text(uints[i], dd_slice_u8_make(buf, sizeof buf), &text),
		                   &text);
	}
	for (size_t i = 0; i < sizeof int64s / sizeof int64s[0]; ++i)
	{
		(void)snprintf(expected, sizeof expected, "%" PRId64, int64s[i]);
		number_expect_text(t, expected, txt_number_int64_text(int64s[i], dd_slice_u8_make(buf, sizeof buf), &text),
		                   &text);
	}
	for (size_t i = 0; i < sizeof uint64s / sizeof uint64s[0]; ++i)
	{
		(void)snprintf(expected, sizeof expected, "%" PRIu64, uint64s[i]);
		number_expect_text(t, expected, txt_number_uint64_text(uint64s[i], dd_slice_u8_make(buf, sizeof buf), &text),
		                   &text);
	}

	uint8_t small[3] = {0x55, 0x55, 0x55};
	text = dd_string_make(NULL, 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_number_int_text(-100, dd_slice_u8_make(small, sizeof small), &text));
	DD_EXPECT_EQ_U64(t, 0, text.len);
	DD_EXPECT_EQ_U64(t, 0x55, small[0]);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_number_int64_text(INT64_MIN, dd_slice_u8_make(buf, 19), &text));
	DD_EXPECT_OK(t, txt_number_int64_text(INT64_MIN, dd_slice_u8_make(buf, 20), &text));
}

static void booleans_are_written_with_the_words_given(dd_test* t)
{
	txt_words words = *txt_words_english();
	words.text_true = number_cstr("vrai");
	words.text_false = number_cstr("faux");
	DD_EXPECT_STR(t, "true", txt_number_bool_text(NULL, true));
	DD_EXPECT_STR(t, "false", txt_number_bool_text(txt_words_english(), false));
	DD_EXPECT_STR(t, "vrai", txt_number_bool_text(&words, true));
	DD_EXPECT_STR(t, "faux", txt_number_bool_text(&words, false));
}

/* ---- Doubles as text ---------------------------------------------------------------------------------------- */

static dd_string number_double(const double value, const int32_t digits, dd_status* status)
{
	static uint8_t buf[TXT_NUMBER_DOUBLE_TEXT_MAX];
	dd_string text = dd_string_make(NULL, 0);
	*status = txt_number_double_text(value, digits, dd_slice_u8_make(buf, sizeof buf), &text);
	return text;
}

static bool number_starts(const dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && memcmp(text.p, prefix, n) == 0;
}

static bool number_ends(const dd_string text, const char* suffix)
{
	const size_t n = strlen(suffix);
	return text.len >= n && memcmp(text.p + text.len - n, suffix, n) == 0;
}

static void a_double_is_written_in_fixed_form_within_its_bound(dd_test* t)
{
	dd_status status = DD_OK;
	dd_string text = number_double(2.5, -1, &status);
	number_expect_text(t, "2.5", status, &text);
	text = number_double(0.125, 2, &status);
	number_expect_text(t, "0.12", status, &text);
	text = number_double(0.375, 2, &status);
	number_expect_text(t, "0.38", status, &text);
	text = number_double(2.5, 0, &status);
	number_expect_text(t, "2", status, &text);
	text = number_double(1.5, 0, &status);
	number_expect_text(t, "2", status, &text);
	text = number_double(1.0, 3, &status);
	number_expect_text(t, "1.000", status, &text);
	text = number_double(0.5, -1, &status);
	number_expect_text(t, "0.5", status, &text);

	text = number_double(1.0, 371, &status);
	DD_EXPECT_OK(t, status);
	DD_EXPECT_EQ_U64(t, 373, text.len);
	text = number_double(1.0, 372, &status);
	DD_EXPECT_OK(t, status);
	DD_EXPECT_EQ_U64(t, 0, text.len);
	text = number_double(HUGE_VAL, 2, &status);
	DD_EXPECT_OK(t, status);
	DD_EXPECT_EQ_U64(t, 0, text.len);
	text = number_double((double)NAN, 2, &status);
	DD_EXPECT_OK(t, status);
	DD_EXPECT_EQ_U64(t, 0, text.len);

	text = number_double(1e300, 3, &status);
	DD_EXPECT_OK(t, status);
	DD_EXPECT_EQ_U64(t, 305, text.len);
	DD_EXPECT(t, number_starts(text, "1") && number_ends(text, ".000"));
	text = number_double(-DBL_MAX, 2, &status);
	DD_EXPECT_OK(t, status);
	DD_EXPECT_EQ_U64(t, 313, text.len);
	DD_EXPECT(t, number_starts(text, "-17976931348623157"));

	uint8_t tiny[3] = {0x55, 0x55, 0x55};
	text = dd_string_make(NULL, 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_number_double_text(2.5, 2, dd_slice_u8_make(tiny, sizeof tiny), &text));
	DD_EXPECT_EQ_U64(t, 0, text.len);
	DD_EXPECT_EQ_U64(t, 0x55, tiny[0]);
}

/* ---- Readers ------------------------------------------------------------------------------------------------ */

static void the_integer_readers_follow_their_rules(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, 12, txt_to_int(number_cstr("12abc")));
	DD_EXPECT_EQ_I64(t, 0, txt_to_int(number_cstr("")));
	DD_EXPECT_EQ_I64(t, -1, txt_to_int(number_cstr("-1")));
	DD_EXPECT_EQ_I64(t, 2147483647, txt_to_int(number_cstr("2147483647")));
	DD_EXPECT_EQ_I64(t, 0, txt_to_int(number_cstr("2147483648")));
	DD_EXPECT_EQ_I64(t, -2147483647 - 1, txt_to_int(number_cstr("-2147483648")));
	DD_EXPECT_EQ_I64(t, 12, txt_to_int64(number_cstr("a1b2")));
	DD_EXPECT_EQ_I64(t, 12, txt_to_int64(number_cstr("1-2")));
	DD_EXPECT_EQ_I64(t, -12, txt_to_int64(number_cstr("-00000000000000000000000000012")));
	DD_EXPECT_EQ_I64(t, INT64_MAX, txt_to_int64(number_cstr("9223372036854775807")));
	DD_EXPECT_EQ_I64(t, INT64_MAX, txt_to_int64(number_cstr("9223372036854775808")));
	DD_EXPECT_EQ_I64(t, -INT64_MAX, txt_to_int64(number_cstr("-9223372036854775809")));
	DD_EXPECT_EQ_U64(t, 12, txt_to_uint(number_cstr("a1b2")));
	DD_EXPECT_EQ_U64(t, UINT32_MAX, txt_to_uint(number_cstr("4294967295")));
	DD_EXPECT_EQ_U64(t, UINT32_MAX, txt_to_uint(number_cstr("4294967296")));
	DD_EXPECT_EQ_U64(t, UINT64_C(1) << 63, number_bits(txt_to_double(number_cstr("-0"))));
	DD_EXPECT_EQ_U64(t, number_bits(-2500.0), number_bits(txt_to_double(number_cstr("\t-2.5e3"))));
}

static void number_expect_int64(dd_test* t, const char* text, const bool ok, const int64_t value)
{
	int64_t out = 77;
	DD_EXPECT(t, txt_parse_int64(number_cstr(text), &out) == ok);
	DD_EXPECT_EQ_I64(t, ok ? value : 77, out);
}

static void number_expect_uint64(dd_test* t, const char* text, const bool ok, const uint64_t value)
{
	uint64_t out = 77;
	DD_EXPECT(t, txt_parse_uint64(number_cstr(text), &out) == ok);
	DD_EXPECT_EQ_U64(t, ok ? value : 77, out);
}

static void the_strict_readers_take_only_a_whole_integer(dd_test* t)
{
	number_expect_int64(t, "0", true, 0);
	number_expect_int64(t, "-12", true, -12);
	number_expect_int64(t, "+12", true, 12);
	number_expect_int64(t, "007", true, 7);
	number_expect_int64(t, "9223372036854775807", true, INT64_MAX);
	number_expect_int64(t, "-9223372036854775808", true, INT64_MIN);
	number_expect_int64(t, "9223372036854775808", false, 0);
	number_expect_int64(t, "-9223372036854775809", false, 0);
	number_expect_int64(t, "", false, 0);
	number_expect_int64(t, "-", false, 0);
	number_expect_int64(t, "+-1", false, 0);
	number_expect_int64(t, "1-2", false, 0);
	number_expect_int64(t, "2024-05-06", false, 0);
	number_expect_int64(t, "1.5e3", false, 0);
	number_expect_int64(t, " 1", false, 0);
	number_expect_int64(t, "1 ", false, 0);
	number_expect_uint64(t, "18446744073709551615", true, UINT64_MAX);
	number_expect_uint64(t, "+5", true, 5);
	number_expect_uint64(t, "18446744073709551616", false, 0);
	number_expect_uint64(t, "-0", false, 0);
	number_expect_uint64(t, "a1b2", false, 0);
}

static void number_expect_parse(dd_test* t, const char* text, const bool ok, const double value)
{
	const double untouched = 12345.5;
	double out = untouched;
	const bool got = txt_number_parse_double(number_cstr(text), &out);
	if (!DD_EXPECT(t, got == ok))
	{
		dd_test_note(t, text);
		return;
	}
	DD_EXPECT_EQ_U64(t, number_bits(ok ? value : untouched), number_bits(out));
}

static void a_whole_text_parses_to_the_nearest_double(dd_test* t)
{
	number_expect_parse(t, "0.1", true, 0.1);
	number_expect_parse(t, "-0.0", true, -0.0);
	number_expect_parse(t, "0e999", true, 0.0);
	number_expect_parse(t, "9007199254740993", true, 9007199254740992.0);
	number_expect_parse(t, "9007199254740995", true, 9007199254740996.0);
	number_expect_parse(t, "1.7976931348623158e308", true, DBL_MAX);
	number_expect_parse(t, "2.4703282292062328e-324", true, number_from_bits(1));
	number_expect_parse(t, "5e-324", true, number_from_bits(1));
	number_expect_parse(t, "inf", true, HUGE_VAL);
	number_expect_parse(t, "-Infinity", true, -HUGE_VAL);
	number_expect_parse(t, "1.7976931348623159e308", false, 0.0);
	number_expect_parse(t, "1e309", false, 0.0);
	number_expect_parse(t, "2.4703282292062327e-324", false, 0.0);
	number_expect_parse(t, "1e-400", false, 0.0);
	number_expect_parse(t, "+1", false, 0.0);
	number_expect_parse(t, " 1", false, 0.0);
	number_expect_parse(t, "0x1p3", false, 0.0);
	number_expect_parse(t, "12abc", false, 0.0);
	number_expect_parse(t, "", false, 0.0);
	number_expect_parse(t, "1_000", false, 0.0);
	number_expect_parse(t, "123456789012345e-22", true, 123456789012345e-22);
	number_expect_parse(t, "123456789012345e22", true, 123456789012345e22);
	number_expect_parse(t, "3.14159265358979", true, 3.14159265358979);
	double out = 0.0;
	DD_EXPECT(t, txt_number_parse_double(number_cstr("nan(123)"), &out) && isnan(out));
	DD_EXPECT(t, txt_number_parse_double(number_cstr("NaN"), &out) && isnan(out));
}

/* ---- Sizes and rounding ------------------------------------------------------------------------------------- */

static void number_expect_size(dd_test* t, const uint64_t bytes, const char* unit, const uint64_t n, const uint64_t dec,
                               const int32_t rounded)
{
	const txt_number_size s = txt_number_round_size(bytes);
	DD_EXPECT_STR(t, unit, s.unit);
	DD_EXPECT_EQ_U64(t, n, s.n);
	DD_EXPECT_EQ_U64(t, dec, s.dec);
	DD_EXPECT_EQ_I64(t, rounded, s.rounded);
}

static void a_size_is_counted_in_the_unit_it_fills_a_fifth_of(dd_test* t)
{
	number_expect_size(t, 0, "KB", 0, 0, 0);
	number_expect_size(t, 1536, "KB", 1, 5, 2);
	number_expect_size(t, 209715, "KB", 204, 8, 205);
	number_expect_size(t, 209716, "MB", 0, 2, 0);
	number_expect_size(t, 1048576, "MB", 1, 0, 1);
	number_expect_size(t, UINT64_MAX, "TB", 16777216, 0, 16777216);
	const txt_number_size s = txt_number_round_size(1536);
	DD_EXPECT_STR(t, "K", s.short_unit);
	DD_EXPECT_EQ_U64(t, 1024, s.div);
	DD_EXPECT_EQ_U64(t, 1536, txt_number_size_total(s));
}

static void doubles_round_halves_away_from_zero(dd_test* t)
{
	typedef struct case64
	{
		double d;
		int64_t expected;
	} case64;
	static const case64 cases[] = {
		{0.0, 0},
		{-0.0, 0},
		{0.5, 1},
		{-0.5, -1},
		{1.5, 2},
		{-1.5, -2},
		{2.5, 3},
		{-2.5, -3},
		{0.49999999999999994, 0},
		{-0.49999999999999994, 0},
		{4503599627370495.5, INT64_C(4503599627370496)},
		{4503599627370496.5, INT64_C(4503599627370496)},
		{1e18, INT64_C(1000000000000000000)},
		{-1e18, INT64_C(-1000000000000000000)},
		{9.2e18, INT64_C(9200000000000000000)},
		{-9.2e18, INT64_C(-9200000000000000000)},
		{-9223372036854775808.0, INT64_MIN},
		{123.456, 123},
		{-123.456, -123},
		{1e-310, 0},
		{1e300, INT64_MIN},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		DD_EXPECT_EQ_I64(t, cases[i].expected, txt_number_round64(cases[i].d));
	}
	DD_EXPECT_EQ_I64(t, 0, txt_number_round64(HUGE_VAL));
	DD_EXPECT_EQ_I64(t, 0, txt_number_round64(-HUGE_VAL));
	DD_EXPECT_EQ_I64(t, 0, txt_number_round64((double)NAN));

	typedef struct case32
	{
		double d;
		int32_t expected;
	} case32;
	static const case32 cases32[] = {
		{0.0, 0},
		{-0.0, 0},
		{0.5, 1},
		{-0.5, -1},
		{1.5, 2},
		{-2.5, -3},
		{0.49999999999999994, 0},
		{2147483646.5, 2147483647},
		{-2147483647.5, -2147483647 - 1},
		{2147483647.0, 2147483647},
		{-2147483648.0, -2147483647 - 1},
		{123.456, 123},
		{-123.456, -123},
		{1e-310, 0},
		{3e9, -2147483647 - 1},
	};
	for (size_t i = 0; i < sizeof cases32 / sizeof cases32[0]; ++i)
	{
		DD_EXPECT_EQ_I64(t, cases32[i].expected, txt_number_round32(cases32[i].d));
	}
	DD_EXPECT_EQ_I64(t, 0, txt_number_round32(HUGE_VAL));
	DD_EXPECT_EQ_I64(t, 0, txt_number_round32((double)NAN));

	static const float floats[] = {0.5f,       -0.5f,     1.5f,          -2.5f,         1e-40f,
	                               8388608.0f, -123.456f, 2147483520.0f, -2147483648.0f};
	static const int32_t float_expected[] = {1, -1, 2, -3, 0, 8388608, -123, 2147483520, -2147483647 - 1};
	for (size_t i = 0; i < sizeof floats / sizeof floats[0]; ++i)
	{
		DD_EXPECT_EQ_I64(t, float_expected[i], txt_number_round32_f(floats[i]));
	}
}

static void integer_quotients_round_halves_up(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, 0, txt_number_round64_u(0, 5));
	DD_EXPECT_EQ_U64(t, 5, txt_number_round64_u(5, 1));
	DD_EXPECT_EQ_U64(t, 4, txt_number_round64_u(7, 2));
	DD_EXPECT_EQ_U64(t, 0, txt_number_round64_u(1, 3));
	DD_EXPECT_EQ_U64(t, 2, txt_number_round64_u(5, 3));
	DD_EXPECT_EQ_U64(t, UINT64_C(1844674407370955162), txt_number_round64_u(UINT64_MAX, 10));
	DD_EXPECT_EQ_U64(t, UINT64_C(1) << 63, txt_number_round64_u(UINT64_MAX, 2));
	DD_EXPECT_EQ_U64(t, 1, txt_number_round64_u(UINT64_MAX, UINT64_MAX));
	DD_EXPECT_EQ_U64(t, UINT64_MAX, txt_number_round64_u(UINT64_MAX, 1));
	DD_EXPECT_EQ_U64(t, UINT64_C(9223372036854775806), txt_number_round64_u(UINT64_MAX - 4, 2));

	DD_EXPECT_EQ_I64(t, 0, txt_number_round64_i(0, 5));
	DD_EXPECT_EQ_I64(t, 4, txt_number_round64_i(7, 2));
	DD_EXPECT_EQ_I64(t, -3, txt_number_round64_i(-7, 2));
	DD_EXPECT_EQ_I64(t, -3, txt_number_round64_i(7, -2));
	DD_EXPECT_EQ_I64(t, 4, txt_number_round64_i(-7, -2));
	DD_EXPECT_EQ_I64(t, 0, txt_number_round64_i(1, 3));
	DD_EXPECT_EQ_I64(t, 0, txt_number_round64_i(-1, 3));
	DD_EXPECT_EQ_I64(t, 0, txt_number_round64_i(-5, 1000));
	DD_EXPECT_EQ_I64(t, 5, txt_number_round64_i(-5, -1));
	DD_EXPECT_EQ_I64(t, INT64_C(922337203685477580), txt_number_round64_i(INT64_MAX - 10, 10));

	DD_EXPECT_EQ_I64(t, 0, txt_number_round32_i(0, 5));
	DD_EXPECT_EQ_I64(t, 4, txt_number_round32_i(7, 2));
	DD_EXPECT_EQ_I64(t, -3, txt_number_round32_i(-7, 2));
	DD_EXPECT_EQ_I64(t, -3, txt_number_round32_i(7, -2));
	DD_EXPECT_EQ_I64(t, 4, txt_number_round32_i(-7, -2));
	DD_EXPECT_EQ_I64(t, 0, txt_number_round32_i(1, 3));
	DD_EXPECT_EQ_I64(t, 0, txt_number_round32_i(-5, 1000));
	DD_EXPECT_EQ_I64(t, 5, txt_number_round32_i(-5, -1));
	DD_EXPECT_EQ_I64(t, 214748364, txt_number_round32_i(INT32_MAX - 10, 10));
}

/* ---- CRC-32C ------------------------------------------------------------------------------------------------ */

/* CRC-32C a bit at a time, apart from the library's table. */
static uint32_t number_crc32c_bitwise(const dd_view_u8 bytes)
{
	uint32_t crc = UINT32_C(0xFFFFFFFF);
	for (size_t i = 0; i < bytes.len; ++i)
	{
		crc ^= bytes.p[i];
		for (size_t k = 0; k < 8; ++k)
		{
			crc = (crc >> 1) ^ (UINT32_C(0x82F63B78) & (UINT32_C(0) - (crc & UINT32_C(1))));
		}
	}
	return ~crc;
}

static void crc32c_matches_the_rfc_3720_vectors(dd_test* t)
{
	uint8_t data[32];
	DD_EXPECT_EQ_U64(t, 0, txt_number_crc32c(dd_view_u8_make(NULL, 0)));
	DD_EXPECT_EQ_U64(t, 0xE3069283u, txt_number_crc32c(dd_string_bytes(number_cstr("123456789"))));
	memset(data, 0, sizeof data);
	DD_EXPECT_EQ_U64(t, 0x8A9136AAu, txt_number_crc32c(dd_view_u8_make(data, sizeof data)));
	memset(data, 0xFF, sizeof data);
	DD_EXPECT_EQ_U64(t, 0x62A8AB43u, txt_number_crc32c(dd_view_u8_make(data, sizeof data)));
	for (size_t i = 0; i < sizeof data; ++i)
	{
		data[i] = (uint8_t)i;
	}
	DD_EXPECT_EQ_U64(t, 0x46DD794Eu, txt_number_crc32c(dd_view_u8_make(data, sizeof data)));
	for (size_t i = 0; i < sizeof data; ++i)
	{
		data[i] = (uint8_t)(31 - i);
	}
	DD_EXPECT_EQ_U64(t, 0x113FDB5Cu, txt_number_crc32c(dd_view_u8_make(data, sizeof data)));
}

static void crc32c_matches_a_bitwise_reference_whole_and_in_pieces(dd_test* t)
{
	static uint8_t noise[70000];
	txt_rng rng = {UINT64_C(0x9E3779B97F4A7C15)};
	txt_diff diff = {0, {0}};
	for (size_t round = 0; round < 80; ++round)
	{
		const size_t len = round <= 40 ? round : txt_rng_below(&rng, (uint32_t)sizeof noise);
		for (size_t i = 0; i < len; ++i)
		{
			noise[i] = round <= 40 ? (uint8_t)('a' + round % 26) : (uint8_t)txt_rng_next(&rng);
		}
		const dd_view_u8 bytes = dd_view_u8_make(noise, len);
		const uint32_t expected = number_crc32c_bitwise(bytes);
		uint32_t running = TXT_NUMBER_CRC32C_INIT;
		for (size_t at = 0; at < len;)
		{
			const size_t left = len - at;
			const size_t take = left < 9 ? left : 1 + txt_rng_below(&rng, 9);
			running = txt_number_crc32c_update(running, dd_view_u8_make(noise + at, take));
			at += take;
		}
		if (txt_number_crc32c(bytes) != expected || ~running != expected)
		{
			char what[64];
			(void)snprintf(what, sizeof what, "a buffer of %zu bytes", len);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

/* ---- The golden file ---------------------------------------------------------------------------------------- */

static void number_golden_text(txt_diff* diff, dd_string* record)
{
	static uint8_t expected[TXT_NUMBER_DOUBLE_TEXT_MAX];
	const double value = number_from_bits(txt_golden_x64(txt_golden_field(record)));
	const int32_t digits = (int32_t)txt_golden_i64(txt_golden_field(record));
	size_t len = 0;
	dd_status status = DD_OK;
	const dd_string text = number_double(value, digits, &status);
	if (!txt_golden_hex(txt_golden_field(record), dd_slice_u8_make(expected, sizeof expected), &len) ||
	    status != DD_OK || text.len != len || (len != 0 && memcmp(text.p, expected, len) != 0))
	{
		char what[96];
		(void)snprintf(what, sizeof what, "the text of %.17g at %" PRId32, value, digits);
		txt_diff_note(diff, what);
	}
}

static void number_golden_size(txt_diff* diff, dd_string* record)
{
	const uint64_t bytes = txt_golden_u64(txt_golden_field(record));
	const dd_string unit = txt_golden_field(record);
	const dd_string short_unit = txt_golden_field(record);
	const uint64_t n = txt_golden_u64(txt_golden_field(record));
	const uint64_t dec = txt_golden_u64(txt_golden_field(record));
	const uint64_t div = txt_golden_u64(txt_golden_field(record));
	const int64_t rounded = txt_golden_i64(txt_golden_field(record));
	const uint64_t total = txt_golden_u64(txt_golden_field(record));
	const txt_number_size s = txt_number_round_size(bytes);
	const bool same = s.unit.len == unit.len && memcmp(s.unit.p, unit.p, unit.len) == 0 &&
	                  s.short_unit.len == short_unit.len && memcmp(s.short_unit.p, short_unit.p, short_unit.len) == 0 &&
	                  s.n == n && s.dec == dec && s.div == div && s.rounded == rounded &&
	                  txt_number_size_total(s) == total;
	if (!same)
	{
		char what[64];
		(void)snprintf(what, sizeof what, "the size of %" PRIu64, bytes);
		txt_diff_note(diff, what);
	}
}

/* A reader's record: the text in hex, then what the reader the tag names answers. */
static void number_golden_reader(txt_diff* diff, const dd_string tag, dd_string* record)
{
	static uint8_t text[4096];
	size_t len = 0;
	if (!txt_golden_hex(txt_golden_field(record), dd_slice_u8_make(text, sizeof text), &len))
	{
		txt_diff_note(diff, "a record with malformed hex");
		return;
	}
	const dd_string s = dd_string_make(text, len);
	bool same = false;
	if (txt_golden_is(tag, "int"))
	{
		same = txt_to_int(s) == txt_golden_i64(txt_golden_field(record));
	}
	else if (txt_golden_is(tag, "int64"))
	{
		same = txt_to_int64(s) == txt_golden_i64(txt_golden_field(record));
	}
	else if (txt_golden_is(tag, "uint"))
	{
		same = txt_to_uint(s) == txt_golden_u64(txt_golden_field(record));
	}
	else if (txt_golden_is(tag, "double"))
	{
		same = number_bits(txt_to_double(s)) == txt_golden_x64(txt_golden_field(record));
	}
	else
	{
		const bool ok = txt_golden_u64(txt_golden_field(record)) != 0;
		const dd_string bits = txt_golden_field(record);
		double out = 12345.5;
		const bool got = txt_number_parse_double(s, &out);
		same = got == ok && (!ok || number_bits(out) == txt_golden_x64(bits)) && (ok || out == 12345.5);
	}
	if (!same)
	{
		char what[300];
		(void)snprintf(what, sizeof what, "%.*s of %s", (int)tag.len, (const char*)tag.p,
		               txt_hex_of(dd_string_bytes(s)).text);
		txt_diff_note(diff, what);
	}
}

/* Each record of golden/text_number.txt is one answer of an earlier implementation on the suite's corpora; text is hex
   and a double's bits are 16 hex digits:
     int|int64|uint <text> <decimal>     the integer readers
     double <text> <bits>                txt_to_double
     parse <text> <0|1> <bits or ->      txt_number_parse_double
     text <bits> <digits> <text or ->    txt_number_double_text
     size <bytes> <unit> <short unit> <n> <dec> <div> <rounded> <total> */
static void the_corpora_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_number.txt", &g))
	{
		return;
	}
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string tag = txt_golden_field(&record);
		if (txt_golden_is(tag, "text"))
		{
			number_golden_text(&diff, &record);
		}
		else if (txt_golden_is(tag, "size"))
		{
			number_golden_size(&diff, &record);
		}
		else if (txt_golden_is(tag, "int") || txt_golden_is(tag, "int64") || txt_golden_is(tag, "uint") ||
		         txt_golden_is(tag, "double") || txt_golden_is(tag, "parse"))
		{
			number_golden_reader(&diff, tag, &record);
		}
		else
		{
			txt_diff_note(&diff, "a record with an unknown tag");
		}
	}
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

static const dd_test_case number_cases[] = {
	{"integers_are_written_in_decimal", integers_are_written_in_decimal},
	{"booleans_are_written_with_the_words_given", booleans_are_written_with_the_words_given},
	{"a_double_is_written_in_fixed_form_within_its_bound", a_double_is_written_in_fixed_form_within_its_bound},
	{"the_integer_readers_follow_their_rules", the_integer_readers_follow_their_rules},
	{"the_strict_readers_take_only_a_whole_integer", the_strict_readers_take_only_a_whole_integer},
	{"a_whole_text_parses_to_the_nearest_double", a_whole_text_parses_to_the_nearest_double},
	{"a_size_is_counted_in_the_unit_it_fills_a_fifth_of", a_size_is_counted_in_the_unit_it_fills_a_fifth_of},
	{"doubles_round_halves_away_from_zero", doubles_round_halves_away_from_zero},
	{"integer_quotients_round_halves_up", integer_quotients_round_halves_up},
	{"crc32c_matches_the_rfc_3720_vectors", crc32c_matches_the_rfc_3720_vectors},
	{"crc32c_matches_a_bitwise_reference_whole_and_in_pieces", crc32c_matches_a_bitwise_reference_whole_and_in_pieces},
	{"the_corpora_match_the_golden_file", the_corpora_match_the_golden_file},
};

const dd_test_suite txt_number_suite = {"text.number", number_cases, sizeof number_cases / sizeof number_cases[0]};

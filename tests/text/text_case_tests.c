// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the case suite: case mapping of every code point, held to the host's golden file (the case mappings differ
// by host, as each host's C runtime keeps some code points unchanged), the text forms into the caller's slice, the
// case-insensitive and natural orders and the case-folded hash, by hand and against golden/text_compare.txt, whose
// corpora hold only text every host folds alike.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

static int32_t case_icmp(const char* a, const char* b)
{
	return txt_icmp(dd_string_cstr(a), dd_string_cstr(b));
}

static int32_t case_natural(const char* a, const char* b)
{
	return txt_natural_cmp(dd_string_cstr(a), dd_string_cstr(b));
}

/* The host's mappings: each record of its golden file names a code point and what an earlier implementation, through
   the host's C runtime, mapped it to,
     lower <code point, hex> <mapped, hex>
     upper <code point, hex> <mapped, hex>
   for every code point up to U+FFFF that maps to another; every other maps to itself. */
static void every_code_point_maps_as_the_host_maps_it(dd_test* t)
{
	static uint32_t lower[0x10000];
	static uint32_t upper[0x10000];
	for (uint32_t cp = 0; cp <= 0xFFFF; ++cp)
	{
		lower[cp] = cp;
		upper[cp] = cp;
	}
	txt_golden g;
	if (!txt_golden_open(t, txt_test_case_golden, &g))
	{
		return;
	}
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string tag = txt_golden_field(&record);
		const uint64_t cp = txt_golden_x64(txt_golden_field(&record));
		const uint64_t mapped = txt_golden_x64(txt_golden_field(&record));
		if (cp > 0xFFFF)
		{
			txt_diff_note(&diff, "a record past U+FFFF");
		}
		else if (txt_golden_is(tag, "lower"))
		{
			lower[cp] = (uint32_t)mapped;
		}
		else if (txt_golden_is(tag, "upper"))
		{
			upper[cp] = (uint32_t)mapped;
		}
		else
		{
			txt_diff_note(&diff, "a record with an unknown tag");
		}
	}
	txt_golden_read_some(t, &g);
	for (uint32_t cp = 0; cp <= 0xFFFF; ++cp)
	{
		char what[96];
		if (txt_to_lower(cp) != lower[cp])
		{
			(void)snprintf(what, sizeof what, "U+%04" PRIX32 " lowers to %04" PRIX32 ", golden %04" PRIX32, cp,
			               txt_to_lower(cp), lower[cp]);
			txt_diff_note(&diff, what);
		}
		if (txt_to_upper(cp) != upper[cp])
		{
			(void)snprintf(what, sizeof what, "U+%04" PRIX32 " uppers to %04" PRIX32 ", golden %04" PRIX32, cp,
			               txt_to_upper(cp), upper[cp]);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

static void code_points_above_u_ffff_are_unchanged(dd_test* t)
{
	txt_diff diff = {0, {0}};
	for (uint32_t cp = 0x10000; cp <= 0x1FFFFF; ++cp)
	{
		if (txt_to_lower(cp) != cp || txt_to_upper(cp) != cp)
		{
			char what[64];
			(void)snprintf(what, sizeof what, "U+%06" PRIX32 " changes", cp);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

static void case_expect_lower(dd_test* t, const dd_string text, const dd_string expected)
{
	uint8_t out[64];
	size_t len = 0;
	if (DD_EXPECT_OK(t, txt_lower_string(text, dd_slice_u8_make(out, sizeof out), &len)))
	{
		DD_EXPECT_BYTES(t, dd_string_bytes(expected), dd_view_u8_make(out, len));
	}
}

static void case_expect_upper(dd_test* t, const dd_string text, const dd_string expected)
{
	uint8_t out[64];
	size_t len = 0;
	if (DD_EXPECT_OK(t, txt_upper_string(text, dd_slice_u8_make(out, sizeof out), &len)))
	{
		DD_EXPECT_BYTES(t, dd_string_bytes(expected), dd_view_u8_make(out, len));
	}
}

static void text_forms_map_each_code_point_into_the_slice(dd_test* t)
{
	case_expect_lower(t, (dd_string)DD_STR("MiXeD Case"), (dd_string)DD_STR("mixed case"));
	case_expect_upper(t, (dd_string)DD_STR("MiXeD Case"), (dd_string)DD_STR("MIXED CASE"));
	/* Ⱥ, U+023A, lower-cases to ⱥ, U+2C65, a byte longer, and back. */
	case_expect_lower(t, (dd_string)DD_STR("\xC8\xBA"), (dd_string)DD_STR("\xE2\xB1\xA5"));
	case_expect_upper(t, (dd_string)DD_STR("\xE2\xB1\xA5"), (dd_string)DD_STR("\xC8\xBA"));
	case_expect_lower(t, (dd_string)DD_STR("\xD0\x96\xCE\x9F"), (dd_string)DD_STR("\xD0\xB6\xCE\xBF"));
	/* ß has no simple upper case; a code point above U+FFFF is unchanged. */
	case_expect_upper(t, (dd_string)DD_STR("\xC3\x9F\xF0\x90\x90\x80"), (dd_string)DD_STR("\xC3\x9F\xF0\x90\x90\x80"));
	/* Malformed text decodes by txt_utf8_pop's rules and is written again as what it decoded to: a stray byte as '?', a
	   sequence cut short and an overlong NUL as a NUL. */
	case_expect_lower(t, (dd_string)DD_STR("\x80\xFF"), (dd_string)DD_STR("??"));
	case_expect_lower(t, (dd_string)DD_STR("A\xE2\x82"), (dd_string)DD_STR("a\0"));
	case_expect_lower(t, (dd_string)DD_STR("\xC0\x80"), (dd_string)DD_STR("\0"));
	case_expect_lower(t, (dd_string)DD_STR("\xF5\x80\x80\x80"), (dd_string)DD_STR("\xF5\x80\x80\x80"));
	case_expect_lower(t, dd_string_make(NULL, 0), dd_string_make(NULL, 0));
}

static void a_short_slice_is_refused_with_the_length_needed(dd_test* t)
{
	uint8_t out[3] = {0xAA, 0xAA, 0xAA};
	size_t len = 0;
	/* "Ⱥ" lower-cases to three bytes, more than its own two. */
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_lower_string((dd_string)DD_STR("\xC8\xBA"), dd_slice_u8_make(out, 2), &len));
	DD_EXPECT_EQ_U64(t, 3, len);
	DD_EXPECT_EQ_U64(t, 0xAA, out[0]);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_upper_string((dd_string)DD_STR("abc"), dd_slice_u8_make(NULL, 0), &len));
	DD_EXPECT_EQ_U64(t, 3, len);
	DD_EXPECT_OK(t, txt_lower_string((dd_string)DD_STR("\xC8\xBA"), dd_slice_u8_make(out, 3), &len));
	DD_EXPECT_EQ_U64(t, 3, len);
}

static void icmp_answers_its_values(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, -98, case_icmp("ab", "abc"));
	DD_EXPECT_EQ_I64(t, 98, case_icmp("abc", "ab"));
	DD_EXPECT_EQ_I64(t, 1, case_icmp("", "a"));
	DD_EXPECT_EQ_I64(t, -1, case_icmp("a", ""));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("", ""));
	DD_EXPECT_EQ_I64(t, -1, case_icmp("abc", "abd"));
	DD_EXPECT_EQ_I64(t, 1, case_icmp("abd", "abc"));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("ABC", "abc"));
	DD_EXPECT_EQ_I64(t, -233, case_icmp("\xC3\xA9", "\xC3\xA9\xC3\xA9"));
	DD_EXPECT_EQ_I64(t, 0, txt_icmp((dd_string)DD_STR("\0"), (dd_string)DD_STR("\0\0")));
	DD_EXPECT_EQ_U64(t, UINT32_C(2166136261), txt_fnv1a_i(dd_string_make(NULL, 0)));
	DD_EXPECT_EQ_U64(t, txt_fnv1a_i(dd_string_cstr("Mixed")), txt_fnv1a_i(dd_string_cstr("mIXED")));
}

static void natural_order_sorts_digit_runs_by_value(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, -1, case_natural("43_09", "43_10"));
	DD_EXPECT_EQ_I64(t, 1, case_natural("file10", "file9"));
	DD_EXPECT_EQ_I64(t, 0, case_natural("file007", "file007"));
	DD_EXPECT_EQ_I64(t, 1, case_natural("file007", "file7"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("file07", "file007"));
	DD_EXPECT_EQ_I64(t, 0, case_natural("abc", "ABC"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("abc", ""));
	DD_EXPECT_EQ_I64(t, 1, case_natural("", "abc"));
}

/* A lead byte that decodes to a digit but is not one: both sides of such a pair are compared as characters, so the
   comparison always moves on; against a real digit, the lead is a run of no digits. */
static void lenient_digit_leads_order_as_characters(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, -1, case_natural("\xC0\xB0", "\xC0\xB1"));
	DD_EXPECT_EQ_I64(t, 1, case_natural("\xC0\xB1", "\xC0\xB0"));
	DD_EXPECT_EQ_I64(t, 0, case_natural("\xC0\xB0", "\xC0\xB0"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("\xC0\xB0x", "\xC0\xB0y"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("\xC0\xB5", "5"));
	DD_EXPECT_EQ_I64(t, 1, case_natural("5", "\xC0\xB5"));
	DD_EXPECT_EQ_I64(t, 1, case_natural("0\xC0\xB5", "\xC0\xB5"));
}

static void natural_order_sorts_file_names(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, -1, case_natural("43_09", "43_100"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("43_11", "43_100"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("file2", "file10"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("file99", "file100"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("file100", "file1000"));
	DD_EXPECT_EQ_I64(t, 1, case_natural("file100", "file99"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("a10", "b1"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("img009", "img010"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("1file", "2file"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("9file", "10file"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("10file", "100file"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("file1-9", "file1-10"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("file1-10", "file2-1"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("DSC_0099.jpg", "DSC_0100.jpg"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("IMG_9999.png", "IMG_10000.png"));
}

static void natural_order_sorts_long_digit_runs_by_value(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, -1, case_natural("id_99999999999999999999", "id_100000000000000000000"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("id_18446744073709551615", "id_18446744073709551616"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("id_9", "id_99999999999999999999999999"));
	DD_EXPECT_EQ_I64(t, 0, case_natural("id_99999999999999999999", "id_99999999999999999999"));
	DD_EXPECT_EQ_I64(t, -1, case_natural("id_1", "id_18446744073709551616"));
	DD_EXPECT_EQ_I64(t, 1, case_natural("id_18446744073709551616", "id_1"));
}

/* Digit runs of any length, with leading zeros, between letters: a longer run without its zeros is the larger number,
   however long, and of equal numbers the one with fewer zeros sorts first. */
static void natural_order_holds_for_digit_runs_of_any_length(dd_test* t)
{
	txt_rng rng = {19};
	txt_diff diff = {0, {0}};
	for (size_t n = 0; n < 20000; ++n)
	{
		char a[48];
		char b[48];
		uint32_t zeros[2];
		uint32_t digits[2];
		char* texts[2] = {a, b};
		for (size_t k = 0; k < 2; ++k)
		{
			size_t at = 0;
			texts[k][at++] = 'i';
			texts[k][at++] = 'd';
			texts[k][at++] = '_';
			zeros[k] = txt_rng_below(&rng, 4);
			for (uint32_t z = 0; z < zeros[k]; ++z)
			{
				texts[k][at++] = '0';
			}
			digits[k] = txt_rng_below(&rng, 30);
			for (uint32_t d = 0; d < digits[k]; ++d)
			{
				/* The first digit is never a zero, so the run's length without its zeros is digits. */
				texts[k][at++] = (char)(d == 0 ? '1' + txt_rng_below(&rng, 9) : '0' + txt_rng_below(&rng, 10));
			}
			texts[k][at] = '\0';
		}
		const int32_t order = case_natural(a, b);
		const int32_t back = case_natural(b, a);
		bool ok = order == -back;
		if (digits[0] != digits[1])
		{
			ok = ok && order == (digits[0] < digits[1] ? -1 : 1);
		}
		else if (strcmp(a + 3 + zeros[0], b + 3 + zeros[1]) != 0)
		{
			ok = ok && order == (strcmp(a + 3 + zeros[0], b + 3 + zeros[1]) < 0 ? -1 : 1);
		}
		else
		{
			ok = ok && order == (zeros[0] == zeros[1] ? 0 : (zeros[0] < zeros[1] ? -1 : 1));
		}
		if (!ok)
		{
			char what[160];
			(void)snprintf(what, sizeof what, "natural(%s, %s) = %" PRId32, a, b, order);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

static void scripts_fold_together(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, 0x445, txt_to_lower(0x425));
	DD_EXPECT_EQ_U64(t, 0x425, txt_to_upper(0x445));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("\xD0\xA5", "\xD1\x85"));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("\xD0\x90", "\xD0\xB0"));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("\xD0\x91", "\xD0\xB1"));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("\xD0\xAF", "\xD1\x8F"));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("\xD0\xA2", "\xD1\x82"));
	DD_EXPECT_EQ_I64(t, 0,
	                 case_icmp("\xD0\x9C\xD0\x9E\xD0\xA1\xD0\x9A\xD0\x92\xD0\x90",
	                           "\xD0\xBC\xD0\xBE\xD1\x81\xD0\xBA\xD0\xB2\xD0\xB0"));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("\xCE\x9F", "\xCE\xBF"));
	DD_EXPECT(t, case_icmp("\xCE\x9F", "s") != 0);
	DD_EXPECT(t, case_icmp("\xCE\xBF", "y") != 0);
	DD_EXPECT_EQ_I64(t, 0, case_icmp("\xC3\x80", "\xC3\xA0"));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("\xC3\x96", "\xC3\xB6"));
	DD_EXPECT_EQ_I64(t, 0, case_icmp("\xC3\x98", "\xC3\xB8"));
	DD_EXPECT_EQ_I64(t, 0,
	                 case_icmp("\xD0\x94\xD0\x9E\xD0\x91\xD0\xA0\xD0\x9E\xD0\x93\xD0\x9E "
	                           "\xD0\xA0\xD0\x90\xD0\x9D\xD0\x9A\xD0\xA3",
	                           "\xD0\x94\xD0\xBE\xD0\xB1\xD1\x80\xD0\xBE\xD0\xB3\xD0\xBE "
	                           "\xD1\x80\xD0\xB0\xD0\xBD\xD0\xBA\xD1\x83"));
	DD_EXPECT_EQ_I64(t, 0,
	                 case_icmp("ARABIC \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7",
	                           "Arabic \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7"));
	DD_EXPECT_EQ_I64(t, 0,
	                 case_icmp("JAPANESE \xE3\x81\x93\xE3\x82\x93\xE3\x81\xAB\xE3\x81\xA1\xE3\x81\xAF",
	                           "Japanese \xE3\x81\x93\xE3\x82\x93\xE3\x81\xAB\xE3\x81\xA1\xE3\x81\xAF"));
	DD_EXPECT_EQ_I64(t, 0,
	                 case_icmp("\xF0\x9F\x92\x89\xF0\x9F\x92\x8E\xE2\x9A\xA1",
	                           "\xF0\x9F\x92\x89\xF0\x9F\x92\x8E\xE2\x9A\xA1"));
}

static void korean_is_caseless(dd_test* t)
{
	const dd_string family = DD_STR("\xEA\xB0\x80\xEC\xA1\xB1");
	case_expect_lower(t, family, family);
	case_expect_upper(t, family, family);
	DD_EXPECT_EQ_I64(t, 0, txt_icmp(family, family));
	DD_EXPECT(t, txt_icmp(family, (dd_string)DD_STR("\xEC\x97\xAC\xED\x96\x89")) != 0);
	DD_EXPECT_EQ_U64(t, 0xAC00, txt_to_lower(0xAC00));
}

/* Each record of golden/text_compare.txt checks one answer of an earlier implementation on the golden corpora, whose
   text holds no code point the hosts fold apart:
     icmp <a> <b> <value>
     natural <a> <b> <value>
     fnv <text> <hash>
     lower <text> <lowered>
     upper <text> <uppered> */
static void the_corpora_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_compare.txt", &g))
	{
		return;
	}
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		uint8_t a[128];
		uint8_t b[128];
		uint8_t out[256];
		size_t a_len = 0;
		size_t b_len = 0;
		char what[512];
		const dd_string tag = txt_golden_field(&record);
		if (!txt_golden_hex(txt_golden_field(&record), dd_slice_u8_make(a, sizeof a), &a_len))
		{
			txt_diff_note(&diff, "a record with malformed hex");
			continue;
		}
		const dd_string sa = dd_string_make(a, a_len);
		const txt_hex_text ha = txt_hex_of(dd_string_bytes(sa));
		if (txt_golden_is(tag, "icmp") || txt_golden_is(tag, "natural"))
		{
			if (!txt_golden_hex(txt_golden_field(&record), dd_slice_u8_make(b, sizeof b), &b_len))
			{
				txt_diff_note(&diff, "a record with malformed hex");
				continue;
			}
			const dd_string sb = dd_string_make(b, b_len);
			const int64_t expected = txt_golden_i64(txt_golden_field(&record));
			const int32_t got = txt_golden_is(tag, "icmp") ? txt_icmp(sa, sb) : txt_natural_cmp(sa, sb);
			if (got != expected)
			{
				(void)snprintf(what, sizeof what, "%.*s(%s, %s) = %" PRId32 ", golden %" PRId64, (int)tag.len,
				               (const char*)tag.p, ha.text, txt_hex_of(dd_string_bytes(sb)).text, got, expected);
				txt_diff_note(&diff, what);
			}
		}
		else if (txt_golden_is(tag, "fnv"))
		{
			const uint64_t expected = txt_golden_u64(txt_golden_field(&record));
			if (txt_fnv1a_i(sa) != expected)
			{
				(void)snprintf(what, sizeof what, "fnv1a_i(%s)", ha.text);
				txt_diff_note(&diff, what);
			}
		}
		else if (txt_golden_is(tag, "lower") || txt_golden_is(tag, "upper"))
		{
			if (!txt_golden_hex(txt_golden_field(&record), dd_slice_u8_make(b, sizeof b), &b_len))
			{
				txt_diff_note(&diff, "a record with malformed hex");
				continue;
			}
			size_t len = 0;
			const dd_status st = txt_golden_is(tag, "lower")
			                         ? txt_lower_string(sa, dd_slice_u8_make(out, sizeof out), &len)
			                         : txt_upper_string(sa, dd_slice_u8_make(out, sizeof out), &len);
			if (st != DD_OK || !dd_view_u8_eq(dd_view_u8_make(out, len), dd_view_u8_make(b, b_len)))
			{
				(void)snprintf(what, sizeof what, "%.*s of %s", (int)tag.len, (const char*)tag.p, ha.text);
				txt_diff_note(&diff, what);
			}
		}
		else
		{
			txt_diff_note(&diff, "a record with an unknown tag");
		}
	}
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

static const dd_test_case case_cases[] = {
	{"every_code_point_maps_as_the_host_maps_it", every_code_point_maps_as_the_host_maps_it},
	{"code_points_above_u_ffff_are_unchanged", code_points_above_u_ffff_are_unchanged},
	{"text_forms_map_each_code_point_into_the_slice", text_forms_map_each_code_point_into_the_slice},
	{"a_short_slice_is_refused_with_the_length_needed", a_short_slice_is_refused_with_the_length_needed},
	{"icmp_answers_its_values", icmp_answers_its_values},
	{"natural_order_sorts_digit_runs_by_value", natural_order_sorts_digit_runs_by_value},
	{"lenient_digit_leads_order_as_characters", lenient_digit_leads_order_as_characters},
	{"natural_order_sorts_file_names", natural_order_sorts_file_names},
	{"natural_order_sorts_long_digit_runs_by_value", natural_order_sorts_long_digit_runs_by_value},
	{"natural_order_holds_for_digit_runs_of_any_length", natural_order_holds_for_digit_runs_of_any_length},
	{"scripts_fold_together", scripts_fold_together},
	{"korean_is_caseless", korean_is_caseless},
	{"the_corpora_match_the_golden_file", the_corpora_match_the_golden_file},
};

const dd_test_suite txt_case_suite = {"text.case", case_cases, sizeof case_cases / sizeof case_cases[0]};

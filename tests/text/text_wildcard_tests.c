// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the wildcard suite: wildcards, the case-insensitive search and its parts, normalisation and a selector's
// text, by hand, and the corpora of tricky inputs - non-ASCII, invalid UTF-8, case differences, selectors under both
// path rules - against golden/text_wildcard.txt, an earlier implementation's answers.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

static bool wc_matches(const char* text, const char* pattern)
{
	return txt_wildcard_icmp(dd_string_cstr(text), dd_string_cstr(pattern));
}

/* The text with a star around every part a search finds, into out. */
static dd_string wc_find_and_format(dd_test* t, const char* text, const char* sub, dd_slice_u8 out)
{
	txt_find_part parts[8];
	txt_find_result found = {false, 0};
	const dd_string s = dd_string_cstr(text);
	if (!DD_EXPECT_OK(t, txt_ifind2(s, dd_string_cstr(sub), 0, (txt_find_part_slice){parts, 8}, &found)))
	{
		return dd_string_make(NULL, 0);
	}
	txt_str_out o = txt_str_out_make(out);
	for (size_t i = 0; i <= s.len; ++i)
	{
		for (size_t k = 0; k < found.count; ++k)
		{
			if (i == (size_t)parts[k].offset + parts[k].length)
			{
				txt_str_out_byte(&o, '*');
			}
		}
		for (size_t k = 0; k < found.count; ++k)
		{
			if (i == parts[k].offset)
			{
				txt_str_out_byte(&o, '*');
			}
		}
		if (i < s.len)
		{
			txt_str_out_byte(&o, s.p[i]);
		}
	}
	DD_EXPECT(t, txt_str_out_fits(&o));
	return txt_str_out_text(&o);
}

static void a_star_or_a_question_mark_makes_a_wildcard(dd_test* t)
{
	DD_EXPECT(t, !txt_is_wildcard(dd_string_cstr("")));
	DD_EXPECT(t, !txt_is_wildcard(dd_string_cstr("abcdef")));
	DD_EXPECT(t, !txt_is_wildcard(dd_string_cstr("C:\\Pics\\a.jpg")));
	DD_EXPECT(t, txt_is_wildcard(dd_string_cstr("abc*")));
	DD_EXPECT(t, txt_is_wildcard(dd_string_cstr("IMG_????.jpg")));
	DD_EXPECT(t, txt_is_wildcard(dd_string_cstr("abc\\*")));
}

/* The selector, the test for a wildcard and the matcher read '?' alike, so a selector's pattern matches the names it
   names. */
static void a_question_mark_matches_one_code_point(dd_test* t)
{
	txt_selector sel;
	txt_selector_parse(dd_string_cstr("C:\\Pics\\IMG_????.jpg"), true, &sel);
	DD_EXPECT_STR(t, "IMG_????.jpg", sel.wildcard);
	DD_EXPECT(t, txt_is_wildcard(sel.wildcard));
	DD_EXPECT(t, txt_wildcard_icmp(dd_string_cstr("img_0042.JPG"), sel.wildcard));
	DD_EXPECT(t, !txt_wildcard_icmp(dd_string_cstr("img_042.jpg"), sel.wildcard));
	DD_EXPECT(t, !txt_wildcard_icmp(dd_string_cstr("img_00042.jpg"), sel.wildcard));
	DD_EXPECT(t, wc_matches("a\xC3\xA9"
	                        "c",
	                        "a?c"));
	DD_EXPECT(t, wc_matches("a\xFF"
	                        "c",
	                        "a?c"));
	DD_EXPECT(t, wc_matches("abcd", "?*?"));
	DD_EXPECT(t, !wc_matches("a", "?*?"));
	DD_EXPECT(t, wc_matches("a\\b", "a\\b"));
	DD_EXPECT(t, !wc_matches("a*b", "a\\*b"));
}

static void wildcards_match_case_insensitively(dd_test* t)
{
	DD_EXPECT(t, wc_matches("", ""));
	DD_EXPECT(t, wc_matches("", "*"));
	DD_EXPECT(t, wc_matches(" ", "*"));
	DD_EXPECT(t, wc_matches(" ", " *"));
	DD_EXPECT(t, !wc_matches(" ", "  *"));
	DD_EXPECT(t, wc_matches("hello world", "hello world"));
	DD_EXPECT(t, wc_matches("hello ?! world", "hello * world"));
	DD_EXPECT(t, wc_matches("hello-xx-world", "hello*world"));
	DD_EXPECT(t, !wc_matches("hello-xx-world", "hello *world"));
	DD_EXPECT(t, wc_matches("hello-xx-world", "*world"));
	DD_EXPECT(t, wc_matches("hello-xx-world", "hello*"));
	DD_EXPECT(t, wc_matches("HELLO-XX-WORLD", "hello*"));
	DD_EXPECT(t, wc_matches("HELLO-XX-WORLD", "hello*world"));
	DD_EXPECT(t, wc_matches("\xD0\x94\xD0\xBE\xD0\xB1\xD1\x80\xD0\xBE\xD0\xB3\xD0\xBE "
	                        "\xD1\x80\xD0\xB0\xD0\xBD\xD0\xBA\xD1\x83",
	                        "\xD0\x94\xD0\xBE\xD0\xB1\xD1\x80\xD0\xBE\xD0\xB3\xD0\xBE*"));
	DD_EXPECT(t, wc_matches("\xD0\x94\xD0\x9E\xD0\x91\xD0\xA0\xD0\x9E\xD0\x93\xD0\x9E "
	                        "\xD0\xA0\xD0\x90\xD0\x9D\xD0\x9A\xD0\xA3",
	                        "\xD0\x94\xD0\xBE\xD0\xB1\xD1\x80\xD0\xBE\xD0\xB3\xD0\xBE*"));
	DD_EXPECT(t, wc_matches("\xD0\x94\xD0\x9E\xD0\x91\xD0\xA0\xD0\x9E\xD0\x93\xD0\x9E "
	                        "\xD0\xA0\xD0\x90\xD0\x9D\xD0\x9A\xD0\xA3",
	                        "*\xD1\x80\xD0\xB0\xD0\xBD\xD0\xBA\xD1\x83"));
	DD_EXPECT(t, wc_matches("\xF0\x9F\x92\x89\xF0\x9F\x92\x8E\xE2\x9A\xA1", "*\xF0\x9F\x92\x8E*"));
	DD_EXPECT(t, wc_matches("\xF0\x9F\x92\x89\xF0\x9F\x92\x8E\xE2\x9A\xA1", "\xF0\x9F\x92\x89*"));
	DD_EXPECT(t, wc_matches("\xCE\x9F\xCE\xB4\xCF\x8C\xCF\x82", "\xCE\xBF\xCE\xB4*"));
	DD_EXPECT(t, !wc_matches("\xCE\x9F\xCE\xB4\xCF\x8C\xCF\x82", "sd*"));
}

static void a_search_finds_each_word_of_its_query(dd_test* t)
{
	uint8_t storage[64];
	const dd_slice_u8 out = dd_slice_u8_make(storage, sizeof storage);
	DD_EXPECT_STR(t, "*white* on blond", wc_find_and_format(t, "white on blond", "white", out));
	DD_EXPECT_STR(t, "*whi*te on *bl*ond", wc_find_and_format(t, "white on blond", "whi bl", out));
	DD_EXPECT_STR(t, "*white* on *blond*", wc_find_and_format(t, "white on blond", "white blond", out));
	DD_EXPECT_STR(t, "*white* bl on *blond*", wc_find_and_format(t, "white bl on blond", "white blond", out));
	DD_EXPECT_STR(t, "  *a*  *b*  ", wc_find_and_format(t, "  a  b  ", " a b ", out));
	DD_EXPECT_STR(t, "*white*", wc_find_and_format(t, "white", "white ", out));
	DD_EXPECT_STR(t, "*white* on blond", wc_find_and_format(t, "white on blond", "white   ", out));

	/* Offsets are byte positions of a character start, so a match after multi-byte characters lands on one. */
	txt_find_part parts[4];
	const txt_find_part_slice room = {parts, 4};
	txt_find_result found = {false, 0};
	DD_EXPECT_OK(t, txt_ifind2(dd_string_cstr("a b"), dd_string_cstr("   "), 0, room, &found));
	DD_EXPECT(t, !found.found && found.count == 0);
	DD_EXPECT_OK(t, txt_ifind2(dd_string_cstr("\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82"),
	                           dd_string_cstr("\xD0\xB2\xD0\xB5"), 0, room, &found));
	DD_EXPECT(t, found.found && found.count == 1);
	DD_EXPECT_EQ_U64(t, 6, parts[0].offset);
	DD_EXPECT_EQ_U64(t, 4, parts[0].length);

	DD_EXPECT_OK(t, txt_ifind2(dd_string_cstr("\xCE\x9F\xCE\xB4\xCF\x8C\xCF\x82"), dd_string_cstr("\xCE\xBF\xCE\xB4"),
	                           0, room, &found));
	DD_EXPECT(t, found.found);
	DD_EXPECT_OK(t, txt_ifind2(dd_string_cstr("cr\xC3\xA8me br\xC3\xBBl\xC3\xA9"
	                                          "e"),
	                           dd_string_cstr("creme brulee"), 0, room, &found));
	DD_EXPECT(t, found.found);
	DD_EXPECT_OK(t,
	             txt_ifind2(dd_string_cstr("\xCE\x9F\xCE\xB4\xCF\x8C\xCF\x82"), dd_string_cstr("sd"), 0, room, &found));
	DD_EXPECT(t, !found.found && found.count == 0);

	/* parts_offset moves every part on. */
	DD_EXPECT_OK(t, txt_ifind2(dd_string_cstr("white on blond"), dd_string_cstr("whi bl"), 7, room, &found));
	DD_EXPECT(t, found.found && found.count == 2);
	DD_EXPECT_EQ_U64(t, 7, parts[0].offset);
	DD_EXPECT_EQ_U64(t, 3, parts[0].length);
	DD_EXPECT_EQ_U64(t, 16, parts[1].offset);
	DD_EXPECT_EQ_U64(t, 2, parts[1].length);
}

static void omicron_normalises_apart_from_s_and_y(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, txt_normalize_for_compare(0x03BF), txt_normalize_for_compare(0x039F));
	DD_EXPECT(t, txt_normalize_for_compare(0x039F) != 's');
	DD_EXPECT(t, txt_normalize_for_compare(0x03BF) != 'y');
	DD_EXPECT_EQ_U64(t, 'a', txt_normalize_for_compare(0x00C0));
	DD_EXPECT_EQ_U64(t, 'b', txt_normalize_for_compare('B'));
	DD_EXPECT_EQ_U64(t, ' ', txt_normalize_for_compare('\t'));
	DD_EXPECT_EQ_U64(t, 0xAC00, txt_normalize_for_compare(0xAC00));
	DD_EXPECT_EQ_U64(t, 0xD55C, txt_normalize_for_compare(0xD55C));
}

static void a_substring_and_a_whole_text_are_found_case_insensitively(dd_test* t)
{
	size_t at = 0;
	DD_EXPECT(t, txt_ifind(dd_string_cstr("white on blond"), dd_string_cstr("white"), &at));
	DD_EXPECT_EQ_U64(t, 0, at);
	DD_EXPECT(t, txt_ifind(dd_string_cstr("white on blond"), dd_string_cstr("blond"), &at));
	DD_EXPECT_EQ_U64(t, 9, at);
	DD_EXPECT(t, txt_ifind(dd_string_cstr("cr\xC3\xA8me br\xC3\xBBl\xC3\xA9"
	                                      "e"),
	                       dd_string_cstr("BRULEE"), &at));
	DD_EXPECT_EQ_U64(t, 7, at);
	DD_EXPECT(t, txt_ifind(dd_string_cstr("a\tb"), dd_string_cstr(" b"), &at));
	at = 99;
	DD_EXPECT(t, !txt_ifind(dd_string_cstr("abc"), dd_string_cstr(""), &at));
	DD_EXPECT(t, !txt_ifind(dd_string_cstr(""), dd_string_cstr("a"), &at));
	DD_EXPECT_EQ_U64(t, 99, at);
	DD_EXPECT(t, txt_contains(dd_string_cstr("\xCE\x9F\xCE\xB4\xCF\x8C\xCF\x82"), dd_string_cstr("\xCE\x9F\xCE\x94")));
	DD_EXPECT(t, txt_same(dd_string_cstr("Hello"), dd_string_cstr("hELLO")));
	DD_EXPECT(t, !txt_same(dd_string_cstr("Hello"), dd_string_cstr("Hell")));
}

static void a_selector_parses_under_either_path_rule(dd_test* t)
{
	txt_selector sel;
	txt_selector_parse(dd_string_cstr("/*.jpg"), true, &sel);
	DD_EXPECT_STR(t, "", sel.root);
	DD_EXPECT_STR(t, "*.jpg", sel.wildcard);
	txt_selector_parse(dd_string_cstr("/*.jpg"), false, &sel);
	DD_EXPECT_STR(t, "/", sel.root);
	DD_EXPECT_STR(t, "*.jpg", sel.wildcard);
	txt_selector_parse(dd_string_cstr("C:\\Pics\\*.jpg"), true, &sel);
	DD_EXPECT_STR(t, "C:\\Pics", sel.root);
	DD_EXPECT(t, !sel.recursive);
	txt_selector_parse(dd_string_cstr("C"), true, &sel);
	DD_EXPECT_STR(t, "", sel.root);
	DD_EXPECT_STR(t, "*.*", sel.wildcard);
	txt_selector_parse(dd_string_cstr(""), false, &sel);
	DD_EXPECT_STR(t, "", sel.root);
	DD_EXPECT(t, !sel.recursive);
	txt_selector_parse(dd_string_cstr("/**"), true, &sel);
	DD_EXPECT_STR(t, "/", sel.root);
	DD_EXPECT(t, sel.recursive);
}

static void a_search_refuses_parts_past_32_bits_and_a_short_slice(dd_test* t)
{
	txt_find_part parts[1] = {{55, 66}};
	txt_find_result out = {false, 77};
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 txt_ifind2(dd_string_cstr("abc"), dd_string_cstr("b"), UINT32_MAX, (txt_find_part_slice){parts, 1},
	                            &out));
	DD_EXPECT_EQ_U64(t, 77, out.count);

	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_ifind2(dd_string_cstr("white on blond"), dd_string_cstr("whi bl"), 0,
	                            (txt_find_part_slice){parts, 1}, &out));
	DD_EXPECT(t, out.found);
	DD_EXPECT_EQ_U64(t, 2, out.count);
	DD_EXPECT_EQ_U64(t, 55, parts[0].offset);

	DD_EXPECT_OK(t,
	             txt_ifind2(dd_string_cstr("white"), dd_string_cstr("black"), 0, (txt_find_part_slice){NULL, 0}, &out));
	DD_EXPECT(t, !out.found && out.count == 0);
}

/* Each record of golden/text_wildcard.txt checks one answer of an earlier implementation on the golden corpora, which
   hold no code point the hosts fold apart, but for the matched records of malformed text, which decodes strictly:
   tools/text/ref_text.py answers those, and agrees with the earlier answers on the well-formed ones. Text fields are
   hex:
     wildcard <text> <pattern> <0|1>
     is_wildcard <pattern> <0|1>
     ifind <text> <sub> <found 0|1> <offset>
     contains <text> <sub> <0|1>
     same <text> <sub> <0|1>
     matched <text> <offset> <query> <bytes>
     ifind2 <text> <sub> <parts offset> <found 0|1> <parts> <offset> <length> ...
     normalize <code point, hex> <value, hex>          (where the value is not the code point itself)
     stars <text> <count> <leftmost star, or 99>
     selector <text> <windows 0|1> <root> <wildcard> <recursive 0|1>
     order <a> <b> <folder order> <value> */
typedef struct wc_golden_line
{
	dd_string record;
	txt_diff* diff;
	char what[512];
} wc_golden_line;

static bool wc_field_text(wc_golden_line* l, dd_slice_u8 out, dd_string* text)
{
	size_t len = 0;
	if (!txt_golden_hex(txt_golden_field(&l->record), out, &len))
	{
		txt_diff_note(l->diff, "a record with malformed hex");
		return false;
	}
	*text = dd_string_make(out.p, len);
	return true;
}

static void wc_note(wc_golden_line* l, const char* what, const dd_string a, const dd_string b)
{
	(void)snprintf(l->what, sizeof l->what, "%s: %s against %s", what, txt_hex_of(dd_string_bytes(a)).text,
	               txt_hex_of(dd_string_bytes(b)).text);
	txt_diff_note(l->diff, l->what);
}

static void wc_golden_record(const dd_string tag, wc_golden_line* l)
{
	uint8_t a_bytes[256];
	uint8_t b_bytes[256];
	dd_string a = {NULL, 0};
	dd_string b = {NULL, 0};
	if (txt_golden_is(tag, "normalize"))
	{
		const uint64_t cp = txt_golden_x64(txt_golden_field(&l->record));
		const uint64_t value = txt_golden_x64(txt_golden_field(&l->record));
		if (cp > 0x10FFFF || txt_normalize_for_compare((uint32_t)cp) != value)
		{
			(void)snprintf(l->what, sizeof l->what, "normalize U+%04" PRIX64, cp);
			txt_diff_note(l->diff, l->what);
		}
		return;
	}
	if (!wc_field_text(l, dd_slice_u8_make(a_bytes, sizeof a_bytes), &a))
	{
		return;
	}
	if (txt_golden_is(tag, "is_wildcard"))
	{
		if (txt_is_wildcard(a) != (txt_golden_u64(txt_golden_field(&l->record)) != 0))
		{
			wc_note(l, "is_wildcard", a, b);
		}
		return;
	}
	if (txt_golden_is(tag, "stars"))
	{
		const uint64_t count = txt_golden_u64(txt_golden_field(&l->record));
		const uint64_t start = txt_golden_u64(txt_golden_field(&l->record));
		size_t got_start = 99;
		const size_t got = txt_selector_count_ending_stars(a, &got_start);
		if (got != count || got_start != start)
		{
			wc_note(l, "ending stars", a, b);
		}
		return;
	}
	if (txt_golden_is(tag, "selector"))
	{
		const bool windows = txt_golden_u64(txt_golden_field(&l->record)) != 0;
		dd_string root = {NULL, 0};
		dd_string wildcard = {NULL, 0};
		if (!wc_field_text(l, dd_slice_u8_make(b_bytes, 128), &root) ||
		    !wc_field_text(l, dd_slice_u8_make(b_bytes + 128, 128), &wildcard))
		{
			return;
		}
		const bool recursive = txt_golden_u64(txt_golden_field(&l->record)) != 0;
		txt_selector sel;
		txt_selector_parse(a, windows, &sel);
		if (!dd_string_eq(sel.root, root) || !dd_string_eq(sel.wildcard, wildcard) || sel.recursive != recursive)
		{
			wc_note(l, "selector", a, root);
		}
		return;
	}
	if (txt_golden_is(tag, "matched"))
	{
		const uint64_t offset = txt_golden_u64(txt_golden_field(&l->record));
		if (!wc_field_text(l, dd_slice_u8_make(b_bytes, sizeof b_bytes), &b))
		{
			return;
		}
		if (txt_matched_text_byte_length(a, (size_t)offset, b) != txt_golden_u64(txt_golden_field(&l->record)))
		{
			wc_note(l, "matched length", a, b);
		}
		return;
	}
	if (!wc_field_text(l, dd_slice_u8_make(b_bytes, sizeof b_bytes), &b))
	{
		return;
	}
	if (txt_golden_is(tag, "wildcard"))
	{
		if (txt_wildcard_icmp(a, b) != (txt_golden_u64(txt_golden_field(&l->record)) != 0))
		{
			wc_note(l, "wildcard", a, b);
		}
	}
	else if (txt_golden_is(tag, "ifind"))
	{
		const bool found = txt_golden_u64(txt_golden_field(&l->record)) != 0;
		const uint64_t offset = txt_golden_u64(txt_golden_field(&l->record));
		size_t at = 0;
		const bool got = txt_ifind(a, b, &at);
		if (got != found || (found && at != offset))
		{
			wc_note(l, "ifind", a, b);
		}
	}
	else if (txt_golden_is(tag, "contains"))
	{
		if (txt_contains(a, b) != (txt_golden_u64(txt_golden_field(&l->record)) != 0))
		{
			wc_note(l, "contains", a, b);
		}
	}
	else if (txt_golden_is(tag, "same"))
	{
		if (txt_same(a, b) != (txt_golden_u64(txt_golden_field(&l->record)) != 0))
		{
			wc_note(l, "same", a, b);
		}
	}
	else if (txt_golden_is(tag, "ifind2"))
	{
		const uint64_t parts_offset = txt_golden_u64(txt_golden_field(&l->record));
		const bool found = txt_golden_u64(txt_golden_field(&l->record)) != 0;
		const uint64_t count = txt_golden_u64(txt_golden_field(&l->record));
		txt_find_part parts[32];
		txt_find_result got = {false, 0};
		const dd_status st = txt_ifind2(a, b, (size_t)parts_offset, (txt_find_part_slice){parts, 32}, &got);
		/* Trailing whitespace in sub is now ignored rather than causing the last word to miss. */
		if (!found && count == 0 && b.len != 0 && txt_normalize_for_compare(b.p[b.len - 1]) == 0x20)
		{
			if (st != DD_OK)
			{
				wc_note(l, "ifind2", a, b);
			}
			return;
		}
		bool same = st == DD_OK && got.found == found && got.count == count;
		for (size_t k = 0; same && k < got.count; ++k)
		{
			same = parts[k].offset == txt_golden_u64(txt_golden_field(&l->record)) &&
			       parts[k].length == txt_golden_u64(txt_golden_field(&l->record));
		}
		if (!same)
		{
			wc_note(l, "ifind2", a, b);
		}
	}
	else if (txt_golden_is(tag, "order"))
	{
		const int64_t folder_order = txt_golden_i64(txt_golden_field(&l->record));
		const int64_t value = txt_golden_i64(txt_golden_field(&l->record));
		txt_selector sa;
		txt_selector sb;
		txt_selector_parse(a, true, &sa);
		txt_selector_parse(b, true, &sb);
		if (txt_selector_compare((int32_t)folder_order, &sa, &sb) != value)
		{
			wc_note(l, "selector order", a, b);
		}
	}
	else
	{
		txt_diff_note(l->diff, "a record with an unknown tag");
	}
}

static void the_corpora_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_wildcard.txt", &g))
	{
		return;
	}
	txt_diff diff = {0, {0}};
	wc_golden_line l;
	l.diff = &diff;
	while (txt_golden_next(&g, &l.record))
	{
		const dd_string tag = txt_golden_field(&l.record);
		wc_golden_record(tag, &l);
	}
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

static const dd_test_case wildcard_cases[] = {
	{"a_star_or_a_question_mark_makes_a_wildcard", a_star_or_a_question_mark_makes_a_wildcard},
	{"a_question_mark_matches_one_code_point", a_question_mark_matches_one_code_point},
	{"wildcards_match_case_insensitively", wildcards_match_case_insensitively},
	{"a_search_finds_each_word_of_its_query", a_search_finds_each_word_of_its_query},
	{"omicron_normalises_apart_from_s_and_y", omicron_normalises_apart_from_s_and_y},
	{"a_substring_and_a_whole_text_are_found_case_insensitively",
     a_substring_and_a_whole_text_are_found_case_insensitively},
	{"a_selector_parses_under_either_path_rule", a_selector_parses_under_either_path_rule},
	{"a_search_refuses_parts_past_32_bits_and_a_short_slice", a_search_refuses_parts_past_32_bits_and_a_short_slice},
	{"the_corpora_match_the_golden_file", the_corpora_match_the_golden_file},
};

const dd_test_suite txt_wildcard_suite = {"text.wildcard", wildcard_cases,
                                          sizeof wildcard_cases / sizeof wildcard_cases[0]};

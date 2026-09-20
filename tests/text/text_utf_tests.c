// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the UTF-8 and UTF-16 suite: the malformed-text rules, validity by RFC 3629 over every text of up to two
// bytes, encoding at every boundary and round trips over every code point, the conversions and their refusals, and the
// digest golden/text_utf.digest of an earlier implementation's answers on corpora of malformed and valid text.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

static dd_view_u8 utf_bytes_of(const dd_string s)
{
	return dd_string_bytes(s);
}

static void continuation_bytes_are_those_of_the_form_10xxxxxx(dd_test* t)
{
	txt_diff diff = {0, {0}};
	for (uint32_t b = 0; b <= 0xFF; ++b)
	{
		const bool expected = (b & 0xC0u) == 0x80u;
		if (txt_utf8_is_continuation((uint8_t)b) != expected)
		{
			char what[64];
			(void)snprintf(what, sizeof what, "byte %02" PRIx32, b);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

static void counts_and_truncation_count_lead_bytes(dd_test* t)
{
	const dd_string text = DD_STR("a\xC3\xA9"
	                              "b");
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_count(text));
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_truncate(text, 0));
	DD_EXPECT_EQ_U64(t, 1, txt_utf8_truncate(text, 1));
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_truncate(text, 2));
	DD_EXPECT_EQ_U64(t, 4, txt_utf8_truncate(text, 3));
	DD_EXPECT_EQ_U64(t, 4, txt_utf8_truncate(text, 99));
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_count((dd_string)DD_STR("\x80\x80")));
	DD_EXPECT_EQ_U64(t, 2, txt_utf8_truncate((dd_string)DD_STR("\x80\x80"), 0));
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_count(dd_string_make(NULL, 0)));
}

/* RFC 3629's rule for a text of one or two bytes: ASCII, or a lead from C2 to DF and a continuation byte. */
static bool utf_short_text_is_valid(const dd_view_u8 bytes)
{
	if (bytes.len == 1)
	{
		return bytes.p[0] < 0x80;
	}
	return (bytes.p[0] < 0x80 && bytes.p[1] < 0x80) ||
	       (bytes.p[0] >= 0xC2 && bytes.p[0] <= 0xDF && bytes.p[1] >= 0x80 && bytes.p[1] <= 0xBF);
}

static void every_text_of_up_to_two_bytes_is_valid_by_rfc_3629(dd_test* t)
{
	txt_diff diff = {0, {0}};
	uint8_t bytes[2];
	for (uint32_t a = 0; a < 256; ++a)
	{
		bytes[0] = (uint8_t)a;
		if (txt_utf8_valid(dd_string_make(bytes, 1)) != utf_short_text_is_valid(dd_view_u8_make(bytes, 1)))
		{
			txt_diff_note(&diff, "a one-byte text");
		}
		for (uint32_t b = 0; b < 256; ++b)
		{
			bytes[1] = (uint8_t)b;
			if (txt_utf8_valid(dd_string_make(bytes, 2)) != utf_short_text_is_valid(dd_view_u8_make(bytes, 2)))
			{
				char what[64];
				(void)snprintf(what, sizeof what, "the text %02" PRIx32 " %02" PRIx32, a, b);
				txt_diff_note(&diff, what);
			}
		}
	}
	txt_diff_none(t, &diff);
}

static void validity_follows_the_rules_of_well_formed_text(dd_test* t)
{
	DD_EXPECT(t, txt_utf8_valid(dd_string_make(NULL, 0)));
	DD_EXPECT(t, txt_utf8_valid((dd_string)DD_STR("\xEF\xBF\xBF")));
	DD_EXPECT(t, txt_utf8_valid((dd_string)DD_STR("\xED\x9F\xBF")));
	DD_EXPECT(t, txt_utf8_valid((dd_string)DD_STR("\xF4\x8F\xBF\xBF")));
	DD_EXPECT(t, !txt_utf8_valid((dd_string)DD_STR("\xC0\x80")));
	DD_EXPECT(t, !txt_utf8_valid((dd_string)DD_STR("\xE0\x80\x80")));
	DD_EXPECT(t, !txt_utf8_valid((dd_string)DD_STR("\xED\xA0\x80")));
	DD_EXPECT(t, !txt_utf8_valid((dd_string)DD_STR("\xF4\x90\x80\x80")));
	DD_EXPECT(t, !txt_utf8_valid((dd_string)DD_STR("\xE2\x82")));
	DD_EXPECT(t, !txt_utf8_valid((dd_string)DD_STR("\xF5\x80\x80\x80")));
}

static void malformed_text_decodes_by_its_rules(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, '?', txt_utf8_decode((dd_string)DD_STR("\x80"), 0));
	DD_EXPECT_EQ_U64(t, '?', txt_utf8_decode((dd_string)DD_STR("\xF8\x88\x80\x80\x80"), 0));
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_decode((dd_string)DD_STR("\xE2\x82"), 0));
	DD_EXPECT_EQ_U64(t, 2, txt_utf8_step((dd_string)DD_STR("\xE2\x82"), 0));
	DD_EXPECT_EQ_U64(t, 0xD800, txt_utf8_decode((dd_string)DD_STR("\xED\xA0\x80"), 0));
	DD_EXPECT_EQ_U64(t, 0x110000, txt_utf8_decode((dd_string)DD_STR("\xF4\x90\x80\x80"), 0));
	DD_EXPECT_EQ_U64(t, 0x2042, txt_utf8_decode((dd_string)DD_STR("\xE2\x41\x42"), 0));
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_step((dd_string)DD_STR("\xE2\x41\x42"), 0));

	const dd_string ab = DD_STR("ab");
	size_t pos = 2;
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_pop(ab, &pos));
	DD_EXPECT_EQ_U64(t, 2, pos);
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_next((dd_string)DD_STR("a\x80\x80"), 1));
	DD_EXPECT_EQ_U64(t, 1, txt_utf8_prev((dd_string)DD_STR("ab\x80"), 3));
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_prev(ab, 0));
	DD_EXPECT_EQ_U64(t, 2, txt_utf8_next(ab, 2));
}

static void encoding_writes_each_width_at_its_boundaries(dd_test* t)
{
	static const struct
	{
		uint32_t cp;
		dd_string bytes;
	} cases[] = {
		{0x00, DD_STR("\x00")},
		{0x7F, DD_STR("\x7F")},
		{0x80, DD_STR("\xC2\x80")},
		{0x7FF, DD_STR("\xDF\xBF")},
		{0x800, DD_STR("\xE0\xA0\x80")},
		{0xD800, DD_STR("\xED\xA0\x80")},
		{0xFFFF, DD_STR("\xEF\xBF\xBF")},
		{0x10000, DD_STR("\xF0\x90\x80\x80")},
		{0x10FFFF, DD_STR("\xF4\x8F\xBF\xBF")},
		{0x110000, DD_STR("\xF4\x90\x80\x80")},
		{0x1FFFFF, DD_STR("\xF7\xBF\xBF\xBF")},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		uint8_t out[4] = {0};
		const size_t width = txt_utf8_encode(cases[i].cp, dd_slice_u8_make(out, sizeof out));
		DD_EXPECT_BYTES(t, dd_string_bytes(cases[i].bytes), dd_view_u8_make(out, width));
	}
}

static void every_code_point_up_to_0x1fffff_round_trips(dd_test* t)
{
	txt_diff diff = {0, {0}};
	for (uint32_t cp = 0; cp <= 0x1FFFFF; ++cp)
	{
		uint8_t out[4];
		const size_t width = txt_utf8_encode(cp, dd_slice_u8_make(out, sizeof out));
		const dd_string text = dd_string_make(out, width);
		size_t pos = 0;
		const uint32_t back = txt_utf8_pop(text, &pos);
		if (width == 0 || back != cp || pos != width || txt_utf8_count(text) != 1)
		{
			char what[64];
			(void)snprintf(what, sizeof what, "U+%" PRIX32 " encodes to %zu bytes", cp, width);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

static void encoding_refuses_a_short_buffer(dd_test* t)
{
	uint8_t out[4] = {0};
	DD_EXPECT_EQ_U64(t, 4, txt_utf8_encode(0x110000, dd_slice_u8_make(out, sizeof out)));
	DD_EXPECT_EQ_U64(t, 0xF4, out[0]);
	DD_EXPECT_EQ_U64(t, 0x80, out[2]);

	uint8_t short_out[2] = {0xAA, 0xBB};
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_encode(0x20AC, dd_slice_u8_make(short_out, 2)));
	DD_EXPECT_EQ_U64(t, 0xAA, short_out[0]);
}

static void mixed_text_converts_to_utf16_and_back(dd_test* t)
{
	const dd_string mixed = DD_STR("a\xC3\xA9\xE2\x82\xAC\xF0\x90\x8D\x88");
	const size_t wide_size = txt_utf8_to_utf16_size(mixed);
	if (!DD_EXPECT_EQ_U64(t, 5, wide_size))
	{
		return;
	}
	uint16_t wide[5];
	size_t units = 0;
	DD_EXPECT_OK(t, txt_utf8_to_utf16(mixed, (dd_slice_u16){wide, 5}, &units));
	DD_EXPECT_EQ_U64(t, 5, units);
	DD_EXPECT_EQ_U64(t, 0xD800, wide[3] & 0xFC00u);
	DD_EXPECT_EQ_U64(t, 0xDC00, wide[4] & 0xFC00u);

	uint8_t back[16];
	size_t bytes = 0;
	const dd_view_u16 view = {wide, units};
	DD_EXPECT_EQ_U64(t, mixed.len, txt_utf16_to_utf8_size(view));
	DD_EXPECT_OK(t, txt_utf16_to_utf8(view, dd_slice_u8_make(back, sizeof back), &bytes));
	DD_EXPECT_BYTES(t, utf_bytes_of(mixed), dd_view_u8_make(back, bytes));
}

static void malformed_utf16_and_surrogates_are_replaced(dd_test* t)
{
	static const uint16_t lone_lead[] = {0xD800, 'x'};
	static const uint16_t lone_trail[] = {0xDC00};
	uint8_t out[8];
	size_t bytes = 0;
	DD_EXPECT_OK(t, txt_utf16_to_utf8((dd_view_u16){lone_lead, 2}, dd_slice_u8_make(out, sizeof out), &bytes));
	DD_EXPECT_STR(t, "\xEF\xBF\xBDx", dd_string_make(out, bytes));
	DD_EXPECT_OK(t, txt_utf16_to_utf8((dd_view_u16){lone_trail, 1}, dd_slice_u8_make(out, sizeof out), &bytes));
	DD_EXPECT_STR(t, "\xEF\xBF\xBD", dd_string_make(out, bytes));

	const dd_string invalid = DD_STR("\xED\xA0\x80");
	uint16_t wide[4];
	size_t units = 0;
	DD_EXPECT_EQ_U64(t, 1, txt_utf8_to_utf16_size(invalid));
	DD_EXPECT_OK(t, txt_utf8_to_utf16(invalid, (dd_slice_u16){wide, 4}, &units));
	DD_EXPECT_EQ_U64(t, 1, units);
	DD_EXPECT_EQ_U64(t, 0xFFFD, wide[0]);

	/* U+1F600 written by a Java tool as two encoded surrogates (CESU-8) keeps its meaning. */
	const dd_string cesu = DD_STR("\xED\xA0\xBD\xED\xB8\x80");
	DD_EXPECT_EQ_U64(t, 2, txt_utf8_to_utf16_size(cesu));
	DD_EXPECT_OK(t, txt_utf8_to_utf16(cesu, (dd_slice_u16){wide, 4}, &units));
	DD_EXPECT_EQ_U64(t, 2, units);
	DD_EXPECT_EQ_U64(t, 0xD83D, wide[0]);
	DD_EXPECT_EQ_U64(t, 0xDE00, wide[1]);
}

static bool utf_detect(const dd_string bytes)
{
	return txt_utf16_detect(dd_string_bytes(bytes));
}

static void utf16_is_detected_either_way_round(dd_test* t)
{
	DD_EXPECT(t, utf_detect((dd_string)DD_STR("H\0i\0")));
	DD_EXPECT(t, utf_detect((dd_string)DD_STR("\0H\0i")));
	DD_EXPECT(t, utf_detect((dd_string)DD_STR("\xFF\xFEH\0")));
	DD_EXPECT(t, utf_detect((dd_string)DD_STR("\xFE\xFF\0H")));
	DD_EXPECT(t, !utf_detect((dd_string)DD_STR("\xFF\xFE\0\0")));
	DD_EXPECT(t, !utf_detect((dd_string)DD_STR("Hello")));
	DD_EXPECT(t, !utf_detect((dd_string)DD_STR("\xE2\x82\xACx")));
	DD_EXPECT(t, !utf_detect((dd_string)DD_STR("H")));
}

/* The decoded UTF-16 units as ASCII, one unit per expected byte. */
static void utf_expect_decoded(dd_test* t, const dd_string bytes, const dd_string expected)
{
	const dd_view_u8 v = dd_string_bytes(bytes);
	uint16_t units[8];
	const size_t n = txt_utf16_from_bytes_size(v);
	if (!DD_EXPECT(t, n <= 8))
	{
		return;
	}
	if (!DD_EXPECT_OK(t, txt_utf16_from_bytes(v, (dd_slice_u16){units, n})) || !DD_EXPECT_EQ_U64(t, expected.len, n))
	{
		return;
	}
	for (size_t i = 0; i < n; ++i)
	{
		DD_EXPECT_EQ_U64(t, expected.p[i], units[i]);
	}
}

static void utf16_bytes_decode_with_the_mark_dropped(dd_test* t)
{
	utf_expect_decoded(t, (dd_string)DD_STR("H\0i\0"), (dd_string)DD_STR("Hi"));
	utf_expect_decoded(t, (dd_string)DD_STR("\0H\0i"), (dd_string)DD_STR("Hi"));
	utf_expect_decoded(t, (dd_string)DD_STR("\xFF\xFEH\0i\0"), (dd_string)DD_STR("Hi"));
	utf_expect_decoded(t, (dd_string)DD_STR("\xFE\xFF\0H\0i"), (dd_string)DD_STR("Hi"));
	/* Four zero bytes first read little-endian, so the next unit is 41 00. */
	utf_expect_decoded(t, (dd_string)DD_STR("\0\0\0\0A\0"), (dd_string)DD_STR("\0\0A"));
	DD_EXPECT_EQ_U64(t, 0, txt_utf16_from_bytes_size(dd_view_u8_make(NULL, 0)));
}

static void short_buffers_are_refused_with_the_size_they_need(dd_test* t)
{
	const dd_string text = DD_STR("\xF0\x9F\x98\x80");
	uint16_t wide[1] = {0x1234};
	size_t units = 7;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_utf8_to_utf16(text, (dd_slice_u16){wide, 1}, &units));
	DD_EXPECT_EQ_U64(t, 0x1234, wide[0]);
	DD_EXPECT_EQ_U64(t, 2, units);

	static const uint16_t euro[] = {0x20AC};
	uint8_t bytes[2] = {0x55, 0x55};
	size_t count = 7;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_utf16_to_utf8((dd_view_u16){euro, 1}, dd_slice_u8_make(bytes, 2), &count));
	DD_EXPECT_EQ_U64(t, 0x55, bytes[0]);
	DD_EXPECT_EQ_U64(t, 3, count);

	const dd_string source = DD_STR("H\0i\0");
	uint16_t out[1] = {0x4444};
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_utf16_from_bytes(dd_string_bytes(source), (dd_slice_u16){out, 1}));
	DD_EXPECT_EQ_U64(t, 0x4444, out[0]);
}

/* ---- The golden digest ------------------------------------------------------------------------------------------ */

/* The bytes the UTF-8 rules treat apart: ASCII, the stray continuation bytes, every lead, and the bytes never valid. */
static const uint8_t utf_golden_bytes[] = {0x00, 0x30, 0x39, 0x41, 0x7F, 0x80, 0x8F, 0x90, 0x9F, 0xA0, 0xB0,
                                           0xBF, 0xC0, 0xC1, 0xC2, 0xDF, 0xE0, 0xE1, 0xEC, 0xED, 0xEE, 0xEF,
                                           0xF0, 0xF1, 0xF3, 0xF4, 0xF5, 0xF7, 0xF8, 0xFE, 0xFF};

/* A text of up to max bytes, drawn by the generator the goldens were made with: half from the bytes above, half any
   byte, so valid and malformed text both occur. */
typedef struct utf_text
{
	uint8_t bytes[16];
	size_t len;
} utf_text;

static utf_text utf_random_bytes(txt_rng* rng, const uint32_t max)
{
	utf_text text;
	text.len = txt_rng_next(rng) % (max + 1);
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint32_t pick = txt_rng_next(rng);
		text.bytes[i] = (pick & 1) == 0 ? utf_golden_bytes[(pick >> 8) % sizeof utf_golden_bytes]
		                                : (uint8_t)(pick >> 16);
	}
	return text;
}

static dd_string utf_text_string(const utf_text* text)
{
	return dd_string_make(text->bytes, text->len);
}

static void utf_text_record(txt_line* line, const char* tag, const utf_text* text)
{
	txt_line_start(line, tag);
	txt_line_hex(line, dd_view_u8_make(text->bytes, text->len));
}

/* The bytes of every text of up to four bytes drawn from those that mark, zero, and decide the order, then of random
   text, each detected and read as UTF-16. */
static void utf_bytes16_record(txt_digest* d, txt_line* line, const utf_text* text)
{
	uint16_t units[16];
	const dd_view_u8 bytes = dd_view_u8_make(text->bytes, text->len);
	const size_t size = txt_utf16_from_bytes_size(bytes);
	const dd_status st = size <= 16 ? txt_utf16_from_bytes(bytes, (dd_slice_u16){units, size}) : DD_TOO_SMALL;
	if (st != DD_OK)
	{
		txt_digest_note(d, "bytes that would not read as UTF-16");
	}
	utf_text_record(line, "bytes16", text);
	txt_line_u64(line, txt_utf16_detect(bytes) ? 1 : 0);
	txt_line_units(line, (dd_view_u16){units, st == DD_OK ? size : 0});
	txt_digest_record(d, line);
}

/* The golden file's records, section by section, each on the first 2000 texts of its generator:
     count <text> <code points>, then truncate <text> <max> <bytes> for every max to one past the length
     valid <text> <0|1>
     pop <text> <pos> <code point, hex> <position after> <prev> <next>   at every position to the length
     utf16 <text> <units>
     utf8 <units> <text>   units of the special values or any value
     bytes16 <bytes> <detected 0|1> <units>   every text of up to four bytes from 00 41 80 FE FF, then random text */
static void utf_generate(txt_digest* d)
{
	static txt_line line;
	static const uint16_t special[] = {0x0000, 0x0041, 0x00E9, 0x20AC, 0xD7FF, 0xD800, 0xD83D,
	                                   0xDBFF, 0xDC00, 0xDE00, 0xDFFF, 0xE000, 0xFFFD, 0xFFFF};
	static const uint8_t set[] = {0x00, 0x41, 0x80, 0xFE, 0xFF};

	txt_digest_section(d, "count");
	txt_rng rng = {5};
	for (int n = 0; n < 2000; ++n)
	{
		const utf_text text = utf_random_bytes(&rng, 10);
		const dd_string s = utf_text_string(&text);
		utf_text_record(&line, "count", &text);
		txt_line_u64(&line, txt_utf8_count(s));
		txt_digest_record(d, &line);
		for (size_t max = 0; max <= text.len + 1; ++max)
		{
			utf_text_record(&line, "truncate", &text);
			txt_line_u64(&line, max);
			txt_line_u64(&line, txt_utf8_truncate(s, max));
			txt_digest_record(d, &line);
		}
	}

	txt_digest_section(d, "valid");
	rng.state = 9;
	for (int n = 0; n < 2000; ++n)
	{
		const utf_text text = utf_random_bytes(&rng, 8);
		utf_text_record(&line, "valid", &text);
		txt_line_u64(&line, txt_utf8_valid(utf_text_string(&text)) ? 1 : 0);
		txt_digest_record(d, &line);
	}

	txt_digest_section(d, "pop");
	rng.state = 21;
	for (int n = 0; n < 2000; ++n)
	{
		const utf_text text = utf_random_bytes(&rng, 9);
		const dd_string s = utf_text_string(&text);
		for (size_t pos = 0; pos <= text.len; ++pos)
		{
			size_t after = pos;
			const uint32_t cp = txt_utf8_pop(s, &after);
			if (txt_utf8_step(s, pos) != after || txt_utf8_decode(s, pos) != cp)
			{
				txt_digest_note(d, "a step or decode apart from the pop at the same position");
			}
			utf_text_record(&line, "pop", &text);
			txt_line_u64(&line, pos);
			txt_line_x64(&line, cp);
			txt_line_u64(&line, after);
			txt_line_u64(&line, txt_utf8_prev(s, pos));
			txt_line_u64(&line, txt_utf8_next(s, pos));
			txt_digest_record(d, &line);
		}
	}

	txt_digest_section(d, "utf16");
	rng.state = 41;
	for (int n = 0; n < 2000; ++n)
	{
		const utf_text text = utf_random_bytes(&rng, 9);
		const dd_string s = utf_text_string(&text);
		uint16_t units[16];
		size_t written = 0;
		if (txt_utf8_to_utf16(s, (dd_slice_u16){units, 16}, &written) != DD_OK || txt_utf8_to_utf16_size(s) != written)
		{
			txt_digest_note(d, "text that would not convert to UTF-16 in the size it names");
		}
		utf_text_record(&line, "utf16", &text);
		txt_line_units(&line, (dd_view_u16){units, written});
		txt_digest_record(d, &line);
	}

	txt_digest_section(d, "utf8");
	rng.state = 43;
	for (int n = 0; n < 2000; ++n)
	{
		uint16_t units[16];
		const size_t count = txt_rng_next(&rng) % 9;
		for (size_t i = 0; i < count; ++i)
		{
			const uint32_t pick = txt_rng_next(&rng);
			units[i] = (pick & 1) == 0 ? special[(pick >> 8) % (sizeof special / sizeof special[0])]
			                           : (uint16_t)(pick >> 12);
		}
		uint8_t out[64];
		size_t written = 0;
		const dd_view_u16 view = {units, count};
		if (txt_utf16_to_utf8(view, dd_slice_u8_make(out, sizeof out), &written) != DD_OK ||
		    txt_utf16_to_utf8_size(view) != written)
		{
			txt_digest_note(d, "units that would not convert to UTF-8 in the size they name");
		}
		txt_line_start(&line, "utf8");
		txt_line_units(&line, view);
		txt_line_hex(&line, dd_view_u8_make(out, written));
		txt_digest_record(d, &line);
	}

	txt_digest_section(d, "bytes16");
	for (size_t len = 0, combos = 1; len <= 4; ++len, combos *= sizeof set)
	{
		for (size_t code = 0; code < combos; ++code)
		{
			utf_text text;
			size_t rest = code;
			text.len = len;
			for (size_t i = 0; i < len; ++i, rest /= sizeof set)
			{
				text.bytes[i] = set[rest % sizeof set];
			}
			utf_bytes16_record(d, &line, &text);
		}
	}
	rng.state = 47;
	for (int n = 0; n < 2000; ++n)
	{
		const utf_text text = utf_random_bytes(&rng, 9);
		utf_bytes16_record(d, &line, &text);
	}
}

static void the_corpora_match_the_golden_digest(dd_test* t)
{
	(void)txt_digest_check(t, "text_utf", utf_generate);
}

static const dd_test_case utf_cases[] = {
	{"continuation_bytes_are_those_of_the_form_10xxxxxx", continuation_bytes_are_those_of_the_form_10xxxxxx},
	{"counts_and_truncation_count_lead_bytes", counts_and_truncation_count_lead_bytes},
	{"every_text_of_up_to_two_bytes_is_valid_by_rfc_3629", every_text_of_up_to_two_bytes_is_valid_by_rfc_3629},
	{"validity_follows_the_rules_of_well_formed_text", validity_follows_the_rules_of_well_formed_text},
	{"malformed_text_decodes_by_its_rules", malformed_text_decodes_by_its_rules},
	{"encoding_writes_each_width_at_its_boundaries", encoding_writes_each_width_at_its_boundaries},
	{"every_code_point_up_to_0x1fffff_round_trips", every_code_point_up_to_0x1fffff_round_trips},
	{"encoding_refuses_a_short_buffer", encoding_refuses_a_short_buffer},
	{"mixed_text_converts_to_utf16_and_back", mixed_text_converts_to_utf16_and_back},
	{"malformed_utf16_and_surrogates_are_replaced", malformed_utf16_and_surrogates_are_replaced},
	{"utf16_is_detected_either_way_round", utf16_is_detected_either_way_round},
	{"utf16_bytes_decode_with_the_mark_dropped", utf16_bytes_decode_with_the_mark_dropped},
	{"short_buffers_are_refused_with_the_size_they_need", short_buffers_are_refused_with_the_size_they_need},
	{"the_corpora_match_the_golden_digest", the_corpora_match_the_golden_digest},
};

const dd_test_suite txt_utf_suite = {"text.utf", utf_cases, sizeof utf_cases / sizeof utf_cases[0]};

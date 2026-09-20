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
	/* Each stray byte is a code point of its own. */
	DD_EXPECT_EQ_U64(t, 2, txt_utf8_count((dd_string)DD_STR("\x80\x80")));
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_truncate((dd_string)DD_STR("\x80\x80"), 0));
	DD_EXPECT_EQ_U64(t, 1, txt_utf8_truncate((dd_string)DD_STR("\x80\x80"), 1));
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_count((dd_string)DD_STR("\xC3\xA9\x80\x41")));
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

/* A byte that opens no well-formed sequence is U+FFFD and one byte long, whatever follows it. */
static void malformed_text_decodes_by_its_rules(dd_test* t)
{
	static const dd_string malformed[] = {
		DD_STR("\x80"),
		DD_STR("\xF8\x88\x80\x80\x80"),
		DD_STR("\xE2\x82"),
		DD_STR("\xED\xA0\x80"),
		DD_STR("\xF4\x90\x80\x80"),
		DD_STR("\xE2\x41\x42"),
		DD_STR("\xC0\xAF"),
		DD_STR("\xC0\x80"),
		DD_STR("\xE0\x9F\xBF"),
		DD_STR("\xF0\x8F\xBF\xBF"),
		DD_STR("\xF5\x80\x80\x80"),
		DD_STR("\xC3\x41"),
	};
	for (size_t i = 0; i < sizeof malformed / sizeof malformed[0]; ++i)
	{
		size_t pos = 0;
		DD_EXPECT_EQ_U64(t, 0xFFFD, txt_utf8_decode(malformed[i], 0));
		DD_EXPECT_EQ_U64(t, 1, txt_utf8_step(malformed[i], 0));
		DD_EXPECT_EQ_U64(t, 0xFFFD, txt_utf8_pop(malformed[i], &pos));
		DD_EXPECT_EQ_U64(t, 1, pos);
		DD_EXPECT_EQ_U64(t, 1, txt_utf8_next(malformed[i], 0));
	}
	/* The byte after a bad lead is read for itself: C3 41 is U+FFFD then 'A'. */
	DD_EXPECT_EQ_U64(t, 'A', txt_utf8_decode((dd_string)DD_STR("\xC3\x41"), 1));
	DD_EXPECT_EQ_U64(t, 0x10FFFF, txt_utf8_decode((dd_string)DD_STR("\xF4\x8F\xBF\xBF"), 0));

	const dd_string ab = DD_STR("ab");
	size_t pos = 2;
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_pop(ab, &pos));
	DD_EXPECT_EQ_U64(t, 2, pos);
	DD_EXPECT_EQ_U64(t, 2, txt_utf8_next((dd_string)DD_STR("a\x80\x80"), 1));
	DD_EXPECT_EQ_U64(t, 2, txt_utf8_prev((dd_string)DD_STR("ab\x80"), 3));
	DD_EXPECT_EQ_U64(t, 0, txt_utf8_prev(ab, 0));
	DD_EXPECT_EQ_U64(t, 2, txt_utf8_next(ab, 2));
}

/* Inside a well-formed sequence, floor, prev and next move to its ends; a stray continuation byte is a boundary. */
static void positions_inside_a_sequence_snap_to_its_ends(dd_test* t)
{
	const dd_string text = DD_STR("a\xC3\xA9\xF0\x9F\x98\x80\x80");
	DD_EXPECT_EQ_U64(t, 1, txt_utf8_floor(text, 2));
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_next(text, 2));
	DD_EXPECT_EQ_U64(t, 1, txt_utf8_prev(text, 2));
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_floor(text, 5));
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_floor(text, 6));
	DD_EXPECT_EQ_U64(t, 7, txt_utf8_next(text, 4));
	DD_EXPECT_EQ_U64(t, 7, txt_utf8_floor(text, 7));
	DD_EXPECT_EQ_U64(t, 8, txt_utf8_next(text, 7));
	DD_EXPECT_EQ_U64(t, 7, txt_utf8_prev(text, 8));
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_prev(text, 7));
	DD_EXPECT_EQ_U64(t, 8, txt_utf8_floor(text, 8));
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
		{0xD7FF, DD_STR("\xED\x9F\xBF")},
		{0xD800, DD_STR("\xEF\xBF\xBD")},
		{0xDFFF, DD_STR("\xEF\xBF\xBD")},
		{0xE000, DD_STR("\xEE\x80\x80")},
		{0xFFFF, DD_STR("\xEF\xBF\xBF")},
		{0x10000, DD_STR("\xF0\x90\x80\x80")},
		{0x10FFFF, DD_STR("\xF4\x8F\xBF\xBF")},
		{0x110000, DD_STR("\xEF\xBF\xBD")},
		{0x1FFFFF, DD_STR("\xEF\xBF\xBD")},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		uint8_t out[4] = {0};
		const size_t width = txt_utf8_encode(cases[i].cp, dd_slice_u8_make(out, sizeof out));
		DD_EXPECT_BYTES(t, dd_string_bytes(cases[i].bytes), dd_view_u8_make(out, width));
	}
}

/* Every scalar value round trips; a surrogate or a value past U+10FFFF comes back as U+FFFD. */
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
		const bool scalar = cp <= 0x10FFFF && (cp < 0xD800 || cp > 0xDFFF);
		if (width == 0 || back != (scalar ? cp : 0xFFFD) || pos != width || txt_utf8_count(text) != 1 ||
		    !txt_utf8_valid(text))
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
	DD_EXPECT_EQ_U64(t, 3, txt_utf8_encode(0x110000, dd_slice_u8_make(out, sizeof out)));
	DD_EXPECT_EQ_U64(t, 0xEF, out[0]);
	DD_EXPECT_EQ_U64(t, 0xBD, out[2]);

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

	/* A surrogate written in UTF-8 is three bytes that open no well-formed sequence, so three U+FFFD, never a lone
	   surrogate unit; a value past U+10FFFF and a sequence cut short likewise never write a stray unit or a NUL. */
	static const dd_string invalid[] = {DD_STR("\xED\xA0\x80"), DD_STR("\xF4\x90\x80"), DD_STR("\xE2\x82\xE2")};
	for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
	{
		uint16_t wide[4] = {0};
		size_t units = 0;
		DD_EXPECT_EQ_U64(t, 3, txt_utf8_to_utf16_size(invalid[i]));
		DD_EXPECT_OK(t, txt_utf8_to_utf16(invalid[i], (dd_slice_u16){wide, 4}, &units));
		DD_EXPECT_EQ_U64(t, 3, units);
		DD_EXPECT_EQ_U64(t, 0xFFFD, wide[0]);
		DD_EXPECT_EQ_U64(t, 0xFFFD, wide[1]);
		DD_EXPECT_EQ_U64(t, 0xFFFD, wide[2]);
	}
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
     valid <text> <0|1>
     utf8 <units> <text>   units of the special values or any value
     bytes16 <bytes> <detected 0|1> <units>   every text of up to four bytes from 00 41 80 FE FF, then random text
   Stepping, counting and conversion to UTF-16 are held to utf_reference instead, on the corpora of
   decoding_agrees_with_the_reference_on_the_corpora. */
static void utf_generate(txt_digest* d)
{
	static txt_line line;
	static const uint16_t special[] = {0x0000, 0x0041, 0x00E9, 0x20AC, 0xD7FF, 0xD800, 0xD83D,
	                                   0xDBFF, 0xDC00, 0xDE00, 0xDFFF, 0xE000, 0xFFFD, 0xFFFF};
	static const uint8_t set[] = {0x00, 0x41, 0x80, 0xFE, 0xFF};

	txt_rng rng = {9};
	txt_digest_section(d, "valid");
	for (int n = 0; n < 2000; ++n)
	{
		const utf_text text = utf_random_bytes(&rng, 8);
		utf_text_record(&line, "valid", &text);
		txt_line_u64(&line, txt_utf8_valid(utf_text_string(&text)) ? 1 : 0);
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

/* The reference decoder, written from the definition rather than the table of leads: a sequence is read by the length
   its lead's high bits give, every byte after the lead must be a continuation, and the value must need that length and
   be a scalar value. Anything else is U+FFFD and one byte long. */
static size_t utf_reference_at(const utf_text* text, size_t pos, uint32_t* cp)
{
	static const uint32_t least[5] = {0, 0, 0x80, 0x800, 0x10000};
	const uint8_t lead = text->bytes[pos];
	const size_t len = lead < 0x80 ? 1 : (lead >> 5) == 6 ? 2 : (lead >> 4) == 14 ? 3 : (lead >> 3) == 30 ? 4 : 0;
	*cp = 0xFFFD;
	if (len == 0 || len > text->len - pos)
	{
		return 1;
	}
	uint32_t value = len == 1 ? lead : (uint32_t)lead & (0x7Fu >> len);
	for (size_t i = 1; i < len; ++i)
	{
		if ((text->bytes[pos + i] >> 6) != 2)
		{
			return 1;
		}
		value = (value << 6) | (uint32_t)(text->bytes[pos + i] & 0x3F);
	}
	if (value < least[len] || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF))
	{
		return 1;
	}
	*cp = value;
	return len;
}

/* Every text the generators draw, decoded by the reference: the code point at and the boundaries around each position,
   the count, the truncations and the UTF-16 units. */
static void utf_check_against_reference(txt_diff* diff, const utf_text* text)
{
	const dd_string s = utf_text_string(text);
	bool boundary[17] = {false};
	uint32_t cps[17] = {0};
	size_t ends[17] = {0};
	uint16_t units[40];
	size_t unit_count = 0;
	size_t count = 0;
	for (size_t pos = 0; pos < text->len;)
	{
		boundary[pos] = true;
		const size_t len = utf_reference_at(text, pos, &cps[pos]);
		ends[pos] = pos + len;
		if (cps[pos] > 0xFFFF)
		{
			units[unit_count++] = (uint16_t)(0xD800 + ((cps[pos] - 0x10000) >> 10));
			units[unit_count++] = (uint16_t)(0xDC00 + (cps[pos] & 0x3FF));
		}
		else
		{
			units[unit_count++] = (uint16_t)cps[pos];
		}
		++count;
		pos += len;
	}
	boundary[text->len] = true;
	bool ok = txt_utf8_count(s) == count && txt_utf8_to_utf16_size(s) == unit_count;
	uint16_t got[40];
	size_t got_count = 0;
	ok = ok && txt_utf8_to_utf16(s, (dd_slice_u16){got, 40}, &got_count) == DD_OK && got_count == unit_count &&
	     memcmp(got, units, unit_count * sizeof units[0]) == 0;
	size_t counted = 0;
	for (size_t pos = 0; pos <= text->len; ++pos)
	{
		size_t floor = pos;
		while (!boundary[floor])
		{
			--floor;
		}
		size_t next = pos;
		do
		{
			next = next < text->len ? next + 1 : next;
		} while (!boundary[next]);
		size_t prev = pos;
		while (prev > 0 && !boundary[--prev])
		{
		}
		ok = ok && txt_utf8_floor(s, pos) == floor && txt_utf8_next(s, pos) == next && txt_utf8_prev(s, pos) == prev;
		ok = ok && txt_utf8_truncate(s, counted) == (boundary[pos] ? pos : next);
		if (pos < text->len && boundary[pos])
		{
			size_t after = pos;
			ok = ok && txt_utf8_pop(s, &after) == cps[pos] && after == ends[pos];
			ok = ok && txt_utf8_decode(s, pos) == cps[pos] && txt_utf8_step(s, pos) == ends[pos];
			++counted;
		}
	}
	ok = ok && txt_utf8_truncate(s, counted + 1) == text->len;
	if (!ok)
	{
		char what[216];
		(void)snprintf(what, sizeof what, "the text %s", txt_hex_of(dd_string_bytes(s)).text);
		txt_diff_note(diff, what);
	}
}

/* The corpora the golden files' generators draw - random text of every kind, and every text of up to three bytes from
   the bytes the rules treat apart - decoded as the reference decodes them. */
static void decoding_agrees_with_the_reference_on_the_corpora(dd_test* t)
{
	txt_diff diff = {0, {0}};
	static const uint64_t seeds[] = {5, 21, 41};
	for (size_t k = 0; k < sizeof seeds / sizeof seeds[0]; ++k)
	{
		txt_rng rng = {seeds[k]};
		for (int n = 0; n < 20000; ++n)
		{
			const utf_text text = utf_random_bytes(&rng, 10);
			utf_check_against_reference(&diff, &text);
		}
	}
	const size_t kinds = sizeof utf_golden_bytes;
	for (size_t len = 0, combos = 1; len <= 3; ++len, combos *= kinds)
	{
		for (size_t code = 0; code < combos; ++code)
		{
			utf_text text;
			size_t rest = code;
			text.len = len;
			for (size_t i = 0; i < len; ++i, rest /= kinds)
			{
				text.bytes[i] = utf_golden_bytes[rest % kinds];
			}
			utf_check_against_reference(&diff, &text);
		}
	}
	txt_diff_none(t, &diff);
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
	{"positions_inside_a_sequence_snap_to_its_ends", positions_inside_a_sequence_snap_to_its_ends},
	{"encoding_writes_each_width_at_its_boundaries", encoding_writes_each_width_at_its_boundaries},
	{"every_code_point_up_to_0x1fffff_round_trips", every_code_point_up_to_0x1fffff_round_trips},
	{"encoding_refuses_a_short_buffer", encoding_refuses_a_short_buffer},
	{"mixed_text_converts_to_utf16_and_back", mixed_text_converts_to_utf16_and_back},
	{"malformed_utf16_and_surrogates_are_replaced", malformed_utf16_and_surrogates_are_replaced},
	{"utf16_is_detected_either_way_round", utf16_is_detected_either_way_round},
	{"utf16_bytes_decode_with_the_mark_dropped", utf16_bytes_decode_with_the_mark_dropped},
	{"short_buffers_are_refused_with_the_size_they_need", short_buffers_are_refused_with_the_size_they_need},
	{"decoding_agrees_with_the_reference_on_the_corpora", decoding_agrees_with_the_reference_on_the_corpora},
	{"the_corpora_match_the_golden_digest", the_corpora_match_the_golden_digest},
};

const dd_test_suite txt_utf_suite = {"text.utf", utf_cases, sizeof utf_cases / sizeof utf_cases[0]};

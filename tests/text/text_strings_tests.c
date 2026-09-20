// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the strings suite: the helpers against an earlier implementation's answers on the suite's corpora in
// golden/text_strings.txt; by hand, the cases of trimming, prefixes, genres, hex, tokens, links and the account a path
// carries - and what the results in the caller's storage add: the builder that writes once and counts the rest,
// DD_TOO_SMALL with the size needed and what was written cleared, and the scrub's scratch given back whether it succeeds
// or fails.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

static dd_string strings_cstr(const char* text)
{
	return dd_string_cstr(text);
}

/* The result of a call writing into storage: its status, and the text it wrote - a view of the storage - or the length
   it needs. */
typedef struct strings_result
{
	dd_status status;
	dd_string text;
	size_t len;
} strings_result;

static uint8_t strings_storage[1 << 17];

/* len is read through a pointer, after the call that wrote it: an argument beside the call could be read before it. */
static strings_result strings_result_of(const dd_status status, const size_t* len)
{
	strings_result r;
	r.status = status;
	r.len = *len;
	r.text = status == DD_OK ? dd_string_make(strings_storage, *len) : dd_string_make(NULL, 0);
	return r;
}

static dd_slice_u8 strings_out(void)
{
	return dd_slice_u8_make(strings_storage, sizeof strings_storage);
}

static bool strings_same(const dd_string a, const dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

static void strings_expect(dd_test* t, const char* expected, const strings_result r)
{
	if (DD_EXPECT_OK(t, r.status))
	{
		DD_EXPECT_STR(t, expected, r.text);
	}
}

/* ---- Trimming and prefixes ---------------------------------------------------------------------------------- */

static void trim_takes_off_white_space_and_zero_bytes(dd_test* t)
{
	DD_EXPECT_STR(t, "xxx", txt_str_trim(strings_cstr("xxx\n")));
	DD_EXPECT_STR(t, "xxx", txt_str_trim(strings_cstr("\rxxx\r")));
	DD_EXPECT_STR(t, "xxx", txt_str_trim(strings_cstr("   xxx\t\t ")));
	DD_EXPECT_STR(t, "x", txt_str_trim((dd_string)DD_STR("\0\v\fx\f\v\0")));
	DD_EXPECT_EQ_U64(t, 0, txt_str_trim(strings_cstr(" \t\r\n")).len);
}

static void a_prefix_never_matches_more_than_the_text_holds(dd_test* t)
{
	DD_EXPECT(t, !txt_str_starts(strings_cstr("caf\xC3\xA9"), strings_cstr("cafes")));
	DD_EXPECT(t, txt_str_starts(strings_cstr("caf\xC3\xA9s"), strings_cstr("cafe")));
	DD_EXPECT(t, txt_str_starts(strings_cstr("Cafes"), strings_cstr("caf")));
	DD_EXPECT(t, !txt_str_starts(strings_cstr("ab"), strings_cstr("abc")));
	DD_EXPECT(t, txt_str_ends(strings_cstr("Photo.JPG"), strings_cstr(".jpg")));
	DD_EXPECT(t, !txt_str_ends(strings_cstr("jpg"), strings_cstr(".jpg")));
}

/* Each byte predicate, on every byte, against the bytes its header names. */
static void the_byte_predicates_follow_their_rules(dd_test* t)
{
	txt_diff diff = {0, {0}};
	for (uint32_t b = 0; b < 256; ++b)
	{
		const uint8_t c = (uint8_t)b;
		const bool line = c == '\t' || c == '\r' || c == '\n';
		const bool ok = txt_str_is_separator(c) == (c == ';' || c == ',' || c == ' ' || line) &&
		                txt_str_is_artist_separator(c) == (c == ';' || c == ',' || line || c == '\\' || c == '/') &&
		                txt_str_is_genre_separator(c) == (c == ';' || line) &&
		                txt_str_is_white_space(c) == (c == ' ' || c == '\t') &&
		                txt_str_is_slash(c) == (c == '\\' || c == '/');
		if (!ok)
		{
			char what[32];
			(void)snprintf(what, sizeof what, "byte %02" PRIX32, b);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

/* ---- Splitting ---------------------------------------------------------------------------------------------- */

static void genres_split_at_semicolons_and_keep_their_marks(dd_test* t)
{
	dd_string parts[4];
	size_t count = 0;
	const dd_slice_string slice = {parts, 4};
	if (DD_EXPECT_OK(t, txt_str_split(strings_cstr("Rock; Pop ; Hip Hop"), false, txt_str_is_genre_separator, slice,
	                                  &count)) &&
	    DD_EXPECT_EQ_U64(t, 3, count))
	{
		DD_EXPECT_STR(t, "Rock", txt_str_trim(parts[0]));
		DD_EXPECT_STR(t, "Pop", txt_str_trim(parts[1]));
		DD_EXPECT_STR(t, "Hip Hop", txt_str_trim(parts[2]));
	}
	if (DD_EXPECT_OK(t, txt_str_split(strings_cstr("Action & Adventure; R&B/Soul"), false, txt_str_is_genre_separator,
	                                  slice, &count)) &&
	    DD_EXPECT_EQ_U64(t, 2, count))
	{
		DD_EXPECT_STR(t, "Action & Adventure", txt_str_trim(parts[0]));
		DD_EXPECT_STR(t, "R&B/Soul", txt_str_trim(parts[1]));
	}
	if (DD_EXPECT_OK(t, txt_str_split(strings_cstr("Jazz"), false, txt_str_is_genre_separator, slice, &count)) &&
	    DD_EXPECT_EQ_U64(t, 1, count))
	{
		DD_EXPECT_STR(t, "Jazz", parts[0]);
	}
}

static void a_split_with_too_few_parts_says_how_many(dd_test* t)
{
	dd_string parts[2] = {{NULL, 0}, {NULL, 0}};
	size_t count = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_str_split(strings_cstr("a b c"), false, NULL, (dd_slice_string){parts, 2}, &count));
	DD_EXPECT_EQ_U64(t, 3, count);
	DD_EXPECT(t, parts[0].p == NULL && parts[1].p == NULL);
	DD_EXPECT_EQ_U64(t, 3, txt_str_split_count(strings_cstr("a b c"), false, NULL));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_str_split(strings_cstr("a"), false, NULL, (dd_slice_string){NULL, 0}, &count));
	DD_EXPECT_EQ_U64(t, 1, count);
	DD_EXPECT_OK(t, txt_str_split(strings_cstr(" ; "), false, NULL, (dd_slice_string){NULL, 0}, &count));
	DD_EXPECT_EQ_U64(t, 0, count);
}

/* ---- Text built into the caller's storage ------------------------------------------------------------------- */

static void the_builder_counts_every_byte_and_writes_what_fits(dd_test* t)
{
	uint8_t storage[4];
	txt_str_out out = txt_str_out_make(dd_slice_u8_make(storage, sizeof storage));
	txt_str_out_add(&out, strings_cstr("ab"));
	DD_EXPECT(t, txt_str_out_fits(&out));
	txt_str_out_add(&out, strings_cstr("cde"));
	txt_str_out_byte(&out, 'f');
	DD_EXPECT(t, !txt_str_out_fits(&out));
	DD_EXPECT_EQ_U64(t, 6, out.len);
	DD_EXPECT_STR(t, "abcd", txt_str_out_text(&out));

	txt_str_out measure = txt_str_out_make(dd_slice_u8_make(NULL, 0));
	txt_str_join(&measure, strings_cstr("a b"), strings_cstr(", "), true);
	txt_str_join(&measure, strings_cstr(""), strings_cstr(", "), true);
	txt_str_join(&measure, strings_cstr("c"), strings_cstr(", "), true);
	DD_EXPECT_EQ_U64(t, 8, measure.len);
	DD_EXPECT_EQ_U64(t, 0, txt_str_out_text(&measure).len);

	uint8_t joined[16];
	txt_str_out o = txt_str_out_make(dd_slice_u8_make(joined, sizeof joined));
	txt_str_join(&o, strings_cstr("a b"), strings_cstr(", "), true);
	txt_str_join(&o, strings_cstr(""), strings_cstr(", "), true);
	txt_str_join(&o, strings_cstr("c"), strings_cstr(", "), true);
	DD_EXPECT_STR(t, "\"a b\", c", txt_str_out_text(&o));
}

typedef dd_status strings_call_fn(dd_slice_u8 out, size_t* len, const void* ctx);

static dd_status strings_call_combine2(const dd_slice_u8 out, size_t* len, const void* ctx)
{
	(void)ctx;
	return txt_str_combine2(strings_cstr("left"), strings_cstr("right"), strings_cstr(" / "), out, len);
}

static dd_status strings_call_replace(const dd_slice_u8 out, size_t* len, const void* ctx)
{
	(void)ctx;
	return txt_str_replace(strings_cstr("a-b-c"), strings_cstr("-"), strings_cstr("--"), out, len);
}

static dd_status strings_call_quote(const dd_slice_u8 out, size_t* len, const void* ctx)
{
	(void)ctx;
	return txt_str_quote_if_white_space(strings_cstr("a b"), out, len);
}

static dd_status strings_call_hex(const dd_slice_u8 out, size_t* len, const void* ctx)
{
	(void)ctx;
	static const uint8_t bytes[] = {0x00, 0x10, 0xAB};
	return txt_str_to_hex(dd_view_u8_make(bytes, sizeof bytes), true, true, out, len);
}

static dd_status strings_call_count(const dd_slice_u8 out, size_t* len, const void* ctx)
{
	(void)ctx;
	return txt_str_format_count(UINT64_C(1500000), false, out, len);
}

static dd_status strings_call_seconds(const dd_slice_u8 out, size_t* len, const void* ctx)
{
	(void)ctx;
	return txt_str_format_seconds(3661, out, len);
}

static dd_status strings_call_encode(const dd_slice_u8 out, size_t* len, const void* ctx)
{
	(void)ctx;
	return txt_str_url_encode(strings_cstr("a b/c"), out, len);
}

static dd_status strings_call_combine(const dd_slice_u8 out, size_t* len, const void* ctx)
{
	(void)ctx;
	static const dd_string parts[] = {DD_STR("x"), DD_STR("y z"), DD_STR(""), DD_STR("w")};
	return txt_str_combine((dd_view_string){parts, 4}, strings_cstr(";"), true, out, len);
}

typedef struct strings_bounded
{
	strings_call_fn* fn;
	const char* expected;
} strings_bounded;

/* Each call writes its whole text when it fits, and with one byte less leaves no part of it and says what it needs. */
static void a_result_too_long_for_its_storage_leaves_none_and_says_what_it_needs(dd_test* t)
{
	static const strings_bounded calls[] = {
		{strings_call_combine2, "left / right"},
		{strings_call_replace, "a--b--c"},
		{strings_call_quote, "\"a b\""},
		{strings_call_hex, "AB1000"},
		{strings_call_count, "2m"},
		{strings_call_seconds, "1:01:01"},
		{strings_call_encode, "a%20b%2Fc"},
		{strings_call_combine, "x;\"y z\";w"},
	};
	for (size_t i = 0; i < sizeof calls / sizeof calls[0]; ++i)
	{
		uint8_t out[64];
		size_t len = 0;
		const size_t n = strlen(calls[i].expected);
		if (DD_EXPECT_OK(t, calls[i].fn(dd_slice_u8_make(out, n), &len, NULL)))
		{
			DD_EXPECT_STR(t, calls[i].expected, dd_string_make(out, len));
		}
		memset(out, 0x55, sizeof out);
		len = 0;
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, calls[i].fn(dd_slice_u8_make(out, n - 1), &len, NULL));
		DD_EXPECT_EQ_U64(t, n, len);
		bool cleared = true;
		for (size_t k = 0; k + 1 < n; ++k)
		{
			cleared = cleared && out[k] == 0;
		}
		DD_EXPECT(t, cleared);
		DD_EXPECT_EQ_U64(t, 0x55, out[n - 1]);
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, calls[i].fn(dd_slice_u8_make(NULL, 0), &len, NULL));
		DD_EXPECT_EQ_U64(t, n, len);
	}
}

/* ---- Hex, tokens and counts --------------------------------------------------------------------------------- */

static strings_result strings_hex32(const uint32_t v, const bool remove)
{
	size_t len = 0;
	const dd_status s = txt_str_to_hex_u32(v, remove, strings_out(), &len);
	return strings_result_of(s, &len);
}

static void hex_text_keeps_its_interior_zeros(dd_test* t)
{
	strings_expect(t, "00000000", strings_hex32(0, false));
	strings_expect(t, "0", strings_hex32(0, true));
	strings_expect(t, "10", strings_hex32(0x10, true));
	strings_expect(t, "1001", strings_hex32(0x1001, true));
	strings_expect(t, "F0", strings_hex32(0xF0, true));
	size_t len = 0;
	strings_expect(t, "100000000",
	               strings_result_of(txt_str_to_hex_u64(UINT64_C(0x100000000), true, strings_out(), &len), &len));
	DD_EXPECT_EQ_U64(t, 0x1001, txt_str_hex_to_num(strings_hex32(0x1001, true).text));
	static const uint8_t fixed_width[] = {0x00, 0x10};
	strings_expect(t, "0010",
	               strings_result_of(txt_str_to_hex(dd_view_u8_make(fixed_width, 2), false, false, strings_out(), &len),
	                                 &len));
	uint8_t sixteen[TXT_STR_HEX_U64_MAX];
	DD_EXPECT_OK(t, txt_str_to_hex_u64(UINT64_MAX, false, dd_slice_u8_make(sixteen, sizeof sixteen), &len));
	DD_EXPECT_EQ_U64(t, 16, len);
}

static dd_status strings_bracket_token(void* ctx, const dd_string token, txt_str_out* out)
{
	(void)ctx;
	txt_str_out_byte(out, '[');
	txt_str_out_add(out, token);
	txt_str_out_byte(out, ']');
	return DD_OK;
}

static dd_status strings_drop_token(void* ctx, const dd_string token, txt_str_out* out)
{
	(void)ctx;
	(void)token;
	(void)out;
	return DD_OK;
}

static dd_status strings_word_token(void* ctx, const dd_string token, txt_str_out* out)
{
	size_t* hits = (size_t*)ctx;
	++*hits;
	if (strings_same(token, strings_cstr("who")))
	{
		txt_str_out_add(out, strings_cstr("world"));
	}
	if (strings_same(token, strings_cstr("n")))
	{
		txt_str_out_add(out, strings_cstr("42"));
	}
	return DD_OK;
}

static dd_status strings_refuse_token(void* ctx, const dd_string token, txt_str_out* out)
{
	(void)ctx;
	(void)token;
	(void)out;
	return DD_CANCELLED;
}

static void tokens_are_replaced_by_what_the_substitute_writes(dd_test* t)
{
	size_t hits = 0;
	size_t len = 0;
	strings_expect(t, "hello world, 42!",
	               strings_result_of(txt_str_replace_tokens(strings_cstr("hello {who}, {n}!"), strings_word_token,
	                                                        &hits, strings_out(), &len),
	                                 &len));
	/* The substitute runs once for each token, whether or not the result fits. */
	DD_EXPECT_EQ_U64(t, 2, hits);
	hits = 0;
	uint8_t small[4];
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_str_replace_tokens(strings_cstr("hello {who}, {n}!"), strings_word_token, &hits,
	                                        dd_slice_u8_make(small, sizeof small), &len));
	DD_EXPECT_EQ_U64(t, 16, len);
	DD_EXPECT_EQ_U64(t, 2, hits);
	DD_EXPECT(t, small[0] == 0 && small[3] == 0);
	strings_expect(t, "ac",
	               strings_result_of(txt_str_replace_tokens(strings_cstr("a{b}c"), strings_drop_token, NULL,
	                                                        strings_out(), &len),
	                                 &len));
	strings_expect(t, "x[a]y{b",
	               strings_result_of(txt_str_replace_tokens(strings_cstr("x{a}y{b"), strings_bracket_token, NULL,
	                                                        strings_out(), &len),
	                                 &len));
	len = 7;
	DD_EXPECT_STATUS(t, DD_CANCELLED,
	                 txt_str_replace_tokens(strings_cstr("a{b}"), strings_refuse_token, NULL, strings_out(), &len));
	DD_EXPECT_EQ_U64(t, 7, len);
}

/* ---- Links and the account in a path ------------------------------------------------------------------------ */

static dd_string strings_range_text(const dd_string text, const txt_str_range r)
{
	return dd_string_make(text.p + r.start, r.end - r.start);
}

static void links_are_found_in_text(dd_test* t)
{
	DD_EXPECT_STR(t, "https://www.example.com",
	              txt_str_url_extract(strings_cstr("Visit my website at https://www.example.com for more info.")));
	DD_EXPECT_STR(t, "http://anotherexample.org/article",
	              txt_str_url_extract(strings_cstr("Check out this article: http://anotherexample.org/article")));
	DD_EXPECT_EQ_U64(t, 0, txt_str_url_extract(strings_cstr("No URLs here.")).len);
	DD_EXPECT_STR(t, "http://bighugelabs.com/flickr/onblack.php?id=1397504988",
	              txt_str_url_extract(strings_cstr("Quite nice  <a href=\"http://bighugelabs.com/flickr/onblack.php?"
	                                               "id=1397504988\"> On Black</a>")));

	dd_string links[3];
	size_t count = 0;
	const dd_string repeated = strings_cstr("See https://example.com/a and https://example.com/b then "
	                                        "https://example.com/a again.");
	if (DD_EXPECT_OK(t, txt_str_url_extract_all(repeated, (dd_slice_string){links, 3}, &count)) &&
	    DD_EXPECT_EQ_U64(t, 2, count))
	{
		DD_EXPECT_STR(t, "https://example.com/a", links[0]);
		DD_EXPECT_STR(t, "https://example.com/b", links[1]);
	}
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_str_url_extract_all(repeated, (dd_slice_string){links, 2}, &count));
	DD_EXPECT_EQ_U64(t, 3, count);

	/* Many repeats keep the first of each link, in reading order. */
	static char seven[40 * 3000 + 1];
	static dd_string many[3000];
	size_t at = 0;
	for (size_t i = 0; i < 3000; ++i)
	{
		at += (size_t)snprintf(seven + at, sizeof seven - at, "http://h.test/%u ", (unsigned)((i * 5 + 3) % 7));
	}
	if (DD_EXPECT_OK(t, txt_str_url_extract_all(dd_string_make((const uint8_t*)seven, at),
	                                            (dd_slice_string){many, 3000}, &count)) &&
	    DD_EXPECT_EQ_U64(t, 7, count))
	{
		static const char order[] = "3164205";
		for (size_t i = 0; i < 7; ++i)
		{
			char want[24];
			(void)snprintf(want, sizeof want, "http://h.test/%c", order[i]);
			DD_EXPECT_STR(t, want, many[i]);
		}
		DD_EXPECT(t, many[7].p == NULL && many[2999].p == NULL);
	}
	DD_EXPECT_OK(t, txt_str_url_extract_all(strings_cstr("No URLs here."), (dd_slice_string){NULL, 0}, &count));
	DD_EXPECT_EQ_U64(t, 0, count);

	const dd_string text = strings_cstr("Trailer (https://youtu.be/x?t=1), cast at "
	                                    "https://en.wikipedia.org/wiki/Heat_(1995_film). Mail mailto:a@b.org!");
	txt_str_range ranges[3];
	if (DD_EXPECT_OK(t, txt_str_url_ranges(text, (txt_str_range_slice){ranges, 3}, &count)) &&
	    DD_EXPECT_EQ_U64(t, 3, count))
	{
		DD_EXPECT_STR(t, "https://youtu.be/x?t=1", strings_range_text(text, ranges[0]));
		DD_EXPECT_STR(t, "https://en.wikipedia.org/wiki/Heat_(1995_film)", strings_range_text(text, ranges[1]));
		DD_EXPECT_STR(t, "mailto:a@b.org", strings_range_text(text, ranges[2]));
	}
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_str_url_ranges(text, (txt_str_range_slice){ranges, 2}, &count));
	DD_EXPECT_EQ_U64(t, 3, count);
	DD_EXPECT_OK(t, txt_str_url_ranges(strings_cstr("xhttps://example.com and https:// alone"),
	                                   (txt_str_range_slice){ranges, 3}, &count));
	DD_EXPECT_EQ_U64(t, 0, count);

	static uint8_t brackets[200012];
	memcpy(brackets, "see http://a", 12);
	memset(brackets + 12, ')', sizeof brackets - 12);
	if (DD_EXPECT_OK(t, txt_str_url_ranges(dd_string_make(brackets, sizeof brackets), (txt_str_range_slice){ranges, 3},
	                                       &count)))
	{
		DD_EXPECT(t, count == 1 && ranges[0].end == 12);
	}
}

static strings_result strings_scrub(dd_test* t, const char* text)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	size_t len = 0;
	const dd_status s = txt_str_scrub_user_identity(strings_cstr(text), &scratch, strings_out(), &len);
	dd_arena_free(&scratch);
	return strings_result_of(s, &len);
}

static void the_account_is_left_out_of_text_that_leaves_the_machine(dd_test* t)
{
	strings_expect(t, "C:\\Users\\%user%\\Pictures\\a.jpg", strings_scrub(t, "C:\\Users\\zac\\Pictures\\a.jpg"));
	strings_expect(t, "/mnt/c/Users/%user%/a.jpg", strings_scrub(t, "/mnt/c/Users/zac/a.jpg"));
	strings_expect(t, "/home/%user%/.local/share/app", strings_scrub(t, "/home/zac/.local/share/app"));
	strings_expect(t, "/var/home/%user%/Pictures", strings_scrub(t, "/var/home/zac/Pictures"));
	strings_expect(t, "/home/%user%/a and /home/%user%/b", strings_scrub(t, "/home/zac/a and /home/zac/b"));
	strings_expect(t, "/home//a", strings_scrub(t, "/home//a"));
	strings_expect(t, "/opt/app/home", strings_scrub(t, "/opt/app/home"));
	/* Fullwidth Latin characters fold to ASCII "/users/" and advance past the actual UTF-8 match length. */
	strings_expect(t, "/\xEF\xBD\x95\xEF\xBD\x93\xEF\xBD\x85\xEF\xBD\x92\xEF\xBD\x93/%user%/doc",
	               strings_scrub(t, "/\xEF\xBD\x95\xEF\xBD\x93\xEF\xBD\x85\xEF\xBD\x92\xEF\xBD\x93/alice/doc"));

	/* The three patterns, interleaved: each one's next place is kept, and every hit is still found. */
	strings_expect(t, "/home/%user%/ \\Users\\%user%\\ /users/%user%/ /home/%user%/ \\users\\%user%\\",
	               strings_scrub(t, "/home/a/ \\Users\\b\\ /users/c/ /home/d/ \\users\\e\\"));
	static char many[9 * 2000 + 1];
	static char scrubbed[14 * 2000 + 1];
	for (size_t i = 0; i < 2000; ++i)
	{
		memcpy(many + 9 * i, "/home/u/ ", 9);
		memcpy(scrubbed + 14 * i, "/home/%user%/ ", 14);
	}
	strings_expect(t, scrubbed, strings_scrub(t, many));

	size_t count_len = 0;
	strings_expect(t, "18446744073710m",
	               strings_result_of(txt_str_format_count(UINT64_MAX, true, strings_out(), &count_len), &count_len));
}

static void the_scrub_gives_its_scratch_back(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	const dd_arena_mark before = dd_arena_save(&scratch);
	uint8_t small[8];
	size_t len = 0;
	const dd_string text = strings_cstr("/home/zac/a and C:\\Users\\zac\\b");
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_str_scrub_user_identity(text, &scratch, dd_slice_u8_make(small, sizeof small), &len));
	DD_EXPECT_EQ_U64(t, strlen("/home/%user%/a and C:\\Users\\%user%\\b"), len);
	dd_arena_mark after = dd_arena_save(&scratch);
	DD_EXPECT(t, after.used == before.used && after.chunks == before.chunks);
	DD_EXPECT_OK(t, txt_str_scrub_user_identity(text, &scratch, strings_out(), &len));
	after = dd_arena_save(&scratch);
	DD_EXPECT(t, after.used == before.used && after.chunks == before.chunks);
	dd_arena_free(&scratch);
}

static dd_status strings_scrub_through(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 64);
	size_t len = 0;
	const dd_status s = txt_str_scrub_user_identity(strings_cstr("/home/zac/a /Users/zac/b \\Users\\zac\\c"), &scratch,
	                                                strings_out(), &len);
	dd_arena_free(&scratch);
	return s;
}

static void the_scrub_fails_cleanly_when_its_scratch_cannot_grow(dd_test* t)
{
	dd_test_refuse_each(t, strings_scrub_through, NULL);
	dd_arena scratch;
	dd_arena_init(&scratch, dd_slice_u8_make(NULL, 0));
	scratch.failed = true;
	size_t len = 0;
	DD_EXPECT_OK(t, txt_str_scrub_user_identity(strings_cstr("/home/zac/a"), &scratch, strings_out(), &len));
	DD_EXPECT_STR(t, "/home/%user%/a", dd_string_make(strings_storage, len));
	DD_EXPECT(t, scratch.failed);
}

/* ---- The golden file ---------------------------------------------------------------------------------------- */

/* A golden list: "-" for none, else items "=<hex>" separated by commas, decoded into bytes. */
typedef struct strings_list
{
	dd_string items[64];
	size_t count;
	uint8_t bytes[8192];
	bool ok;
} strings_list;

static void strings_list_read(const dd_string field, strings_list* l)
{
	l->count = 0;
	l->ok = true;
	if (field.len == 1 && field.p[0] == '-')
	{
		return;
	}
	size_t used = 0;
	size_t at = 0;
	while (l->ok && at < field.len)
	{
		size_t end = at;
		while (end < field.len && field.p[end] != ',')
		{
			++end;
		}
		size_t len = 0;
		l->ok = end > at && field.p[at] == '=' && l->count < sizeof l->items / sizeof l->items[0] &&
		        txt_golden_hex(dd_string_make(field.p + at + 1, end - at - 1),
		                       dd_slice_u8_make(l->bytes + used, sizeof l->bytes - used), &len);
		if (l->ok)
		{
			l->items[l->count++] = dd_string_make(l->bytes + used, len);
			used += len;
		}
		at = end + 1;
	}
}

/* The next field of a record, as the bytes its hex holds: in one of four rotating buffers, so a record's fields live
   together. */
static dd_string strings_hex_field(dd_string* record, bool* ok)
{
	static uint8_t buffers[4][1 << 15];
	static size_t next;
	uint8_t* buffer = buffers[next++ % 4];
	size_t len = 0;
	if (!txt_golden_hex(txt_golden_field(record), dd_slice_u8_make(buffer, sizeof buffers[0]), &len))
	{
		*ok = false;
	}
	return dd_string_make(buffer, len);
}

static bool strings_flag(dd_string* record)
{
	return txt_golden_u64(txt_golden_field(record)) != 0;
}

static bool strings_newline_only(const uint8_t c)
{
	return c == '\n';
}

static txt_str_separator_fn strings_predicate(const uint64_t index)
{
	switch (index)
	{
	case 1: return txt_str_is_genre_separator;
	case 2: return txt_str_is_artist_separator;
	case 3: return strings_newline_only;
	default: return NULL;
	}
}

/* The months as the golden corpus translates them, September left empty. */
static txt_words strings_translated_words(void)
{
	txt_words w = *txt_words_english();
	w.month_january = strings_cstr("Janvier");
	w.month_february = strings_cstr("F\xC3\xA9vrier");
	w.month_march = strings_cstr("Mars");
	w.month_april = strings_cstr("Avril");
	w.month_may = strings_cstr("Mai");
	w.month_june = strings_cstr("Juin");
	w.month_july = strings_cstr("Juillet");
	w.month_august = strings_cstr("Ao\xC3\xBBt");
	w.month_september = strings_cstr("");
	w.month_october = strings_cstr("Octobre");
	w.month_november = strings_cstr("Novembre");
	w.month_december = strings_cstr("D\xC3\xA9"
	                                "cembre");
	w.month_short_jan = strings_cstr("janv");
	w.month_short_feb = strings_cstr("f\xC3\xA9vr");
	w.month_short_mar = strings_cstr("mars");
	w.month_short_apr = strings_cstr("avr");
	w.month_short_may = strings_cstr("mai");
	w.month_short_jun = strings_cstr("juin");
	w.month_short_jul = strings_cstr("juil");
	w.month_short_aug = strings_cstr("ao\xC3\xBBt");
	w.month_short_sep = strings_cstr("sept");
	w.month_short_oct = strings_cstr("oct");
	w.month_short_nov = strings_cstr("nov");
	w.month_short_dec = strings_cstr("d\xC3\xA9"
	                                 "c");
	return w;
}

/* Whether a call into storage wrote expected. */
static bool strings_wrote(const dd_status status, const size_t len, const dd_string expected)
{
	return status == DD_OK && strings_same(dd_string_make(strings_storage, len), expected);
}

static bool strings_check_split(dd_string* record, bool* ok)
{
	static dd_string parts[64];
	static strings_list expected;
	const dd_string text = strings_hex_field(record, ok);
	const bool detect = strings_flag(record);
	const txt_str_separator_fn pred = strings_predicate(txt_golden_u64(txt_golden_field(record)));
	const uint64_t count = txt_golden_u64(txt_golden_field(record));
	strings_list_read(txt_golden_field(record), &expected);
	size_t got = 0;
	bool same = expected.ok && txt_str_split(text, detect, pred, (dd_slice_string){parts, 64}, &got) == DD_OK &&
	            got == count && got == expected.count && txt_str_split_count(text, detect, pred) == count;
	for (size_t i = 0; same && i < got; ++i)
	{
		same = strings_same(parts[i], expected.items[i]);
	}
	return same;
}

static bool strings_check_pieces(const dd_string tag, dd_string* record, bool* ok)
{
	static strings_list pieces;
	const dd_string sep = strings_hex_field(record, ok);
	const bool quote = strings_flag(record);
	strings_list_read(txt_golden_field(record), &pieces);
	const dd_string expected = strings_hex_field(record, ok);
	if (!pieces.ok)
	{
		return false;
	}
	if (txt_golden_is(tag, "combine"))
	{
		size_t len = 0;
		const dd_status s = txt_str_combine((dd_view_string){pieces.items, pieces.count}, sep, quote, strings_out(),
		                                    &len);
		return strings_wrote(s, len, expected);
	}
	txt_str_out out = txt_str_out_make(strings_out());
	for (size_t i = 0; i < pieces.count; ++i)
	{
		txt_str_join(&out, pieces.items[i], sep, quote);
	}
	return txt_str_out_fits(&out) && strings_same(txt_str_out_text(&out), expected);
}

static bool strings_check_links(const dd_string tag, dd_string* record, bool* ok)
{
	static txt_str_range ranges[2048];
	static dd_string links[2048];
	static strings_list expected;
	const dd_string text = strings_hex_field(record, ok);
	const dd_string field = txt_golden_field(record);
	size_t count = 0;
	if (txt_golden_is(tag, "links"))
	{
		strings_list_read(field, &expected);
		bool same = expected.ok && txt_str_url_extract_all(text, (dd_slice_string){links, 2048}, &count) == DD_OK &&
		            count == expected.count;
		for (size_t i = 0; same && i < count; ++i)
		{
			same = strings_same(links[i], expected.items[i]);
		}
		return same;
	}
	if (txt_str_url_ranges(text, (txt_str_range_slice){ranges, 2048}, &count) != DD_OK)
	{
		return false;
	}
	char spelled[4096];
	size_t at = 0;
	for (size_t i = 0; i < count && at < sizeof spelled; ++i)
	{
		at += (size_t)snprintf(spelled + at, sizeof spelled - at, "%s%zu:%zu", i == 0 ? "" : ",", ranges[i].start,
		                       ranges[i].end);
	}
	const dd_string got = count == 0 ? strings_cstr("-") : dd_string_make((const uint8_t*)spelled, at);
	return at < sizeof spelled && strings_same(got, field);
}

static bool strings_check_month(const dd_string tag, dd_string* record, bool* ok)
{
	const txt_words words = strings_translated_words();
	if (txt_golden_is(tag, "month_of"))
	{
		const dd_string text = strings_hex_field(record, ok);
		return txt_month_of(&words, text) == (int32_t)txt_golden_i64(txt_golden_field(record));
	}
	const int32_t month = (int32_t)txt_golden_i64(txt_golden_field(record));
	const bool translate = strings_flag(record);
	const dd_string name = strings_hex_field(record, ok);
	const dd_string short_name = strings_hex_field(record, ok);
	return strings_same(txt_month_name(&words, month, translate), name) &&
	       strings_same(txt_month_short_name(&words, month, translate), short_name);
}

static bool strings_check_hex(const dd_string tag, dd_string* record, bool* ok)
{
	size_t len = 0;
	dd_status s = DD_OK;
	if (txt_golden_is(tag, "hexbytes"))
	{
		const dd_string bytes = strings_hex_field(record, ok);
		const bool significance = strings_flag(record);
		const bool remove = strings_flag(record);
		s = txt_str_to_hex(dd_string_bytes(bytes), significance, remove, strings_out(), &len);
	}
	else
	{
		const uint64_t value = txt_golden_u64(txt_golden_field(record));
		const bool remove = strings_flag(record);
		s = txt_golden_is(tag, "hex32") ? txt_str_to_hex_u32((uint32_t)value, remove, strings_out(), &len)
		                                : txt_str_to_hex_u64(value, remove, strings_out(), &len);
	}
	return strings_wrote(s, len, txt_golden_field(record));
}

/* One record: whether the library's answer is the golden one. */
static bool strings_check(dd_test* t, const dd_string tag, dd_string* record, bool* ok)
{
	size_t len = 0;
	if (txt_golden_is(tag, "trim"))
	{
		const dd_string text = strings_hex_field(record, ok);
		return strings_same(txt_str_trim(text), strings_hex_field(record, ok));
	}
	if (txt_golden_is(tag, "starts") || txt_golden_is(tag, "ends"))
	{
		const dd_string text = strings_hex_field(record, ok);
		const dd_string affix = strings_hex_field(record, ok);
		const bool got = txt_golden_is(tag, "starts") ? txt_str_starts(text, affix) : txt_str_ends(text, affix);
		return got == strings_flag(record);
	}
	if (txt_golden_is(tag, "num"))
	{
		const dd_string text = strings_hex_field(record, ok);
		const bool is_num = strings_flag(record);
		return txt_str_is_num(text) == is_num && txt_str_is_probably_num(text) == strings_flag(record);
	}
	if (txt_golden_is(tag, "replace"))
	{
		const dd_string text = strings_hex_field(record, ok);
		const dd_string find = strings_hex_field(record, ok);
		const dd_string replacement = strings_hex_field(record, ok);
		const dd_status s = txt_str_replace(text, find, replacement, strings_out(), &len);
		return strings_wrote(s, len, strings_hex_field(record, ok));
	}
	if (txt_golden_is(tag, "split"))
	{
		return strings_check_split(record, ok);
	}
	if (txt_golden_is(tag, "combine") || txt_golden_is(tag, "join"))
	{
		return strings_check_pieces(tag, record, ok);
	}
	if (txt_golden_is(tag, "combine2"))
	{
		const dd_string s1 = strings_hex_field(record, ok);
		const dd_string s2 = strings_hex_field(record, ok);
		const dd_string sep = strings_hex_field(record, ok);
		const dd_status s = txt_str_combine2(s1, s2, sep, strings_out(), &len);
		return strings_wrote(s, len, strings_hex_field(record, ok));
	}
	if (txt_golden_is(tag, "quote"))
	{
		const dd_string text = strings_hex_field(record, ok);
		const bool need = strings_flag(record);
		const dd_status s = txt_str_quote_if_white_space(text, strings_out(), &len);
		return txt_str_need_quotes(text) == need && strings_wrote(s, len, strings_hex_field(record, ok));
	}
	if (txt_golden_is(tag, "hex32") || txt_golden_is(tag, "hex64") || txt_golden_is(tag, "hexbytes"))
	{
		return strings_check_hex(tag, record, ok);
	}
	if (txt_golden_is(tag, "hex_to_num"))
	{
		const dd_string text = strings_hex_field(record, ok);
		return txt_str_hex_to_num(text) == txt_golden_u64(txt_golden_field(record));
	}
	if (txt_golden_is(tag, "tokens"))
	{
		const dd_string text = strings_hex_field(record, ok);
		const dd_status s = txt_str_replace_tokens(text, strings_bracket_token, NULL, strings_out(), &len);
		return strings_wrote(s, len, strings_hex_field(record, ok));
	}
	if (txt_golden_is(tag, "count"))
	{
		const uint64_t total = txt_golden_u64(txt_golden_field(record));
		const bool show_zero = strings_flag(record);
		const dd_status s = txt_str_format_count(total, show_zero, strings_out(), &len);
		const dd_string want = strings_hex_field(record, ok);
		if (total > UINT64_MAX - UINT64_C(500000) && strings_same(want, strings_cstr("0m")))
		{
			char expected_buf[32];
			const uint64_t rounded = total / UINT64_C(1000000) +
			                         (total % UINT64_C(1000000) >= UINT64_C(500000) ? 1u : 0u);
			const int n = snprintf(expected_buf, sizeof expected_buf, "%" PRIu64 "m", rounded);
			return n > 0 && strings_wrote(s, len, dd_string_make((const uint8_t*)expected_buf, (size_t)n));
		}
		return strings_wrote(s, len, want);
	}
	if (txt_golden_is(tag, "seconds"))
	{
		const int32_t seconds = (int32_t)txt_golden_i64(txt_golden_field(record));
		const dd_status s = txt_str_format_seconds(seconds, strings_out(), &len);
		return strings_wrote(s, len, strings_hex_field(record, ok));
	}
	if (txt_golden_is(tag, "pred"))
	{
		const dd_string text = strings_hex_field(record, ok);
		const bool exclude = strings_flag(record);
		const bool ascii = strings_flag(record);
		const bool empty = strings_flag(record);
		return txt_str_is_exclude(text) == exclude && txt_str_is_ascii(text) == ascii &&
		       txt_str_is_empty(text) == empty && strings_same(txt_str_unquote(text), strings_hex_field(record, ok));
	}
	if (txt_golden_is(tag, "month") || txt_golden_is(tag, "month_of"))
	{
		return strings_check_month(tag, record, ok);
	}
	if (txt_golden_is(tag, "url"))
	{
		const dd_string text = strings_hex_field(record, ok);
		return strings_same(txt_str_url_extract(text), strings_hex_field(record, ok));
	}
	if (txt_golden_is(tag, "ranges") || txt_golden_is(tag, "links"))
	{
		return strings_check_links(tag, record, ok);
	}
	if (txt_golden_is(tag, "scrub"))
	{
		const dd_string text = strings_hex_field(record, ok);
		dd_arena scratch;
		dd_arena_init_growable(&scratch, t->alloc, 0);
		const dd_status s = txt_str_scrub_user_identity(text, &scratch, strings_out(), &len);
		dd_arena_free(&scratch);
		return strings_wrote(s, len, strings_hex_field(record, ok));
	}
	if (txt_golden_is(tag, "encode"))
	{
		const dd_string text = strings_hex_field(record, ok);
		const dd_status s = txt_str_url_encode(text, strings_out(), &len);
		return strings_wrote(s, len, strings_hex_field(record, ok));
	}
	*ok = false;
	return false;
}

/* Each record of golden/text_strings.txt is one answer of an earlier implementation on the suite's corpora, but for the
   starts records of malformed text, which decodes strictly: tools/text/ref_text.py answers those, and agrees with the
   earlier answers on the well-formed ones. Every text is in hex and every list "-" or "=<hex>" items joined by commas:
     trim <text> <trimmed>                       starts|ends <text> <affix> <0|1>
     num <text> <is_num> <is_probably_num>       replace <text> <find> <replacement> <result>
     split <text> <quotes> <predicate 0-3> <count> <parts>
     combine|join <sep> <quote> <pieces> <result>   combine2 <s1> <s2> <sep> <result>
     quote <text> <need_quotes> <result>         hex32|hex64 <value> <remove> <digits>
     hexbytes <bytes> <significance> <remove> <digits>   hex_to_num <text> <value>
     tokens <text> <each token in brackets>      count <total> <show_zero> <text>   seconds <value> <text>
     pred <text> <is_exclude> <is_ascii> <is_empty> <unquoted>
     month <month> <translate> <name> <short name>   month_of <text> <month>
     url <text> <first link>   ranges <text> <start:end,... or ->   links <text> <links>
     scrub <text> <scrubbed>   encode <text> <encoded> */
static void the_corpora_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_strings.txt", &g))
	{
		return;
	}
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string line = record;
		const dd_string tag = txt_golden_field(&record);
		bool ok = true;
		const bool same = strings_check(t, tag, &record, &ok);
		if (!ok || !same)
		{
			char what[300];
			(void)snprintf(what, sizeof what, "%s: %.*s", ok ? "differs" : "malformed",
			               (int)(line.len < 240 ? line.len : 240), (const char*)line.p);
			txt_diff_note(&diff, what);
		}
	}
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

static const dd_test_case strings_cases[] = {
	{"trim_takes_off_white_space_and_zero_bytes", trim_takes_off_white_space_and_zero_bytes},
	{"a_prefix_never_matches_more_than_the_text_holds", a_prefix_never_matches_more_than_the_text_holds},
	{"the_byte_predicates_follow_their_rules", the_byte_predicates_follow_their_rules},
	{"genres_split_at_semicolons_and_keep_their_marks", genres_split_at_semicolons_and_keep_their_marks},
	{"a_split_with_too_few_parts_says_how_many", a_split_with_too_few_parts_says_how_many},
	{"the_builder_counts_every_byte_and_writes_what_fits", the_builder_counts_every_byte_and_writes_what_fits},
	{"a_result_too_long_for_its_storage_leaves_none_and_says_what_it_needs",
     a_result_too_long_for_its_storage_leaves_none_and_says_what_it_needs},
	{"hex_text_keeps_its_interior_zeros", hex_text_keeps_its_interior_zeros},
	{"tokens_are_replaced_by_what_the_substitute_writes", tokens_are_replaced_by_what_the_substitute_writes},
	{"links_are_found_in_text", links_are_found_in_text},
	{"the_account_is_left_out_of_text_that_leaves_the_machine",
     the_account_is_left_out_of_text_that_leaves_the_machine},
	{"the_scrub_gives_its_scratch_back", the_scrub_gives_its_scratch_back},
	{"the_scrub_fails_cleanly_when_its_scratch_cannot_grow", the_scrub_fails_cleanly_when_its_scratch_cannot_grow},
	{"the_corpora_match_the_golden_file", the_corpora_match_the_golden_file},
};

const dd_test_suite txt_strings_suite = {"text.strings", strings_cases, sizeof strings_cases / sizeof strings_cases[0]};

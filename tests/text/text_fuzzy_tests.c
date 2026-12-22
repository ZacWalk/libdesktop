// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the fuzzy suite: matching in order, the rewards and the tiers, queries prepared into the caller's storage,
// positions and spans into the caller's slices and what a short one gets, the scratch left as it was, and the corpora
// of queries, labels, descriptions and texts against golden/text_fuzzy.digest, down to every score, position and span.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

/* A query prepared in storage the test holds. */
typedef struct fz_query
{
	uint64_t storage[512];
	txt_fuzzy_query q;
} fz_query;

static bool fz_prepare(dd_test* t, const dd_string text, fz_query* q)
{
	return DD_EXPECT(t, txt_fuzzy_query_size(text) <= sizeof q->storage) &&
	       DD_EXPECT_OK(t, txt_fuzzy_prepare(text, dd_slice_of(q->storage, sizeof q->storage), &q->q));
}

/* Text a check compares, NUL-terminated. */
typedef struct fz_text
{
	char p[256];
} fz_text;

/* The score of text against the first term of query, with its positions as text when out is not null. */
static int32_t fz_score(dd_test* t, const char* text, const char* query, fz_text* out)
{
	fz_query q;
	if (!fz_prepare(t, dd_string_cstr(query), &q) || q.q.terms.len == 0)
	{
		return 0;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	uint32_t positions[64];
	size_t count = 0;
	int32_t score = 0;
	const dd_string s = dd_string_cstr(text);
	const dd_status st = txt_fuzzy_score(s, &q.q.terms.p[0], &scratch, &score,
	                                     out != NULL ? (dd_slice_u32){positions, 64} : (dd_slice_u32){NULL, 0}, &count);
	dd_arena_free(&scratch);
	if (!DD_EXPECT_OK(t, st))
	{
		return 0;
	}
	if (out != NULL)
	{
		size_t at = 0;
		out->p[0] = '\0';
		for (size_t i = 0; i < count && at + 12 < sizeof out->p; ++i)
		{
			at += (size_t)snprintf(out->p + at, sizeof out->p - at, "%" PRIu32 " ", positions[i]);
		}
	}
	return score;
}

/* An item's score, and its spans as "[offset,length]" text when they are asked for. */
typedef struct fz_item
{
	int32_t score;
	fz_text label;
	fz_text description;
} fz_item;

/* The first count spans as text. */
static void fz_spans_text(const txt_fuzzy_span_slice spans, const size_t count, fz_text* out)
{
	size_t at = 0;
	out->p[0] = '\0';
	for (size_t i = 0; i < count && i < spans.len && at + 24 < sizeof out->p; ++i)
	{
		at += (size_t)snprintf(out->p + at, sizeof out->p - at, "[%" PRIu32 ",%" PRIu32 "]", spans.p[i].offset,
		                       spans.p[i].length);
	}
}

static fz_item fz_score_item(dd_test* t, const txt_fuzzy_query* q, const char* label, const char* description,
                             const bool with_spans)
{
	fz_item item;
	memset(&item, 0, sizeof item);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	txt_fuzzy_span label_spans[32];
	txt_fuzzy_span description_spans[32];
	txt_fuzzy_item_spans spans = {{label_spans, 32}, {description_spans, 32}, 0, 0};
	if (DD_EXPECT_OK(t, txt_fuzzy_score_item(q, dd_string_cstr(label), dd_string_cstr(description), '/', &scratch,
	                                         &item.score, with_spans ? &spans : NULL)) &&
	    with_spans)
	{
		fz_spans_text(spans.label, spans.label_count, &item.label);
		fz_spans_text(spans.description, spans.description_count, &item.description);
	}
	dd_arena_free(&scratch);
	return item;
}

static int32_t fz_item_score(dd_test* t, const char* query, const char* label, const char* description)
{
	fz_query q;
	if (!fz_prepare(t, dd_string_cstr(query), &q))
	{
		return 0;
	}
	return fz_score_item(t, &q.q, label, description, false).score;
}

static void the_characters_of_a_term_are_found_in_order(dd_test* t)
{
	fz_text positions;
	DD_EXPECT(t, fz_score(t, "app.cpp", "ac", NULL) > 0);
	DD_EXPECT_EQ_I64(t, 0, fz_score(t, "app.cpp", "ca", NULL));
	DD_EXPECT_EQ_I64(t, 0, fz_score(t, "app.cpp", "apps", NULL));
	(void)fz_score(t, "app.cpp", "ac", &positions);
	DD_EXPECT_STR(t, "0 4 ", dd_string_cstr(positions.p));
}

static void word_starts_humps_and_runs_are_rewarded(dd_test* t)
{
	fz_text positions;
	(void)fz_score(t, "NullPointerException", "npe", &positions);
	DD_EXPECT_STR(t, "0 4 11 ", dd_string_cstr(positions.p));
	DD_EXPECT(t, fz_score(t, "abc.cpp", "abc", NULL) > fz_score(t, "a_b_c.cpp", "abc", NULL));
	DD_EXPECT(t, fz_score(t, "app_commands.h", "ac", NULL) > fz_score(t, "abacus.h", "ac", NULL));
	DD_EXPECT(t, fz_score(t, "Foo", "F", NULL) > fz_score(t, "foo", "F", NULL));
	DD_EXPECT(t, fz_score(t, "src\\app.cpp", "src/app", NULL) > 0);
}

static void names_rank_over_their_folders(dd_test* t)
{
	const int32_t prefix = fz_item_score(t, "app", "app.cpp", "src");
	const int32_t inside = fz_item_score(t, "app", "myapp.cpp", "src");
	const int32_t folder = fz_item_score(t, "app", "index.h", "app");
	DD_EXPECT(t, prefix >= TXT_FUZZY_LABEL_PREFIX_SCORE);
	DD_EXPECT(t, inside >= TXT_FUZZY_LABEL_SCORE && inside < TXT_FUZZY_LABEL_PREFIX_SCORE);
	DD_EXPECT(t, folder > 0 && folder < TXT_FUZZY_LABEL_SCORE);
	DD_EXPECT(t, fz_item_score(t, "window", "window.ts", "") > fz_item_score(t, "window", "windowActions.ts", ""));
}

static void every_term_of_a_query_must_match(dd_test* t)
{
	fz_query q;
	if (!fz_prepare(t, dd_string_cstr("libdesktop readme"), &q))
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 2, q.q.terms.len);
	const fz_item hit = fz_score_item(t, &q.q, "README.md", "libdesktop", true);
	DD_EXPECT(t, hit.score > 0);
	DD_EXPECT_STR(t, "[0,6]", dd_string_cstr(hit.label.p));
	DD_EXPECT_STR(t, "[0,10]", dd_string_cstr(hit.description.p));
	DD_EXPECT_EQ_I64(t, 0, fz_score_item(t, &q.q, "README.md", "tools", false).score);

	fz_query across;
	if (fz_prepare(t, dd_string_cstr("ui/app"), &across))
	{
		const fz_item found = fz_score_item(t, &across.q, "app_bars.h", "include/libdesktop/ui", true);
		DD_EXPECT(t, found.score > 0);
		DD_EXPECT_STR(t, "[0,3]", dd_string_cstr(found.label.p));
	}
}

/* "Ärger" and "привет": a capital beyond ASCII folds to its small letter, and a match covers all of a character's
   bytes. */
static void case_folds_beyond_ascii(dd_test* t)
{
	const char* anger = "\xC3\x84rger.txt";
	const char* hello = "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82.md";
	fz_text positions;
	DD_EXPECT(t, fz_score(t, anger, "\xC3\xA4r", NULL) > 0);
	(void)fz_score(t, anger, "\xC3\xA4r", &positions);
	DD_EXPECT_STR(t, "0 1 2 ", dd_string_cstr(positions.p));
	DD_EXPECT(t, fz_score(t, hello, "\xD0\xBF\xD1\x80", NULL) > 0);
	DD_EXPECT(t, fz_score(t, anger, "\xC3\x84r", NULL) > fz_score(t, anger, "\xC3\xA4r", NULL));

	fz_query q;
	if (fz_prepare(t, dd_string_cstr("\xD0\xBF\xD1\x80\xD0\xB8"), &q))
	{
		const fz_item found = fz_score_item(t, &q.q, hello, "notes", true);
		DD_EXPECT(t, found.score >= TXT_FUZZY_LABEL_PREFIX_SCORE);
		DD_EXPECT_STR(t, "[0,6]", dd_string_cstr(found.label.p));
	}
	DD_EXPECT(t, txt_fuzzy_starts_with_folded(dd_string_cstr(anger), dd_string_cstr("\xC3\xA4RG")));
	DD_EXPECT(t, !txt_fuzzy_starts_with_folded(dd_string_cstr(anger), dd_string_cstr("\xC3\xA4rgs")));
}

/* Each byte that starts no well-formed sequence is U+FFFD: malformed text scores as the text with U+FFFD written in its
   place, and matches the same characters, at the bad byte's one position rather than U+FFFD's three. */
static void malformed_text_scores_as_its_replacement_characters(dd_test* t)
{
	static const char* const cases[][4] = {
		{"bad\xFF", "bad\xEF\xBF\xBD", "bad", "0 1 2 "},
		{"trunc\xC3", "trunc\xEF\xBF\xBD", "tc", "0 4 "},
		{"aa\xFF"
	     "aa",
	     "aa\xEF\xBF\xBD"
	     "aa",
	     "aaa", "0 1 4 "},
		{"\xC0\x80", "\xEF\xBF\xBD\xEF\xBF\xBD", "\xFF\xFF", "0 1 "},
		{"\xED\xA0\x80", "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD", "\xC3", "0 "},
		{"ac\xC3", "ac\xEF\xBF\xBD", "ac\xC3", "0 1 2 "},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		fz_text bad;
		const int32_t score = fz_score(t, cases[i][0], cases[i][2], &bad);
		DD_EXPECT(t, score > 0);
		DD_EXPECT_EQ_I64(t, fz_score(t, cases[i][1], cases[i][2], NULL), score);
		DD_EXPECT_STR(t, cases[i][3], dd_string_cstr(bad.p));
	}
	DD_EXPECT_EQ_I64(t, 0, fz_score(t, "bad\xFF", "bad?", NULL));
}

static void a_query_splits_at_spaces_and_tabs_into_its_storage(dd_test* t)
{
	fz_query q;
	if (!fz_prepare(t, dd_string_cstr("  a\tbc  "), &q))
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 2, q.q.terms.len);
	DD_EXPECT_STR(t, "a", q.q.terms.p[0].text);
	DD_EXPECT_STR(t, "bc", q.q.terms.p[1].text);
	DD_EXPECT_STR(t, "  a\tbc  ", q.q.text);
	DD_EXPECT(t, q.q.terms.p[0].ascii && q.q.terms.p[1].ascii);
	DD_EXPECT_EQ_U64(t, 2, q.q.terms.p[1].chars.len);
	DD_EXPECT_EQ_U64(t, 'c', q.q.terms.p[1].lower.p[1]);
	/* The query refers only to its storage. */
	DD_EXPECT(t, (const void*)q.q.text.p >= (const void*)q.storage &&
	                 (const void*)q.q.text.p < (const void*)(q.storage + 512));

	/* The other queries take one storage in turn, which keeps the frame small. */
	fz_query other;
	if (fz_prepare(t, dd_string_cstr("\xC3\x89"), &other))
	{
		DD_EXPECT(t, !other.q.terms.p[0].ascii);
		DD_EXPECT_EQ_U64(t, 0xC9, other.q.terms.p[0].chars.p[0]);
		DD_EXPECT_EQ_U64(t, 0xE9, other.q.terms.p[0].lower.p[0]);
	}
	if (fz_prepare(t, dd_string_cstr("\xFF"), &other))
	{
		/* A stray byte decodes as U+FFFD, which is not ASCII. */
		DD_EXPECT(t, !other.q.terms.p[0].ascii);
		DD_EXPECT_EQ_U64(t, 0xFFFD, other.q.terms.p[0].chars.p[0]);
	}
	if (fz_prepare(t, dd_string_cstr("  \t "), &other))
	{
		DD_EXPECT_EQ_U64(t, 0, other.q.terms.len);
	}
}

static void a_query_refuses_storage_too_small_or_unaligned(dd_test* t)
{
	uint64_t storage[64];
	txt_fuzzy_query q = {{NULL, 0}, {NULL, 0}};
	const dd_string text = DD_STR("alpha beta");
	const size_t size = txt_fuzzy_query_size(text);
	DD_EXPECT(t, size > 0 && size <= sizeof storage);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_fuzzy_prepare(text, dd_slice_of(storage, size - 1), &q));
	DD_EXPECT(t, q.terms.p == NULL);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 txt_fuzzy_prepare(text, dd_slice_u8_make((uint8_t*)storage + 1, sizeof storage - 1), &q));
	DD_EXPECT_OK(t, txt_fuzzy_prepare(text, dd_slice_of(storage, size), &q));
	DD_EXPECT_EQ_U64(t, 2, q.terms.len);
	DD_EXPECT_OK(t, txt_fuzzy_prepare(dd_string_make(NULL, 0), dd_slice_u8_make(NULL, 0), &q));
	DD_EXPECT_EQ_U64(t, 0, q.terms.len);
}

static void short_position_and_span_slices_are_refused_with_the_room_needed(dd_test* t)
{
	fz_query q;
	if (!fz_prepare(t, dd_string_cstr("libdesktop readme"), &q))
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	uint32_t positions[2] = {77, 77};
	size_t count = 0;
	int32_t score = -5;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_fuzzy_score(dd_string_cstr("README.md"), &q.q.terms.p[1], &scratch, &score,
	                                 (dd_slice_u32){positions, 2}, &count));
	DD_EXPECT_EQ_U64(t, 6, count);
	DD_EXPECT_EQ_I64(t, -5, score);
	DD_EXPECT_EQ_U64(t, 77, positions[0]);

	txt_fuzzy_span one[1] = {{55, 66}};
	txt_fuzzy_item_spans spans = {{one, 1}, {NULL, 0}, 0, 0};
	const dd_status refused = txt_fuzzy_score_item(&q.q, dd_string_cstr("README.md"), dd_string_cstr("libdesktop"), '/',
	                                               &scratch, &score, &spans);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, refused);
	DD_EXPECT_EQ_U64(t, 1, spans.label_count);
	DD_EXPECT_EQ_U64(t, 1, spans.description_count);
	DD_EXPECT_EQ_I64(t, -5, score);
	DD_EXPECT_EQ_U64(t, 55, one[0].offset);
	dd_arena_free(&scratch);
}

static void fz_expect_spans(dd_test* t, const dd_view_u32 positions, const char* expected)
{
	txt_fuzzy_span spans[16];
	size_t n = 0;
	fz_text text;
	if (DD_EXPECT_OK(t, txt_fuzzy_to_spans(positions, (txt_fuzzy_span_slice){spans, 16}, &n)))
	{
		fz_spans_text((txt_fuzzy_span_slice){spans, 16}, n, &text);
		DD_EXPECT_STR(t, expected, dd_string_cstr(text.p));
	}
}

static void positions_merge_into_spans(dd_test* t)
{
	static const uint32_t p0[] = {0};
	static const uint32_t p1[] = {0, 1, 2};
	static const uint32_t p2[] = {0, 2, 4};
	static const uint32_t p3[] = {1, 2, 3, 5, 6};
	static const uint32_t p4[] = {3, 3, 3};
	static const uint32_t p5[] = {5, 4, 3};
	static const uint32_t p6[] = {0, 1, 1, 2};
	static const uint32_t p7[] = {2, 1, 0};
	static const uint32_t p8[] = {0, 1, 3, 4, 5, 9, 10, 11, 12, 20};
	static const uint32_t p9[] = {UINT32_MAX - 1, UINT32_MAX};
	static const uint32_t p10[] = {UINT32_MAX, 0, 1};
	static const uint32_t p11[] = {7, 8, 9, 10, 11, 11, 12};
	static const uint32_t p12[] = {4, 5, 6, 2, 3, 4};
	fz_expect_spans(t, (dd_view_u32){NULL, 0}, "");
	fz_expect_spans(t, (dd_view_u32){p0, 1}, "[0,1]");
	fz_expect_spans(t, (dd_view_u32){p1, 3}, "[0,3]");
	fz_expect_spans(t, (dd_view_u32){p2, 3}, "[0,1][2,1][4,1]");
	fz_expect_spans(t, (dd_view_u32){p3, 5}, "[1,3][5,2]");
	fz_expect_spans(t, (dd_view_u32){p4, 3}, "[3,1]");
	fz_expect_spans(t, (dd_view_u32){p5, 3}, "[5,1]");
	fz_expect_spans(t, (dd_view_u32){p6, 4}, "[0,3]");
	fz_expect_spans(t, (dd_view_u32){p7, 3}, "[2,1]");
	fz_expect_spans(t, (dd_view_u32){p8, 10}, "[0,2][3,3][9,4][20,1]");
	fz_expect_spans(t, (dd_view_u32){p9, 2}, "[4294967294,2]");
	/* A span's end is counted in 32 bits, so one that ends at the top wraps to 0 and runs on. */
	fz_expect_spans(t, (dd_view_u32){p10, 3}, "[4294967295,3]");
	fz_expect_spans(t, (dd_view_u32){p11, 7}, "[7,6]");
	fz_expect_spans(t, (dd_view_u32){p12, 6}, "[4,3]");

	txt_fuzzy_span few[2];
	size_t n = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_fuzzy_to_spans((dd_view_u32){p8, 10}, (txt_fuzzy_span_slice){few, 2}, &n));
	DD_EXPECT_EQ_U64(t, 4, n);
}

static void scoring_leaves_the_scratch_as_it_found_it(dd_test* t)
{
	fz_query q;
	if (!fz_prepare(t, dd_string_cstr("ac"), &q))
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT(t, dd_arena_alloc(&scratch, 100, 1) != NULL);
	const size_t used = scratch.used;
	const uint8_t* base = scratch.base;
	const dd_arena_chunk* chunks = scratch.chunks;
	static const char* const texts[] = {"app.cpp", "NullPointerException", "a\xC3", ""};
	for (size_t i = 0; i < 4; ++i)
	{
		int32_t value = 0;
		int32_t no_pos_value = 0;
		uint32_t positions[32];
		size_t count = 0;
		DD_EXPECT_OK(t, txt_fuzzy_score(dd_string_cstr(texts[i]), &q.q.terms.p[0], &scratch, &value,
		                                (dd_slice_u32){positions, 32}, &count));
		DD_EXPECT_OK(t, txt_fuzzy_score(dd_string_cstr(texts[i]), &q.q.terms.p[0], &scratch, &no_pos_value,
		                                (dd_slice_u32){NULL, 0}, NULL));
		DD_EXPECT_EQ_I64(t, value, no_pos_value);
		txt_fuzzy_span label[32];
		txt_fuzzy_span description[32];
		txt_fuzzy_item_spans spans = {{label, 32}, {description, 32}, 0, 0};
		DD_EXPECT_OK(t, txt_fuzzy_score_item(&q.q, dd_string_cstr(texts[i]), dd_string_cstr("src"), '/', &scratch,
		                                     &value, &spans));
		DD_EXPECT_OK(t, txt_fuzzy_score_item(&q.q, dd_string_cstr(texts[i]), dd_string_cstr("src"), '/', &scratch,
		                                     &no_pos_value, NULL));
		DD_EXPECT_EQ_I64(t, value, no_pos_value);
		DD_EXPECT(t, scratch.used == used && scratch.base == base && scratch.chunks == chunks && !scratch.failed);
	}
	dd_arena_free(&scratch);
}

static void a_scratch_too_small_is_refused_and_kept_as_the_caller_left_it(dd_test* t)
{
	fz_query q;
	if (!fz_prepare(t, dd_string_cstr("ap"), &q))
	{
		return;
	}
	uint8_t block[8];
	dd_arena tiny;
	dd_arena_init(&tiny, dd_slice_u8_make(block, sizeof block));
	int32_t value = -5;
	DD_EXPECT_STATUS(t, DD_NO_MEMORY,
	                 txt_fuzzy_score(dd_string_cstr("app.cpp"), &q.q.terms.p[0], &tiny, &value, (dd_slice_u32){NULL, 0},
	                                 NULL));
	DD_EXPECT_EQ_I64(t, -5, value);
	DD_EXPECT(t, !tiny.failed);
	DD_EXPECT_EQ_U64(t, 0, tiny.used);
	tiny.failed = true;
	DD_EXPECT_STATUS(t, DD_NO_MEMORY,
	                 txt_fuzzy_score(dd_string_cstr("app.cpp"), &q.q.terms.p[0], &tiny, &value, (dd_slice_u32){NULL, 0},
	                                 NULL));
	DD_EXPECT(t, tiny.failed);
}

/* A scratch that grows from the allocator gives back every chunk it took, whichever allocation is refused. */
static dd_status fz_score_from(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const txt_fuzzy_query* q = (const txt_fuzzy_query*)ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 256);
	int32_t score = 0;
	txt_fuzzy_span label[32];
	txt_fuzzy_span description[32];
	txt_fuzzy_item_spans spans = {{label, 32}, {description, 32}, 0, 0};
	const dd_status st = txt_fuzzy_score_item(q, dd_string_cstr("NullPointerException.java"),
	                                          dd_string_cstr("src/main/java"), '/', &scratch, &score, &spans);
	(void)t;
	dd_arena_free(&scratch);
	return st;
}

static void scoring_fails_cleanly_whichever_scratch_chunk_is_refused(dd_test* t)
{
	fz_query q;
	if (fz_prepare(t, dd_string_cstr("npe java"), &q))
	{
		dd_test_refuse_each(t, fz_score_from, &q.q);
	}
}

/* ---- The golden digest ------------------------------------------------------------------------------------------ */

/* The golden corpora, less the four entries holding U+0130 or U+01C5, which a host kept unchanged in lowering and so
   answered on differently: the queries "\xC4\xB0" and "\xC7\x85", and the texts "\xC7\x85ungla" and "\xC4\xB0stanbul";
   and less the malformed ones, which decode strictly and are checked by hand in
   malformed_text_scores_as_its_replacement_characters: the queries "ac\xC3", "\xC3" and "\xFF", and the texts "bad\xFF",
   "trunc\xC3", "\xED\xA0\x80", "\xC0\x80", "aa\xFFaa" and "ac\xC3". The long entries are made at run time. */
static const dd_string fz_golden_queries[] = {
	DD_STR("ac"),
	DD_STR("ca"),
	DD_STR("app"),
	DD_STR("apps"),
	DD_STR("npe"),
	DD_STR("abc"),
	DD_STR("a"),
	DD_STR("A"),
	DD_STR("Foo"),
	DD_STR("foo"),
	DD_STR("src/app"),
	DD_STR("src\\app"),
	DD_STR("ui/app"),
	DD_STR("libdesktop readme"),
	DD_STR("readme"),
	DD_STR("  "),
	DD_STR(""),
	DD_STR("\t"),
	DD_STR(" app  "),
	DD_STR("aa"),
	DD_STR("aaa"),
	DD_STR("a a"),
	DD_STR("window"),
	DD_STR("win"),
	DD_STR("wa"),
	DD_STR("\xC3\x84rger"),
	DD_STR("\xC3\xA4r"),
	DD_STR("\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82"),
	DD_STR("\xD0\xBF\xD1\x80"),
	DD_STR("\xC3\x9F"),
	DD_STR("ss"),
	DD_STR("i"),
	DD_STR("x y z"),
	DD_STR("a\tb"),
	DD_STR("http"),
	DD_STR("HTTP"),
	DD_STR("npe pointer"),
	DD_STR("ca ap"),
	DD_STR("ui app ui"),
	DD_STR("\\"),
	DD_STR("/"),
	DD_STR("file10"),
};

static const dd_string fz_golden_texts[] = {
	DD_STR("app.cpp"),
	DD_STR("myapp.cpp"),
	DD_STR("index.h"),
	DD_STR("NullPointerException"),
	DD_STR("README.md"),
	DD_STR("libdesktop"),
	DD_STR("tools"),
	DD_STR("app_bars.h"),
	DD_STR("include/libdesktop/ui"),
	DD_STR("window.ts"),
	DD_STR("windowActions.ts"),
	DD_STR("abacus.h"),
	DD_STR("app_commands.h"),
	DD_STR("abc.cpp"),
	DD_STR("a_b_c.cpp"),
	DD_STR("Foo"),
	DD_STR("foo"),
	DD_STR("src\\app.cpp"),
	DD_STR("src/app.cpp"),
	DD_STR("C:\\Users\\zac\\repo\\config.json"),
	DD_STR("file9"),
	DD_STR("file10"),
	DD_STR("x"),
	DD_STR(""),
	DD_STR("t\xC3\xABst"),
	DD_STR("aaaaaa"),
	DD_STR("a a a"),
	DD_STR("NPE"),
	DD_STR("HTTPServer"),
	DD_STR("net/HTTP"),
	DD_STR("\xF0\x9F\x98\x80.txt"),
	DD_STR("\xC3\x84rger.txt"),
	DD_STR("\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82.md"),
	DD_STR("\xC3\x84RGER"),
	DD_STR("\xC5\xBF-long"),
	DD_STR("\xC4\xB1"),
	DD_STR("a\tb"),
	DD_STR("/"),
	DD_STR("\\"),
	DD_STR("//"),
	DD_STR("a/b\\c"),
	DD_STR("\xC3\x9F"),
	DD_STR("ss"),
	DD_STR("\xC3\xA9"),
};

/* The descriptions the items are scored with: none, a folder, a path and non-ASCII text. */
static const dd_string fz_golden_descriptions[] = {DD_STR(""), DD_STR("src"), DD_STR("include/libdesktop/ui"),
                                                   DD_STR("\xC3\x84rger")};

/* Each corpus whole: the entries above, then the long ones, as the generator the goldens were made with lists them. */
typedef struct fz_corpora
{
	dd_string queries[sizeof fz_golden_queries / sizeof fz_golden_queries[0] + 2];
	dd_string texts[sizeof fz_golden_texts / sizeof fz_golden_texts[0] + 3];
	char a70[70];
	char a40_a30[71];
	char a200_b[201];
	char x1500_app[1503];
	char a900_b200[1100];
} fz_corpora;

static void fz_corpora_make(fz_corpora* c)
{
	const size_t queries = sizeof fz_golden_queries / sizeof fz_golden_queries[0];
	const size_t texts = sizeof fz_golden_texts / sizeof fz_golden_texts[0];
	memset(c->a70, 'a', sizeof c->a70);
	memset(c->a40_a30, 'a', sizeof c->a40_a30);
	c->a40_a30[40] = ' ';
	memset(c->a200_b, 'a', 200);
	c->a200_b[200] = 'b';
	memset(c->x1500_app, 'x', 1500);
	memcpy(c->x1500_app + 1500, "app", 3);
	memset(c->a900_b200, 'a', 900);
	memset(c->a900_b200 + 900, 'b', 200);
	memcpy(c->queries, fz_golden_queries, sizeof fz_golden_queries);
	c->queries[queries] = dd_string_make((const uint8_t*)c->a70, sizeof c->a70);
	c->queries[queries + 1] = dd_string_make((const uint8_t*)c->a40_a30, sizeof c->a40_a30);
	memcpy(c->texts, fz_golden_texts, sizeof fz_golden_texts);
	c->texts[texts] = dd_string_make((const uint8_t*)c->a200_b, sizeof c->a200_b);
	c->texts[texts + 1] = dd_string_make((const uint8_t*)c->x1500_app, sizeof c->x1500_app);
	c->texts[texts + 2] = dd_string_make((const uint8_t*)c->a900_b200, sizeof c->a900_b200);
}

/* Code points as eight lowercase hex digits each, run together. */
static void fz_line_code_points(txt_line* line, const dd_view_u32 cps)
{
	static char text[4096];
	size_t at = 0;
	text[0] = '\0';
	for (size_t i = 0; i < cps.len && at + 9 < sizeof text; ++i)
	{
		at += (size_t)snprintf(text + at, sizeof text - at, "%08" PRIx32, cps.p[i]);
	}
	txt_line_word(line, at != 0 ? text : "-");
}

/* Positions as decimal numbers joined by commas, or "-" for none. */
static void fz_line_positions(txt_line* line, const uint32_t* positions, const size_t count)
{
	static char text[8192];
	size_t at = 0;
	text[0] = '\0';
	for (size_t i = 0; i < count && at + 12 < sizeof text; ++i)
	{
		at += (size_t)snprintf(text + at, sizeof text - at, i == 0 ? "%" PRIu32 : ",%" PRIu32, positions[i]);
	}
	txt_line_word(line, at != 0 ? text : "-");
}

/* Spans as offset:length joined by commas, or "-" for none. */
static void fz_line_spans(txt_line* line, const txt_fuzzy_span_slice spans, const size_t count)
{
	static char text[4096];
	size_t at = 0;
	text[0] = '\0';
	for (size_t i = 0; i < count && i < spans.len && at + 24 < sizeof text; ++i)
	{
		at += (size_t)snprintf(text + at, sizeof text - at, i == 0 ? "%" PRIu32 ":%" PRIu32 : ",%" PRIu32 ":%" PRIu32,
		                       spans.p[i].offset, spans.p[i].length);
	}
	txt_line_word(line, at != 0 ? text : "-");
}

/* The golden file's records, section by section, text in hex:
     query <query> <terms>, then term <query> <index> <typed> <ascii 0|1> <characters> <folded>   each query prepared
     score <term> <text> <score> <positions>   every term of every query against every text
     item <query> <label> <description> <separator, hex> <score> <label spans> <description spans>   every query against
       every label in each description, with '/' and '\' as the separator
     prefix <text> <prefix> <0|1>   every text against every query and text, folded */
static void fz_generate(txt_digest* d)
{
	static txt_line line;
	static fz_corpora c;
	static fz_query q;
	static uint32_t positions[2048];
	dd_test* t = txt_digest_test(d);
	const size_t queries = sizeof c.queries / sizeof c.queries[0];
	const size_t texts = sizeof c.texts / sizeof c.texts[0];
	const size_t descriptions = sizeof fz_golden_descriptions / sizeof fz_golden_descriptions[0];
	fz_corpora_make(&c);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);

	txt_digest_section(d, "query");
	for (size_t i = 0; i < queries; ++i)
	{
		const dd_string query = c.queries[i];
		if (!fz_prepare(t, query, &q))
		{
			continue;
		}
		txt_line_start(&line, "query");
		txt_line_hex(&line, dd_string_bytes(query));
		txt_line_u64(&line, q.q.terms.len);
		txt_digest_record(d, &line);
		for (size_t k = 0; k < q.q.terms.len; ++k)
		{
			const txt_fuzzy_term* term = &q.q.terms.p[k];
			txt_line_start(&line, "term");
			txt_line_hex(&line, dd_string_bytes(query));
			txt_line_u64(&line, k);
			txt_line_hex(&line, dd_string_bytes(term->text));
			txt_line_u64(&line, term->ascii ? 1 : 0);
			fz_line_code_points(&line, term->chars);
			fz_line_code_points(&line, term->lower);
			txt_digest_record(d, &line);
		}
	}

	txt_digest_section(d, "score");
	for (size_t i = 0; i < queries; ++i)
	{
		if (!fz_prepare(t, c.queries[i], &q))
		{
			continue;
		}
		for (size_t k = 0; k < q.q.terms.len; ++k)
		{
			const txt_fuzzy_term* term = &q.q.terms.p[k];
			for (size_t j = 0; j < texts; ++j)
			{
				int32_t score = 0;
				size_t count = 0;
				const dd_status st = txt_fuzzy_score(c.texts[j], term, &scratch, &score,
				                                     (dd_slice_u32){positions, sizeof positions / sizeof positions[0]},
				                                     &count);
				if (st != DD_OK)
				{
					txt_digest_note(d, "a term that would not score");
				}
				txt_line_start(&line, "score");
				txt_line_hex(&line, dd_string_bytes(term->text));
				txt_line_hex(&line, dd_string_bytes(c.texts[j]));
				txt_line_i64(&line, score);
				fz_line_positions(&line, positions, st == DD_OK ? count : 0);
				txt_digest_record(d, &line);
			}
		}
	}

	txt_digest_section(d, "item");
	for (size_t i = 0; i < queries; ++i)
	{
		if (!fz_prepare(t, c.queries[i], &q))
		{
			continue;
		}
		for (size_t j = 0; j < texts; ++j)
		{
			for (size_t k = 0; k < descriptions; ++k)
			{
				for (size_t s = 0; s < 2; ++s)
				{
					const uint8_t separator = s == 0 ? '/' : '\\';
					txt_fuzzy_span label[32];
					txt_fuzzy_span description[32];
					txt_fuzzy_item_spans spans = {{label, 32}, {description, 32}, 0, 0};
					int32_t plain = 0;
					int32_t with_spans = 0;
					const dd_string desc = fz_golden_descriptions[k];
					if (txt_fuzzy_score_item(&q.q, c.texts[j], desc, separator, &scratch, &plain, NULL) != DD_OK ||
					    txt_fuzzy_score_item(&q.q, c.texts[j], desc, separator, &scratch, &with_spans, &spans) !=
					        DD_OK ||
					    plain != with_spans)
					{
						txt_digest_note(d, "an item scored apart with and without its spans");
					}
					txt_line_start(&line, "item");
					txt_line_hex(&line, dd_string_bytes(c.queries[i]));
					txt_line_hex(&line, dd_string_bytes(c.texts[j]));
					txt_line_hex(&line, dd_string_bytes(desc));
					txt_line_x64(&line, separator);
					txt_line_i64(&line, with_spans);
					fz_line_spans(&line, spans.label, spans.label_count);
					fz_line_spans(&line, spans.description, spans.description_count);
					txt_digest_record(d, &line);
				}
			}
		}
	}

	txt_digest_section(d, "prefix");
	for (size_t j = 0; j < texts; ++j)
	{
		for (size_t i = 0; i < queries + texts; ++i)
		{
			const dd_string prefix = i < queries ? c.queries[i] : c.texts[i - queries];
			txt_line_start(&line, "prefix");
			txt_line_hex(&line, dd_string_bytes(c.texts[j]));
			txt_line_hex(&line, dd_string_bytes(prefix));
			txt_line_u64(&line, txt_fuzzy_starts_with_folded(c.texts[j], prefix) ? 1 : 0);
			txt_digest_record(d, &line);
		}
	}
	dd_arena_free(&scratch);
}

static void the_corpora_match_the_golden_digest(dd_test* t)
{
	(void)txt_digest_check(t, "text_fuzzy", fz_generate);
}

static const dd_test_case fuzzy_cases[] = {
	{"the_characters_of_a_term_are_found_in_order", the_characters_of_a_term_are_found_in_order},
	{"word_starts_humps_and_runs_are_rewarded", word_starts_humps_and_runs_are_rewarded},
	{"names_rank_over_their_folders", names_rank_over_their_folders},
	{"every_term_of_a_query_must_match", every_term_of_a_query_must_match},
	{"case_folds_beyond_ascii", case_folds_beyond_ascii},
	{"malformed_text_scores_as_its_replacement_characters", malformed_text_scores_as_its_replacement_characters},
	{"a_query_splits_at_spaces_and_tabs_into_its_storage", a_query_splits_at_spaces_and_tabs_into_its_storage},
	{"a_query_refuses_storage_too_small_or_unaligned", a_query_refuses_storage_too_small_or_unaligned},
	{"short_position_and_span_slices_are_refused_with_the_room_needed",
     short_position_and_span_slices_are_refused_with_the_room_needed},
	{"positions_merge_into_spans", positions_merge_into_spans},
	{"scoring_leaves_the_scratch_as_it_found_it", scoring_leaves_the_scratch_as_it_found_it},
	{"a_scratch_too_small_is_refused_and_kept_as_the_caller_left_it",
     a_scratch_too_small_is_refused_and_kept_as_the_caller_left_it},
	{"scoring_fails_cleanly_whichever_scratch_chunk_is_refused",
     scoring_fails_cleanly_whichever_scratch_chunk_is_refused},
	{"the_corpora_match_the_golden_digest", the_corpora_match_the_golden_digest},
};

const dd_test_suite txt_fuzzy_suite = {"text.fuzzy", fuzzy_cases, sizeof fuzzy_cases / sizeof fuzzy_cases[0]};

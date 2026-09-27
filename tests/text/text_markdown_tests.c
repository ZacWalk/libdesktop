// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Markdown source-line and inline-span suite. Cases by hand and golden checks for inline spans in
// golden/text_markdown.txt.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

static uint8_t md_storage[1 << 18];

static dd_string md_cstr(const char* text)
{
	return dd_string_cstr(text);
}

static bool md_same(const dd_string a, const dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

typedef struct md_source
{
	txt_md_source_line line;
	txt_md_span spans[512];
	dd_status status;
} md_source;

static const md_source* md_parse_source(const char* text, bool* fence)
{
	static md_source s;
	memset(&s.line, 0, sizeof s.line);
	s.status = txt_md_parse_source_line(md_cstr(text), fence, (txt_md_span_slice){s.spans, 512}, &s.line);
	return &s;
}

static void source_lines_are_read(dd_test* t)
{
	bool fence = false;
	const md_source* s = md_parse_source("## A heading", &fence);
	DD_EXPECT(t, s->line.kind == TXT_MD_HEADING2 && s->line.content_start == 3);
	s = md_parse_source("```cpp", &fence);
	DD_EXPECT(t, s->line.fence && fence);
	DD_EXPECT_EQ_U64(t, TXT_MD_CODE, md_parse_source("int x = 1;", &fence)->line.kind);
	s = md_parse_source("```", &fence);
	DD_EXPECT(t, s->line.fence && !fence);
	s = md_parse_source("  - an item", &fence);
	DD_EXPECT(t, s->line.kind == TXT_MD_BULLET && s->line.content_start == 4);
	s = md_parse_source("12. step", &fence);
	DD_EXPECT(t, s->line.kind == TXT_MD_NUMBERED && s->line.content_start == 4);

	static const char link[] = "see [docs](https://example.invalid/) now";
	txt_md_span spans[64];
	txt_md_source_line line;
	DD_EXPECT_OK(t, txt_md_parse_source_line(md_cstr(link), &fence, (txt_md_span_slice){spans, 64}, &line));
	bool found_link = false;
	for (size_t i = 0; i < line.span_count; ++i)
	{
		if (spans[i].link.len != 0)
		{
			found_link = true;
			DD_EXPECT_EQ_U64(t, 5, (uint64_t)(spans[i].text.p - (const uint8_t*)link));
			DD_EXPECT_EQ_U64(t, 11, (uint64_t)(spans[i].link.p - (const uint8_t*)link));
		}
	}
	DD_EXPECT(t, found_link);
}

static void images_show_their_description(dd_test* t)
{
	static const struct
	{
		const char* source;
		const char* text;
		const char* link;
	} cases[] = {
		{"![A view](shot.png)", "A view", "shot.png"},
		{"![](shot.png)", "shot.png", "shot.png"},
		{"[![Build](badge.svg)](https://ci.test/run)", "Build", "https://ci.test/run"},
		{"[![Build](badge.svg)](unclosed", "Build", "badge.svg"},
		{"[docs](guide.md \"The guide\")", "docs", "guide.md"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		bool fence = false;
		const md_source* s = md_parse_source(cases[i].source, &fence);
		const txt_md_span* found = NULL;
		for (size_t j = 0; j < s->line.span_count && found == NULL; ++j)
		{
			found = s->spans[j].link.len != 0 ? &s->spans[j] : NULL;
		}
		if (DD_EXPECT(t, found != NULL))
		{
			DD_EXPECT_STR(t, cases[i].text, found->text);
			DD_EXPECT_STR(t, cases[i].link, found->link);
		}
	}
	bool fence = false;
	const md_source* plain = md_parse_source("wow! [x] ![y] done", &fence);
	DD_EXPECT_EQ_U64(t, 1, plain->line.span_count);
}

static void source_lines_are_laid_out_by_kind(dd_test* t)
{
	bool fence = false;
	DD_EXPECT_EQ_U64(t, TXT_MD_HEADING1, md_parse_source("# Title", &fence)->line.kind);
	DD_EXPECT_EQ_U64(t, TXT_MD_PARAGRAPH, md_parse_source("body text", &fence)->line.kind);
	DD_EXPECT_EQ_U64(t, TXT_MD_HEADING2, md_parse_source("## Second", &fence)->line.kind);
	DD_EXPECT_EQ_U64(t, TXT_MD_PARAGRAPH, md_parse_source("more body", &fence)->line.kind);
	DD_EXPECT_EQ_U64(t, TXT_MD_QUOTE, md_parse_source("> asked something", &fence)->line.kind);
	DD_EXPECT_EQ_U64(t, TXT_MD_PARAGRAPH, md_parse_source("answered something", &fence)->line.kind);
	DD_EXPECT_EQ_U64(t, TXT_MD_RULE, md_parse_source("---", &fence)->line.kind);
	DD_EXPECT_EQ_U64(t, TXT_MD_BLANK, md_parse_source("   ", &fence)->line.kind);

	const md_source* s = md_parse_source("[link](https://example.test)", &fence);
	bool found = false;
	for (size_t i = 0; i < s->line.span_count; ++i)
	{
		if (s->spans[i].link.len != 0)
		{
			found = true;
			DD_EXPECT_STR(t, "link", s->spans[i].text);
			DD_EXPECT_STR(t, "https://example.test", s->spans[i].link);
		}
	}
	DD_EXPECT(t, found);
}

static void spans_too_small_returns_too_small(dd_test* t)
{
	txt_md_span tiny[2];
	size_t count = 99;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_md_parse_inline(md_cstr("hello world"), (txt_md_span_slice){tiny, 2}, &count));
	DD_EXPECT_EQ_U64(t, 0, count);

	bool fence = false;
	txt_md_source_line line;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_md_parse_source_line(md_cstr("# heading"), &fence, (txt_md_span_slice){tiny, 2}, &line));
}

static void md_describe(txt_str_out* out, const txt_md_span* span)
{
	txt_str_out_byte(out, '[');
	txt_str_out_add(out, span->text);
	txt_str_out_byte(out, '|');
	txt_str_out_add(out, span->link);
	txt_str_out_byte(out, '|');
	txt_str_out_byte(out, span->bold ? 'b' : '-');
	txt_str_out_byte(out, span->italic ? 'i' : '-');
	txt_str_out_byte(out, span->code ? 'c' : '-');
	txt_str_out_byte(out, ']');
}

static dd_string md_inline(const dd_string text)
{
	static txt_md_span spans[1024];
	size_t count = 0;
	if (text.len + 1 > sizeof spans / sizeof spans[0] ||
	    txt_md_parse_inline(text, (txt_md_span_slice){spans, text.len + 1}, &count) != DD_OK)
	{
		return md_cstr("\x01(failed)");
	}
	txt_str_out out = txt_str_out_make(dd_slice_u8_make(md_storage, sizeof md_storage));
	for (size_t k = 0; k < count; ++k)
	{
		md_describe(&out, &spans[k]);
	}
	return txt_str_out_text(&out);
}

static void inline_spans_match_the_golden_file(dd_test* t)
{
	static uint8_t input[1 << 16];
	static uint8_t expected[1 << 16];
	txt_golden g;
	if (!txt_golden_open(t, "text_markdown.txt", &g))
	{
		return;
	}
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string line = record;
		const dd_string tag = txt_golden_field(&record);
		if (!txt_golden_is(tag, "inline"))
		{
			continue;
		}
		size_t len = 0;
		size_t expected_len = 0;
		const bool ok = txt_golden_hex(txt_golden_field(&record), dd_slice_u8_make(input, sizeof input), &len) &&
		                txt_golden_hex(txt_golden_field(&record), dd_slice_u8_make(expected, sizeof expected),
		                               &expected_len);
		const bool same = ok && md_same(md_inline(dd_string_make(input, len)), dd_string_make(expected, expected_len));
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

static const dd_test_case markdown_cases[] = {
	{"source_lines_are_read", source_lines_are_read},
	{"images_show_their_description", images_show_their_description},
	{"source_lines_are_laid_out_by_kind", source_lines_are_laid_out_by_kind},
	{"spans_too_small_returns_too_small", spans_too_small_returns_too_small},
	{"inline_spans_match_the_golden_file", inline_spans_match_the_golden_file},
};

const dd_test_suite txt_markdown_suite = {"text.markdown", markdown_cases,
                                          sizeof markdown_cases / sizeof markdown_cases[0]};

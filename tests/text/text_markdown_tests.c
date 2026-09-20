// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Markdown suite. Cases by hand; the packed document - into the caller's buffer, from the allocator with
// each allocation refused, read back from a copy - and the text into the caller's storage; tag soup the reducer must
// take whole; and, against an earlier implementation's Markdown model, the repository's own Markdown, frozen under
// golden/text_syntax/, generated documents, escaping, the HTML reducer and inline spans in golden/text_markdown.txt.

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

static bool md_contains(const dd_string text, const char* word)
{
	const size_t n = strlen(word);
	for (size_t i = 0; n <= text.len && i + n <= text.len; ++i)
	{
		if (memcmp(text.p + i, word, n) == 0)
		{
			return true;
		}
	}
	return false;
}

/* A document parsed with a growable scratch and a pack from the test's allocator, given back by md_release. */
typedef struct md_parsed
{
	const txt_md_document* doc;
	dd_status status;
	bool allocated;
} md_parsed;

static md_parsed md_parse(dd_test* t, const dd_string source)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dd_pack pack = dd_pack_alloc(t->alloc);
	md_parsed p = {NULL, DD_OK, false};
	p.status = txt_md_parse(source, &scratch, &pack, &p.doc);
	p.allocated = p.status == DD_OK && pack.allocated;
	dd_arena_free(&scratch);
	return p;
}

static void md_release(dd_test* t, md_parsed* p)
{
	if (p->allocated)
	{
		dd_block_free(&p->doc->block, t->alloc);
	}
	p->doc = NULL;
	p->allocated = false;
}

/* Every span's words in a document, one after another, into the suite's storage. */
static dd_string md_all_text(const txt_md_document* doc)
{
	txt_str_out out = txt_str_out_make(dd_slice_u8_make(md_storage, sizeof md_storage));
	for (size_t i = 0; i < txt_md_span_count(doc); ++i)
	{
		txt_str_out_add(&out, txt_md_span_at(doc, i).text);
	}
	return txt_str_out_text(&out);
}

/* One source line analysed, with the spans it wrote. */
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

static dd_string md_escape(const char* text)
{
	static uint8_t out[1024];
	size_t len = 0;
	const dd_status s = txt_md_escape(md_cstr(text), dd_slice_u8_make(out, sizeof out), &len);
	return s == DD_OK ? dd_string_make(out, len) : md_cstr("\x01(failed)");
}

static dd_string md_html(dd_test* t, const dd_string html)
{
	static uint8_t out[1 << 16];
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	size_t len = 0;
	const dd_status s = txt_html_to_markdown(html, &scratch, dd_slice_u8_make(out, sizeof out), &len);
	dd_arena_free(&scratch);
	return s == DD_OK ? dd_string_make(out, len) : md_cstr("\x01(failed)");
}

/* ---- Cases by hand ------------------------------------------------------------------------------------------ */

static void documents_are_parsed_into_lines_and_spans(dd_test* t)
{
	md_parsed p = md_parse(t, md_cstr("# Title\n\nSome *emphasis* and **strong**.\n\n- one\n- two\n\n> quoted\n"));
	if (!DD_EXPECT_OK(t, p.status))
	{
		return;
	}
	uint32_t kinds = 0;
	bool italic = false;
	bool bold = false;
	DD_EXPECT(t, txt_md_line_count(p.doc) != 0);
	for (size_t i = 0; i < txt_md_line_count(p.doc); ++i)
	{
		const txt_md_line line = txt_md_line_at(p.doc, i);
		kinds |= line.kind == TXT_MD_HEADING1 ? 1u : 0u;
		kinds |= line.kind == TXT_MD_BULLET ? 2u : 0u;
		kinds |= line.kind == TXT_MD_QUOTE ? 4u : 0u;
		for (size_t k = 0; k < line.count; ++k)
		{
			const txt_md_span span = txt_md_span_at(p.doc, line.first + k);
			italic = italic || span.italic;
			bold = bold || span.bold;
		}
	}
	DD_EXPECT_EQ_U64(t, 7, kinds);
	DD_EXPECT(t, italic && bold);
	const dd_string all = md_all_text(p.doc);
	DD_EXPECT(t, md_contains(all, "Title") && !md_contains(all, "*"));
	md_release(t, &p);

	p = md_parse(t, md_cstr("see [the docs](https://example.invalid/x) here"));
	bool found_link = false;
	for (size_t i = 0; p.status == DD_OK && i < txt_md_span_count(p.doc); ++i)
	{
		const txt_md_span span = txt_md_span_at(p.doc, i);
		if (span.link.len != 0)
		{
			found_link = true;
			DD_EXPECT_STR(t, "the docs", span.text);
			DD_EXPECT_STR(t, "https://example.invalid/x", span.link);
		}
	}
	DD_EXPECT(t, found_link);
	md_release(t, &p);

	p = md_parse(t, md_escape("**not bold** [not a link](x) `not code`"));
	for (size_t i = 0; p.status == DD_OK && i < txt_md_span_count(p.doc); ++i)
	{
		const txt_md_span span = txt_md_span_at(p.doc, i);
		DD_EXPECT(t, !span.bold && !span.code && span.link.len == 0);
	}
	md_release(t, &p);
}

static void source_lines_and_html_are_read(dd_test* t)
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

	md_parsed p = md_parse(t, md_html(t, md_cstr("<h1>Heading</h1><p>Body with <b>bold</b> text.</p>")));
	if (DD_EXPECT_OK(t, p.status))
	{
		const dd_string text = md_all_text(p.doc);
		DD_EXPECT(t, md_contains(text, "Heading") && !md_contains(text, "<"));
	}
	md_release(t, &p);
	p = md_parse(t, md_html(t, md_cstr("<p>safe</p><script>alert(1)</script>")));
	if (DD_EXPECT_OK(t, p.status))
	{
		DD_EXPECT(t, !md_contains(md_all_text(p.doc), "alert"));
	}
	md_release(t, &p);
}

static void a_document_keeps_its_own_copy_of_its_source(dd_test* t)
{
	char source[64] = "# owned\n\ntext that must survive\n";
	md_parsed p = md_parse(t, md_cstr(source));
	memset(source, 'x', sizeof source - 1);
	if (DD_EXPECT_OK(t, p.status))
	{
		const dd_string all = md_all_text(p.doc);
		DD_EXPECT(t, md_contains(all, "owned") && md_contains(all, "must survive"));
		DD_EXPECT_STR(t, "# owned\n\ntext that must survive\n", txt_md_source(p.doc));
	}
	md_release(t, &p);
	p = md_parse(t, md_cstr(""));
	if (DD_EXPECT_OK(t, p.status))
	{
		DD_EXPECT_EQ_U64(t, 0, txt_md_line_count(p.doc));
	}
	md_release(t, &p);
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
	DD_EXPECT(t, md_parse_source("```", &fence)->line.fence && fence);
	DD_EXPECT_EQ_U64(t, TXT_MD_CODE, md_parse_source("fenced", &fence)->line.kind);
	DD_EXPECT(t, md_parse_source("```", &fence)->line.fence && !fence);
}

static void markdown_source_is_copied_and_moved_through_as_text(dd_test* t)
{
	const txt_buffer_config config = {.alloc = t->alloc};
	txt_buffer* b = NULL;
	if (!DD_EXPECT_OK(t, txt_buffer_create(&config, t->alloc, &b)))
	{
		return;
	}
	size_t len = 0;
	DD_EXPECT_OK(t, txt_buffer_set_text(b, md_cstr("# Title\n**bold** words")));
	txt_buffer_set_anchor(b, (txt_location){0, 0});
	txt_buffer_select(b, (txt_selection){{0, 0}, {7, 0}});
	if (DD_EXPECT_OK(t, txt_buffer_copy(b, dd_slice_u8_make(md_storage, sizeof md_storage), &len)))
	{
		DD_EXPECT_STR(t, "# Title", dd_string_make(md_storage, len));
	}
	txt_buffer_select(b, txt_buffer_all(b));
	if (DD_EXPECT_OK(t, txt_buffer_copy(b, dd_slice_u8_make(md_storage, sizeof md_storage), &len)))
	{
		DD_EXPECT_STR(t, "# Title\r\n**bold** words", dd_string_make(md_storage, len));
	}
	DD_EXPECT_EQ_U64(t, 2, txt_buffer_line_count(b));
	txt_buffer_destroy(b, t->alloc);

	/* The positions are read in a document of their own, as nothing is selected in a new one. */
	b = NULL;
	if (!DD_EXPECT_OK(t, txt_buffer_create(&config, t->alloc, &b)))
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, md_cstr("h\xC3\xA9llo w\xC3\xB6rld\n")));
	DD_EXPECT_EQ_I64(t, 1, txt_buffer_calc_offset(b, 0, 1));
	DD_EXPECT_EQ_I64(t, 2, txt_buffer_calc_offset(b, 0, 3));
	txt_buffer_set_cursor(b, (txt_location){0, 0});
	txt_buffer_move_char_right(b, false);
	DD_EXPECT_EQ_I64(t, 1, txt_buffer_cursor(b).x);
	txt_buffer_move_char_right(b, false);
	DD_EXPECT_EQ_I64(t, 3, txt_buffer_cursor(b).x);
	txt_buffer_destroy(b, t->alloc);
}

/* ---- The packed document ------------------------------------------------------------------------------------ */

static const char* const md_sample =
	"# Title\n\nSome **bold** and [a link](https://x.test/a).\n- item one\n> quoted `code`\n";

static void the_parse_drafts_in_the_callers_scratch_and_gives_it_back(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	const dd_arena_mark before = dd_arena_save(&scratch);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const txt_md_document* doc = NULL;
	if (DD_EXPECT_OK(t, txt_md_parse(md_cstr(md_sample), &scratch, &pack, &doc)))
	{
		const dd_arena_mark after = dd_arena_save(&scratch);
		DD_EXPECT(t, after.used == before.used && after.chunks == before.chunks && !scratch.failed);
		DD_EXPECT(t, pack.allocated);
		DD_EXPECT(t, txt_md_line_count(doc) != 0);
		dd_block_free(&doc->block, t->alloc);
	}
	dd_arena_free(&scratch);
}

static void the_document_packs_into_the_callers_buffer_and_reads_alike_from_a_copy(dd_test* t)
{
	static uint64_t storage[1024];
	static uint64_t copy[1024];
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)storage, sizeof storage));
	const txt_md_document* doc = NULL;
	if (!DD_EXPECT_OK(t, txt_md_parse(md_cstr(md_sample), &scratch, &pack, &doc)))
	{
		dd_arena_free(&scratch);
		return;
	}
	DD_EXPECT(t, (const void*)doc == (const void*)storage && !pack.allocated);
	DD_EXPECT_EQ_U64(t, TXT_MD_MAGIC, doc->block.magic);
	DD_EXPECT_EQ_U64(t, TXT_MD_VERSION, doc->block.version);
	DD_EXPECT_EQ_U64(t, doc->block.size, pack.needed);
	const size_t needed = pack.needed;
	const size_t lines = txt_md_line_count(doc);
	static uint8_t expected[512];
	const dd_string all = md_all_text(doc);
	memcpy(expected, all.p, all.len);
	const size_t expected_len = all.len;

	memcpy(copy, doc, needed);
	memset(storage, 0xEE, sizeof storage);
	const dd_block* block = dd_block_check(dd_view_u8_make((const uint8_t*)copy, needed), TXT_MD_MAGIC, TXT_MD_VERSION);
	if (DD_EXPECT(t, block != NULL))
	{
		const txt_md_document* moved = (const txt_md_document*)block;
		DD_EXPECT_EQ_U64(t, lines, txt_md_line_count(moved));
		DD_EXPECT(t, md_same(md_all_text(moved), dd_string_make(expected, expected_len)));
		DD_EXPECT_STR(t, md_sample, txt_md_source(moved));
	}

	static const txt_md_document untouched = {.block = {.magic = 0}};
	const txt_md_document* out = &untouched;
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)storage, needed - 8));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_md_parse(md_cstr(md_sample), &scratch, &pack, &out));
	DD_EXPECT_EQ_U64(t, needed, pack.needed);
	DD_EXPECT(t, out == &untouched);
	dd_arena_free(&scratch);
}

static dd_status md_parse_through(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 256);
	dd_pack pack = dd_pack_alloc(alloc);
	const txt_md_document* doc = NULL;
	dd_status s = txt_md_parse(md_cstr(md_sample), &scratch, &pack, &doc);
	if (s == DD_OK)
	{
		dd_block_free(&doc->block, alloc);
	}
	size_t len = 0;
	if (s == DD_OK)
	{
		s = txt_html_to_markdown(md_cstr("<h1>a</h1><p>b <b>c</b> <a href=\"https://x.test\">d</a></p>"
		                                 "<ul><li>e</li></ul>"),
		                         &scratch, dd_slice_u8_make(md_storage, sizeof md_storage), &len);
	}
	dd_arena_free(&scratch);
	return s;
}

static void every_refused_allocation_fails_cleanly(dd_test* t)
{
	dd_test_refuse_each(t, md_parse_through, NULL);
}

static void text_too_long_for_the_slice_writes_nothing_and_says_what_it_needs(dd_test* t)
{
	uint8_t small[4] = {0x55, 0x55, 0x55, 0x55};
	size_t len = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_md_escape(md_cstr("a*b`c"), dd_slice_u8_make(small, sizeof small), &len));
	DD_EXPECT_EQ_U64(t, 7, len);
	DD_EXPECT_EQ_U64(t, 0x55, small[0]);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	const dd_string html = md_cstr("<p>one two three</p>");
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_html_to_markdown(html, &scratch, dd_slice_u8_make(small, sizeof small), &len));
	DD_EXPECT(t, len > sizeof small);
	DD_EXPECT_EQ_U64(t, 0x55, small[0]);
	const size_t needed = len;
	DD_EXPECT_OK(t, txt_html_to_markdown(html, &scratch, dd_slice_u8_make(md_storage, needed), &len));
	DD_EXPECT_EQ_U64(t, needed, len);

	/* Empty packed markdown document keeps a trailing NUL on its source. */
	dd_pack empty_pack = dd_pack_alloc(t->alloc);
	const txt_md_document* empty_doc = NULL;
	if (DD_EXPECT_OK(t, txt_md_parse(md_cstr(""), &scratch, &empty_pack, &empty_doc)))
	{
		const dd_string src = txt_md_source(empty_doc);
		DD_EXPECT(t, src.len == 0 && src.p != NULL && src.p[0] == 0);
		dd_block_free(&empty_doc->block, t->alloc);
	}

	/* Caller's pre-set scratch.failed is preserved across both parse and HTML reduction. */
	scratch.failed = true;
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, txt_md_parse(md_cstr("# hi"), &scratch, &empty_pack, &empty_doc));
	DD_EXPECT(t, scratch.failed);
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, txt_html_to_markdown(html, &scratch, dd_slice_u8_make(md_storage, needed), &len));
	DD_EXPECT(t, scratch.failed);
	dd_arena_free(&scratch);

	txt_md_span spans[2];
	txt_md_source_line line;
	bool fence = false;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_md_parse_source_line(md_cstr("some words"), &fence, (txt_md_span_slice){spans, 2}, &line));
}

/* Tag soup - unbalanced and misnested tags, half-written ones, entities that do not decode, stray markers - is what
   mail carries: the reducer takes all of it, and what it gives always parses. */
static void tag_soup_is_reduced_and_always_parses(dd_test* t)
{
	static const char* const tokens[] = {"<i>",
	                                     "</i>",
	                                     "<b>",
	                                     "</b>",
	                                     "<em>",
	                                     "</strong>",
	                                     "<a href=\"https://x.test/a\">",
	                                     "<a>",
	                                     "</a>",
	                                     "<a href=\"javascript:x\">",
	                                     "<script>",
	                                     "</script>",
	                                     "<p>",
	                                     "</p>",
	                                     "<h1>",
	                                     "</h2>",
	                                     "<li>",
	                                     "<code>",
	                                     "</code>",
	                                     "<pre>",
	                                     "</pre>",
	                                     "<blockquote>",
	                                     "<br>",
	                                     "<img src=\"x.png\">",
	                                     "<!--",
	                                     "-->",
	                                     "&amp",
	                                     "&",
	                                     "<",
	                                     ">",
	                                     "\"",
	                                     "alert(1)",
	                                     "text",
	                                     "\n",
	                                     "&#x",
	                                     "&#99999999999;",
	                                     "&nbsp;",
	                                     "&unknown;",
	                                     "<strong",
	                                     "</",
	                                     "</a >",
	                                     "\t",
	                                     "  ",
	                                     "*",
	                                     "**",
	                                     "[",
	                                     "](",
	                                     "x"};
	static uint8_t html[4096];
	txt_diff diff = {0, {0}};
	for (uint64_t seed = 1; seed <= 3000; ++seed)
	{
		uint64_t state = seed * UINT64_C(0x9e3779b97f4a7c15) + 1;
		size_t at = 0;
		size_t parts = 0;
		for (size_t i = 0; i == 0 || i <= parts; ++i)
		{
			state ^= state << 13;
			state ^= state >> 7;
			state ^= state << 17;
			const uint32_t next = (uint32_t)(state >> 16);
			if (i == 0)
			{
				parts = 1 + next % 30;
				continue;
			}
			const char* token = tokens[next % (sizeof tokens / sizeof tokens[0])];
			const size_t n = strlen(token);
			memcpy(html + at, token, n);
			at += n;
		}
		const dd_string reduced = md_html(t, dd_string_make(html, at));
		md_parsed p = md_parse(t, reduced);
		if (reduced.len != 0 && reduced.p[0] == 0x01)
		{
			txt_diff_note(&diff, "the reducer failed");
		}
		else if (p.status != DD_OK)
		{
			txt_diff_note(&diff, "its output did not parse");
		}
		md_release(t, &p);
	}
	txt_diff_none(t, &diff);
}

/* Bold, italic and links closed out of order, as mail writes them: each closes the marks opened inside it, and no text
   is lost. */
static void mis_nested_marks_keep_their_text(dd_test* t)
{
	DD_EXPECT(t, md_same(md_html(t, md_cstr("<b> aa<i>bb</b>cc</i>")), md_cstr("**aa*bb***cc")));
	DD_EXPECT(t, md_same(md_html(t, md_cstr("<i>aa<b>bb</i>cc</b>")), md_cstr("*aa**bb***cc")));
	DD_EXPECT(t, md_same(md_html(t, md_cstr("<b>aa<a href=\"https://q.test\">bb</b>cc</a>")),
	                     md_cstr("**aa[bb](https://q.test)**cc")));

	static const char* const tokens[] = {"<b>",      "</b>",      "<i>",
	                                     "</i>",     "<em>",      "</em>",
	                                     "<strong>", "</strong>", "<a href=\"https://q.test\">",
	                                     "</a>",     " ",         "w"};
	static uint8_t html[1024];
	txt_diff diff = {0, {0}};
	for (uint64_t seed = 1; seed <= 2000; ++seed)
	{
		uint64_t state = seed * UINT64_C(0x9e3779b97f4a7c15) + 1;
		size_t at = 0;
		size_t ws = 0;
		for (size_t i = 0; i < 24; ++i)
		{
			state ^= state << 13;
			state ^= state >> 7;
			state ^= state << 17;
			const char* token = tokens[(state >> 16) % (sizeof tokens / sizeof tokens[0])];
			const size_t n = strlen(token);
			memcpy(html + at, token, n);
			at += n;
			ws += token[0] == 'w' ? 1 : 0;
		}
		const dd_string reduced = md_html(t, dd_string_make(html, at));
		size_t kept = 0;
		for (size_t i = 0; i < reduced.len; ++i)
		{
			kept += reduced.p[i] == 'w' ? 1 : 0;
		}
		if (kept != ws)
		{
			char what[160];
			(void)snprintf(what, sizeof what, "%.*s keeps %zu of %zu", (int)at, (const char*)html, kept, ws);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

/* ---- The golden file ---------------------------------------------------------------------------------------- */

static uint8_t md_dump_storage[1 << 20];

/* A span as the generator described it: "[<text>|<link>|<b or -><i or -><c or ->]". */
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

static void md_add_int(txt_str_out* out, const uint64_t v)
{
	char text[24];
	(void)snprintf(text, sizeof text, "%" PRIu64, v);
	txt_str_out_add(out, md_cstr(text));
}

/* The dump of a document, which the generator wrote the same way: each line of the parsed document as "<kind>:" and its
   spans described, a line feed after each; "--" and a line feed; then each source line, cut at LF, through the source
   parser with the fence carried down, as "<kind>,<fence>,<content start>,<fence after>,<span count>:" and its spans
   described, a line feed after each. */
static dd_string md_dump(dd_test* t, const dd_string source)
{
	static txt_md_span spans[1 << 14];
	txt_str_out out = txt_str_out_make(dd_slice_u8_make(md_dump_storage, sizeof md_dump_storage));
	md_parsed p = md_parse(t, source);
	if (p.status != DD_OK)
	{
		return md_cstr("(the parse failed)");
	}
	for (size_t i = 0; i < txt_md_line_count(p.doc); ++i)
	{
		const txt_md_line line = txt_md_line_at(p.doc, i);
		md_add_int(&out, (uint64_t)line.kind);
		txt_str_out_byte(&out, ':');
		for (size_t k = 0; k < line.count; ++k)
		{
			const txt_md_span span = txt_md_span_at(p.doc, line.first + k);
			md_describe(&out, &span);
		}
		txt_str_out_byte(&out, '\n');
	}
	md_release(t, &p);
	txt_str_out_add(&out, md_cstr("--\n"));
	bool fence = false;
	size_t start = 0;
	for (;;)
	{
		size_t end = start;
		while (end < source.len && source.p[end] != '\n')
		{
			++end;
		}
		const dd_string text = dd_string_make(source.p + start, end - start);
		txt_md_source_line line;
		memset(&line, 0, sizeof line);
		if (text.len > sizeof spans / sizeof spans[0] ||
		    txt_md_parse_source_line(text, &fence, (txt_md_span_slice){spans, sizeof spans / sizeof spans[0]}, &line) !=
		        DD_OK)
		{
			return md_cstr("(a source line failed)");
		}
		md_add_int(&out, (uint64_t)line.kind);
		txt_str_out_byte(&out, ',');
		txt_str_out_byte(&out, line.fence ? '1' : '0');
		txt_str_out_byte(&out, ',');
		md_add_int(&out, line.content_start);
		txt_str_out_byte(&out, ',');
		txt_str_out_byte(&out, fence ? '1' : '0');
		txt_str_out_byte(&out, ',');
		md_add_int(&out, line.span_count);
		txt_str_out_byte(&out, ':');
		for (size_t k = 0; k < line.span_count; ++k)
		{
			md_describe(&out, &spans[k]);
		}
		txt_str_out_byte(&out, '\n');
		if (end >= source.len)
		{
			break;
		}
		start = end + 1;
	}
	return txt_str_out_fits(&out) ? txt_str_out_text(&out) : md_cstr("(the dump does not fit)");
}

static uint64_t md_fnv1a(const dd_string s)
{
	uint64_t h = UINT64_C(0xcbf29ce484222325);
	for (size_t i = 0; i < s.len; ++i)
	{
		h ^= s.p[i];
		h *= UINT64_C(0x100000001b3);
	}
	return h;
}

/* The described inline spans of text, into the suite's storage. */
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

static bool md_check(dd_test* t, const dd_string tag, dd_string* record, bool* ok)
{
	static uint8_t input[1 << 16];
	static uint8_t expected[1 << 16];
	size_t len = 0;
	size_t expected_len = 0;
	if (txt_golden_is(tag, "file"))
	{
		const dd_string name = txt_golden_field(record);
		char path[128];
		(void)snprintf(path, sizeof path, "golden/text_syntax/%.*s", (int)name.len, (const char*)name.p);
		const dd_view_u8 bytes = dd_test_fixture(t, path);
		*ok = bytes.len != 0;
		return *ok &&
		       md_fnv1a(md_dump(t, dd_string_make(bytes.p, bytes.len))) == txt_golden_x64(txt_golden_field(record));
	}
	*ok = txt_golden_hex(txt_golden_field(record), dd_slice_u8_make(input, sizeof input), &len);
	const dd_string text = dd_string_make(input, len);
	if (txt_golden_is(tag, "generated"))
	{
		return *ok && md_fnv1a(md_dump(t, text)) == txt_golden_x64(txt_golden_field(record));
	}
	*ok = *ok && txt_golden_hex(txt_golden_field(record), dd_slice_u8_make(expected, sizeof expected), &expected_len);
	const dd_string want = dd_string_make(expected, expected_len);
	if (txt_golden_is(tag, "escape"))
	{
		size_t out_len = 0;
		const dd_status s = txt_md_escape(text, dd_slice_u8_make(md_storage, sizeof md_storage), &out_len);
		return s == DD_OK && md_same(dd_string_make(md_storage, out_len), want);
	}
	if (txt_golden_is(tag, "html"))
	{
		return md_same(md_html(t, text), want);
	}
	if (txt_golden_is(tag, "inline"))
	{
		return md_same(md_inline(text), want);
	}
	*ok = false;
	return false;
}

/* Each record of golden/text_markdown.txt is one answer of an earlier implementation's Markdown model, text in hex:
     file <name under golden/text_syntax/> <hash of its dump>      generated <document> <hash of its dump>
     escape <text> <escaped>      html <html> <reduced>      inline <text> <its spans described> */
static void documents_and_reductions_match_the_golden_file(dd_test* t)
{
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
		bool ok = true;
		const bool same = md_check(t, tag, &record, &ok);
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
	{"documents_are_parsed_into_lines_and_spans", documents_are_parsed_into_lines_and_spans},
	{"source_lines_and_html_are_read", source_lines_and_html_are_read},
	{"a_document_keeps_its_own_copy_of_its_source", a_document_keeps_its_own_copy_of_its_source},
	{"source_lines_are_laid_out_by_kind", source_lines_are_laid_out_by_kind},
	{"markdown_source_is_copied_and_moved_through_as_text", markdown_source_is_copied_and_moved_through_as_text},
	{"the_parse_drafts_in_the_callers_scratch_and_gives_it_back",
     the_parse_drafts_in_the_callers_scratch_and_gives_it_back},
	{"the_document_packs_into_the_callers_buffer_and_reads_alike_from_a_copy",
     the_document_packs_into_the_callers_buffer_and_reads_alike_from_a_copy},
	{"every_refused_allocation_fails_cleanly", every_refused_allocation_fails_cleanly},
	{"text_too_long_for_the_slice_writes_nothing_and_says_what_it_needs",
     text_too_long_for_the_slice_writes_nothing_and_says_what_it_needs},
	{"tag_soup_is_reduced_and_always_parses", tag_soup_is_reduced_and_always_parses},
	{"mis_nested_marks_keep_their_text", mis_nested_marks_keep_their_text},
	{"documents_and_reductions_match_the_golden_file", documents_and_reductions_match_the_golden_file},
};

const dd_test_suite txt_markdown_suite = {"text.markdown", markdown_cases,
                                          sizeof markdown_cases / sizeof markdown_cases[0]};

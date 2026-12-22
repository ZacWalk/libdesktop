// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Markdown parsing, the packed document it builds, escaping, and the HTML reducer.

#include "libdesktop/text/markdown.h"
#include "libdesktop/text/utf.h"
#include "txt_internal.h"

#include <string.h>

// Every drafted line and span refers to the source by offset, so the document packed from a draft is a copy of the
// source with refs into it. The interpreting pass keeps its rules, quirks included: a
// trailing carriage return is dropped from each line, one blank line separates paragraphs, and a link may have an empty
// label or target.

enum
{
	MD_SPAN_BOLD = 1,
	MD_SPAN_ITALIC = 2,
	MD_SPAN_CODE = 4,
};

// The packed records. Each holds only refs and fixed-width integers, and its size is pinned here.
typedef struct md_line_rec
{
	uint32_t kind;
	uint32_t span_first;
	uint32_t span_count;
	uint32_t zero;
} md_line_rec;

typedef struct md_span_rec
{
	dd_ref text;
	dd_ref link;
	uint32_t flags;
	uint32_t zero;
} md_span_rec;

_Static_assert(sizeof(md_line_rec) == 16, "a line record is 16 bytes");
_Static_assert(sizeof(md_span_rec) == 24, "a span record is 24 bytes");
_Static_assert(sizeof(txt_md_document) == 40, "the document's struct is 40 bytes");

// The draft a parse interprets into, in the caller's scratch: offsets into the source, not pointers.
typedef struct md_line_draft
{
	txt_md_block kind;
	size_t span_first;
	size_t span_count;
} md_line_draft;

typedef struct md_span_draft
{
	size_t text_off;
	size_t text_len;
	size_t link_off;
	size_t link_len;
	uint32_t flags;
} md_span_draft;

typedef struct md_draft
{
	dd_string source;
	const md_line_draft* lines;
	size_t line_count;
	const md_span_draft* spans;
	size_t span_count;
} md_draft;

static const size_t md_nowhere = SIZE_MAX;

static bool md_is_space(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static uint8_t md_lower(const uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + ('a' - 'A')) : c;
}

// Whether text begins with the literal at offset at.
static bool md_has_prefix_at(const dd_string text, const size_t at, const char* literal)
{
	const size_t n = strlen(literal);
	return at <= text.len && text.len - at >= n && memcmp(text.p + at, literal, n) == 0;
}

static bool md_starts_with(const dd_string text, const char* literal)
{
	return md_has_prefix_at(text, 0, literal);
}

// ASCII-case-insensitive equality of n bytes; a NUL on either side equals only a NUL.
static bool md_iequal_n(const uint8_t* a, const char* b, const size_t n)
{
	for (size_t i = 0; i < n; ++i)
	{
		const uint8_t left = a[i];
		const uint8_t right = (uint8_t)b[i];
		if (left == 0 || right == 0)
		{
			if (left != right)
			{
				return false;
			}
			continue;
		}
		if (md_lower(left) != md_lower(right))
		{
			return false;
		}
	}
	return true;
}

// Whether text equals the literal, ignoring ASCII case.
static bool md_iequals(const dd_string text, const char* literal)
{
	const size_t n = strlen(literal);
	return text.len == n && md_iequal_n(text.p, literal, n);
}

static bool md_is_rule(const dd_string text)
{
	if (text.len < 3)
	{
		return false;
	}
	const uint8_t c = text.p[0];
	if (c != '-' && c != '*' && c != '_')
	{
		return false;
	}
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] != c)
		{
			return false;
		}
	}
	return true;
}

// Length of an ordered-list marker - "1. " or "2) " - and 0 when there is none. A digit run on its own is a number.
static size_t md_ordered_marker(const dd_string text)
{
	size_t i = 0;
	while (i < text.len && text.p[i] >= '0' && text.p[i] <= '9')
	{
		++i;
	}
	if (i == 0 || i + 1 >= text.len)
	{
		return 0;
	}
	if (text.p[i] != '.' && text.p[i] != ')')
	{
		return 0;
	}
	return text.p[i + 1] == ' ' ? i + 2 : 0;
}

static bool md_is_escapable(const uint8_t c)
{
	return c == '*' || c == '`' || c == '[' || c == '\\' || c == '#' || c == '>' || c == '-' || c == '+' || c == '_';
}

// The first occurrence of ch in [start, min(limit, text.len)), if any.
static size_t md_find_byte_limit(const dd_string text, const size_t start, const size_t limit, const uint8_t ch,
                                 bool* found)
{
	*found = false;
	const size_t end = limit < text.len ? limit : text.len;
	for (size_t i = start; i < end; ++i)
	{
		if (text.p[i] == ch)
		{
			*found = true;
			return i;
		}
	}
	return 0;
}

// The first occurrence of ch from start on, if any.
static size_t md_find_byte(const dd_string text, const size_t start, const uint8_t ch, bool* found)
{
	return md_find_byte_limit(text, start, text.len, ch, found);
}

// The first occurrence of the literal from start on, if any.
static size_t md_find_literal(const dd_string text, const size_t start, const char* literal, bool* found)
{
	const size_t n = strlen(literal);
	*found = false;
	if (text.len < n)
	{
		return 0;
	}
	for (size_t i = start; i <= text.len - n; ++i)
	{
		if (memcmp(text.p + i, literal, n) == 0)
		{
			*found = true;
			return i;
		}
	}
	return 0;
}

// A bare URL in body text should still be clickable. Trailing sentence punctuation is not part of the address.
static size_t md_url_end(const dd_string text, const size_t from)
{
	size_t e = from;
	while (e < text.len && !md_is_space(text.p[e]) && text.p[e] != '<' && text.p[e] != '>' && text.p[e] != '"' &&
	       text.p[e] != ')')
	{
		++e;
	}
	while (e > from)
	{
		const uint8_t c = text.p[e - 1];
		if (c != '.' && c != ',' && c != ';' && c != ':' && c != '!' && c != '?')
		{
			break;
		}
		--e;
	}
	return e;
}

// A draft's growable array in the scratch arena. Returns old while need fits in *cap; otherwise a doubled array holding
// the count items of old, with *cap updated. Null when the arena refuses.
static void* md_grow(dd_arena* arena, void* old, size_t* cap, const size_t count, const size_t size, const size_t align,
                     const size_t need)
{
	if (old != NULL && need <= *cap)
	{
		return old;
	}
	size_t next = *cap * 2;
	if (next < need)
	{
		next = need;
	}
	if (next < 16)
	{
		next = 16;
	}
	void* grown = dd_arena_array(arena, next, size, align);
	if (grown == NULL)
	{
		return NULL;
	}
	if (count != 0)
	{
		memcpy(grown, old, count * size);
	}
	*cap = next;
	return grown;
}

// A growable span sink used by md_interpret to append draft spans directly into scratch without pre-allocating a
// worst-case per-line buffer.
typedef struct md_draft_sink
{
	dd_arena* arena;
	const uint8_t* source_base;
	md_span_draft* spans;
	size_t count;
	size_t cap;
	bool failed;
} md_draft_sink;

// The inline state of one run of text: which span is open, the emphasis, and where the next span starts.
typedef struct md_inline
{
	dd_string text;
	txt_md_span_slice spans;
	md_draft_sink* sink;
	size_t count;
	size_t start;
	bool bold;
	bool italic;
} md_inline;

static void md_draft_sink_push(md_draft_sink* sink, const dd_string text, const dd_string link, const uint32_t flags)
{
	if (sink->failed)
	{
		return;
	}
	md_span_draft* grown = md_grow(sink->arena, sink->spans, &sink->cap, sink->count, sizeof *grown, 8,
	                               sink->count + 1);
	if (grown == NULL)
	{
		sink->failed = true;
		return;
	}
	sink->spans = grown;
	md_span_draft* out = &sink->spans[sink->count++];
	out->text_off = text.p != NULL ? (size_t)(text.p - sink->source_base) : 0;
	out->text_len = text.len;
	out->link_len = link.len;
	out->link_off = link.len != 0 ? (size_t)(link.p - sink->source_base) : 0;
	out->flags = flags;
}

static void md_inline_push(md_inline* st, const dd_string text, const dd_string link, const bool code)
{
	if (st->sink != NULL)
	{
		const uint32_t flags = (st->bold ? MD_SPAN_BOLD : 0u) | (st->italic ? MD_SPAN_ITALIC : 0u) |
		                       (code ? MD_SPAN_CODE : 0u);
		md_draft_sink_push(st->sink, text, link, flags);
		++st->count;
		return;
	}
	LD_CHECK(st->count < st->spans.len);
	txt_md_span* span = &st->spans.p[st->count];
	span->text = text;
	span->link = link;
	span->bold = st->bold;
	span->italic = st->italic;
	span->code = code;
	++st->count;
}

static void md_inline_flush(md_inline* st, const size_t end)
{
	if (end > st->start)
	{
		const dd_string text = {st->text.p + st->start, end - st->start};
		md_inline_push(st, text, (dd_string){NULL, 0}, false);
	}
}

static void md_parse_inline_run(md_inline* st)
{
	const dd_string s = st->text;
	size_t i = 0;
	bool no_backtick = false;
	bool no_bracket = false;
	size_t cached_bracket = md_nowhere;
	bool no_paren = false;

	while (i < s.len)
	{
		// The backslash is dropped by ending the span before it and starting the next one at the character it protects.
		if (s.p[i] == '\\' && i + 1 < s.len && md_is_escapable(s.p[i + 1]))
		{
			md_inline_flush(st, i);
			st->start = i + 1;
			i += 2;
			continue;
		}

		if (s.p[i] == '*' && i + 1 < s.len && s.p[i + 1] == '*')
		{
			md_inline_flush(st, i);
			st->bold = !st->bold;
			i += 2;
			st->start = i;
			continue;
		}

		if (s.p[i] == '*')
		{
			md_inline_flush(st, i);
			st->italic = !st->italic;
			st->start = ++i;
			continue;
		}

		if (s.p[i] == '`' && !no_backtick)
		{
			bool found = false;
			const size_t close = md_find_byte(s, i + 1, '`', &found);
			if (found)
			{
				md_inline_flush(st, i);
				const dd_string code = {s.p + i + 1, close - i - 1};
				md_inline_push(st, code, (dd_string){NULL, 0}, true);
				i = close + 1;
				st->start = i;
				continue;
			}
			no_backtick = true;
		}

		if (s.p[i] == '[' && !no_bracket && !no_paren)
		{
			bool found_close = false;
			size_t close = 0;
			if (cached_bracket != md_nowhere && i < cached_bracket)
			{
				found_close = true;
				close = cached_bracket;
			}
			else
			{
				close = md_find_byte(s, i + 1, ']', &found_close);
				if (found_close)
				{
					cached_bracket = close;
				}
				else
				{
					no_bracket = true;
				}
			}

			if (found_close && close + 1 < s.len && s.p[close + 1] == '(')
			{
				bool found_paren = false;
				const size_t paren = md_find_byte(s, close + 2, ')', &found_paren);
				if (found_paren)
				{
					md_inline_flush(st, i);
					const dd_string label = {s.p + i + 1, close - i - 1};
					const dd_string target = {s.p + close + 2, paren - close - 2};
					md_inline_push(st, label, target, false);
					i = paren + 1;
					st->start = i;
					continue;
				}
				no_paren = true;
			}
		}

		// A bare web address, at the start of the line or after a space, an opening parenthesis or a '<'.
		const bool at_boundary = i == 0 || md_is_space(s.p[i - 1]) || s.p[i - 1] == '(' || s.p[i - 1] == '<';
		if (s.p[i] == 'h' && at_boundary && (md_has_prefix_at(s, i, "http://") || md_has_prefix_at(s, i, "https://")))
		{
			const size_t end = md_url_end(s, i);
			md_inline_flush(st, i);
			const dd_string url = {s.p + i, end - i};
			md_inline_push(st, url, url, false);
			i = end;
			st->start = i;
			continue;
		}

		++i;
	}

	md_inline_flush(st, s.len);
}

dd_status txt_md_parse_inline(const dd_string text, const txt_md_span_slice spans, size_t* count)
{
	LD_CHECK(count != NULL);
	*count = 0;
	if (spans.len < txt_md_spans_for_line(text.len))
	{
		return DD_TOO_SMALL;
	}
	md_inline st = {text, spans, NULL, 0, 0, false, false};
	md_parse_inline_run(&st);
	*count = st.count;
	return DD_OK;
}

typedef struct md_line_header
{
	txt_md_block kind;
	bool fence;
	bool code_body;
	bool inline_body;
	size_t content_start;
	dd_string body;
} md_line_header;

bool txt_md_line_is_fence(const dd_string text)
{
	size_t at = 0;
	while (at < text.len && (text.p[at] == ' ' || text.p[at] == '\t'))
	{
		++at;
	}
	return md_has_prefix_at(text, at, "```");
}

static md_line_header md_parse_line_header(dd_string text, bool* in_fence)
{
	md_line_header h = {TXT_MD_PARAGRAPH, false, false, false, 0, {NULL, 0}};

	if (text.len != 0 && text.p[text.len - 1] == '\r')
	{
		text.len -= 1;
	}

	size_t body_start = 0;
	size_t body_end = text.len;
	while (body_start < body_end && (text.p[body_start] == ' ' || text.p[body_start] == '\t'))
	{
		++body_start;
	}
	while (body_end > body_start && (text.p[body_end - 1] == ' ' || text.p[body_end - 1] == '\t'))
	{
		--body_end;
	}
	dd_string body = {text.p + body_start, body_end - body_start};

	if (txt_md_line_is_fence(body))
	{
		*in_fence = !*in_fence;
		h.fence = true;
		h.kind = TXT_MD_CODE;
		h.content_start = body_start;
		return h;
	}

	if (*in_fence)
	{
		h.kind = TXT_MD_CODE;
		h.code_body = text.len != 0;
		h.body = text;
		return h;
	}

	if (body.len == 0)
	{
		h.kind = TXT_MD_BLANK;
		h.content_start = text.len;
		return h;
	}

	if (md_is_rule(body))
	{
		h.kind = TXT_MD_RULE;
		h.content_start = body_start;
		return h;
	}

	size_t drop = 0;
	if (md_starts_with(body, "### "))
	{
		h.kind = TXT_MD_HEADING3;
		drop = 4;
	}
	else if (md_starts_with(body, "## "))
	{
		h.kind = TXT_MD_HEADING2;
		drop = 3;
	}
	else if (md_starts_with(body, "# "))
	{
		h.kind = TXT_MD_HEADING1;
		drop = 2;
	}
	else if (md_starts_with(body, "> "))
	{
		h.kind = TXT_MD_QUOTE;
		drop = 2;
	}
	else if (body.len == 1 && body.p[0] == '>')
	{
		h.kind = TXT_MD_QUOTE;
		drop = 1;
	}
	else if (md_starts_with(body, "- ") || md_starts_with(body, "* ") || md_starts_with(body, "+ "))
	{
		h.kind = TXT_MD_BULLET;
		drop = 2;
	}
	else if (md_ordered_marker(body) > 0)
	{
		h.kind = TXT_MD_NUMBERED;
		drop = md_ordered_marker(body);
	}

	body.p += drop;
	body.len -= drop;
	body_start += drop;
	h.content_start = body_start;
	h.inline_body = true;
	h.body = body;
	return h;
}

dd_status txt_md_parse_source_line(dd_string text, bool* in_fence, const txt_md_span_slice spans,
                                   txt_md_source_line* out)
{
	LD_CHECK(in_fence != NULL && out != NULL);
	if (spans.len < txt_md_spans_for_line(text.len))
	{
		return DD_TOO_SMALL;
	}

	const md_line_header h = md_parse_line_header(text, in_fence);
	out->kind = h.kind;
	out->fence = h.fence;
	out->content_start = h.content_start;
	out->span_count = 0;

	if (h.code_body)
	{
		const txt_md_span code = {h.body, {NULL, 0}, false, false, true};
		spans.p[0] = code;
		out->span_count = 1;
		return DD_OK;
	}
	if (h.inline_body)
	{
		md_inline st = {h.body, spans, NULL, 0, 0, false, false};
		md_parse_inline_run(&st);
		out->span_count = st.count;
	}
	return DD_OK;
}

// ---- Packed documents --------------------------------------------------------------------------------------------

static void md_layout(dd_packer* p, const void* draft_ptr)
{
	const md_draft* draft = (const md_draft*)draft_ptr;
	const dd_ref root_ref = dd_pack_space(p, sizeof(txt_md_document), 8);
	const dd_ref text_ref = dd_pack_string(p, draft->source);
	const dd_span lines_span = dd_pack_array(p, draft->line_count, sizeof(md_line_rec), 4);
	const dd_span spans_span = dd_pack_array(p, draft->span_count, sizeof(md_span_rec), 4);
	txt_md_document* root = (txt_md_document*)dd_packer_at(p, root_ref);
	if (root == NULL)
	{
		return;
	}
	md_line_rec* lines = (md_line_rec*)dd_packer_records(p, lines_span);
	md_span_rec* spans = (md_span_rec*)dd_packer_records(p, spans_span);

	root->lines = lines_span;
	root->spans = spans_span;
	root->source = text_ref;

	for (size_t i = 0; i < draft->line_count; ++i)
	{
		const md_line_draft* line = &draft->lines[i];
		lines[i].kind = (uint32_t)line->kind;
		lines[i].span_first = (uint32_t)line->span_first;
		lines[i].span_count = (uint32_t)line->span_count;
		lines[i].zero = 0;
	}

	for (size_t i = 0; i < draft->span_count; ++i)
	{
		const md_span_draft* span = &draft->spans[i];
		spans[i].text.off = text_ref.off + (uint32_t)span->text_off;
		spans[i].text.len = (uint32_t)span->text_len;
		if (span->link_len != 0)
		{
			spans[i].link.off = text_ref.off + (uint32_t)span->link_off;
			spans[i].link.len = (uint32_t)span->link_len;
		}
		else
		{
			spans[i].link.off = 0;
			spans[i].link.len = 0;
		}
		spans[i].flags = span->flags;
		spans[i].zero = 0;
	}
}

// Interprets source into a draft in scratch: the lines the parser keeps, and their spans, as offsets into source.
static dd_status md_interpret(const dd_string source, dd_arena* scratch, md_draft* draft)
{
	md_line_draft* lines = NULL;
	size_t line_cap = 0;
	size_t line_count = 0;
	md_draft_sink sink = {scratch, source.p, NULL, 0, 0, false};

	bool in_fence = false;
	bool prev_blank = true; /* drops leading blank lines */
	size_t pos = 0;

	while (pos <= source.len)
	{
		size_t eol = pos;
		while (eol < source.len && source.p[eol] != '\n')
		{
			++eol;
		}
		const bool found = eol < source.len;
		const dd_string raw = {source.p + pos, eol - pos};
		pos = found ? eol + 1 : source.len + 1;

		const md_line_header h = md_parse_line_header(raw, &in_fence);
		if (h.fence)
		{
			continue; /* the fence itself is punctuation, not content */
		}
		if (h.kind == TXT_MD_BLANK && prev_blank)
		{
			continue; /* one blank separates; more add nothing */
		}

		md_line_draft* grown_lines = md_grow(scratch, lines, &line_cap, line_count, sizeof *lines, 8, line_count + 1);
		if (grown_lines == NULL)
		{
			return DD_NO_MEMORY;
		}
		lines = grown_lines;

		const size_t span_first = sink.count;
		if (h.code_body)
		{
			md_draft_sink_push(&sink, h.body, (dd_string){NULL, 0}, MD_SPAN_CODE);
		}
		else if (h.inline_body)
		{
			md_inline st = {h.body, {NULL, 0}, &sink, 0, 0, false, false};
			md_parse_inline_run(&st);
		}
		if (sink.failed)
		{
			return DD_NO_MEMORY;
		}

		md_line_draft* line = &lines[line_count++];
		line->kind = h.kind;
		line->span_first = span_first;
		line->span_count = sink.count - span_first;

		prev_blank = h.kind == TXT_MD_BLANK;
	}

	// Trailing blank lines add nothing.
	while (line_count > 0 && lines[line_count - 1].kind == TXT_MD_BLANK)
	{
		--line_count;
	}

	if (line_count > UINT32_MAX || sink.count > UINT32_MAX)
	{
		return DD_LIMIT;
	}

	draft->source = source;
	draft->lines = lines;
	draft->line_count = line_count;
	draft->spans = sink.spans;
	draft->span_count = sink.count;
	return DD_OK;
}

dd_status txt_md_parse(const dd_string source, dd_arena* scratch, dd_pack* pack, const txt_md_document** out)
{
	LD_CHECK(scratch != NULL && pack != NULL && out != NULL);
	if (source.len > UINT32_MAX)
	{
		return DD_TOO_LARGE;
	}

	const txt_arena_guard guard = txt_arena_save(scratch);
	md_draft draft;
	dd_status status = md_interpret(source, scratch, &draft);
	if (status == DD_OK)
	{
		const dd_block* block = NULL;
		status = dd_pack_make(md_layout, &draft, TXT_MD_MAGIC, TXT_MD_VERSION, pack, &block);
		if (status == DD_OK)
		{
			*out = (const txt_md_document*)block;
		}
	}
	txt_arena_restore(scratch, guard);
	return status;
}

static const txt_md_document* md_document(const txt_md_document* doc)
{
	LD_CHECK(doc != NULL);
	return doc;
}

size_t txt_md_line_count(const txt_md_document* doc)
{
	return md_document(doc)->lines.count;
}

static txt_md_block md_block_of(const uint32_t value)
{
	LD_CHECK(value <= (uint32_t)TXT_MD_RULE);
	return (txt_md_block)value;
}

txt_md_line txt_md_line_at(const txt_md_document* doc, const size_t index)
{
	const txt_md_document* root = md_document(doc);
	size_t count = 0;
	const md_line_rec* lines = (const md_line_rec*)dd_block_array(&root->block, root->lines, sizeof(md_line_rec), 4,
	                                                              &count);
	LD_CHECK(lines != NULL && index < count);
	const txt_md_line line = {md_block_of(lines[index].kind), lines[index].span_first, lines[index].span_count};
	return line;
}

size_t txt_md_span_count(const txt_md_document* doc)
{
	return md_document(doc)->spans.count;
}

static dd_string md_block_text(const dd_block* block, const dd_ref ref)
{
	const dd_view_u8 bytes = dd_block_bytes(block, ref);
	LD_CHECK(bytes.len == ref.len);
	return dd_string_of_bytes(bytes);
}

txt_md_span txt_md_span_at(const txt_md_document* doc, const size_t index)
{
	const txt_md_document* root = md_document(doc);
	size_t count = 0;
	const md_span_rec* spans = (const md_span_rec*)dd_block_array(&root->block, root->spans, sizeof(md_span_rec), 4,
	                                                              &count);
	LD_CHECK(spans != NULL && index < count);
	const md_span_rec* rec = &spans[index];
	txt_md_span span;
	span.text = md_block_text(&root->block, rec->text);
	span.link = rec->link.len != 0 ? md_block_text(&root->block, rec->link) : (dd_string){NULL, 0};
	span.bold = (rec->flags & MD_SPAN_BOLD) != 0;
	span.italic = (rec->flags & MD_SPAN_ITALIC) != 0;
	span.code = (rec->flags & MD_SPAN_CODE) != 0;
	return span;
}

dd_string txt_md_source(const txt_md_document* doc)
{
	const txt_md_document* root = md_document(doc);
	if (root->source.len == 0)
	{
		const dd_ref nul = {root->source.off, 1};
		const dd_view_u8 b = dd_block_bytes(&root->block, nul);
		LD_CHECK(b.len == 1 && b.p[0] == 0);
		return ld_string_make(b.p, 0);
	}
	const dd_string text = dd_block_string(&root->block, root->source);
	LD_CHECK(text.p != NULL);
	return text;
}

// ---- Escaping ----------------------------------------------------------------------------------------------------

// Writes the escaped text into out while it fits. total returns the bytes it makes, trailing spaces included, and the
// return value the bytes kept, without the spaces that end the text.
static size_t md_escape_into(const dd_string text, const dd_slice_u8 out, size_t* total)
{
	size_t len = 0;
	size_t trailing = 0;
	uint8_t last = 0;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		uint8_t emit[2];
		size_t n = 0;
		if (c < ' ')
		{
			// A control character is a space, unless the text would start or repeat one.
			if (len == 0 || last == ' ')
			{
				continue;
			}
			emit[n++] = ' ';
		}
		else
		{
			if (c == '*' || c == '`' || c == '[' || c == '\\')
			{
				emit[n++] = '\\';
			}
			emit[n++] = c;
		}
		for (size_t k = 0; k < n; ++k)
		{
			if (len < out.len)
			{
				out.p[len] = emit[k];
			}
			++len;
			trailing = emit[k] == ' ' ? trailing + 1 : 0;
			last = emit[k];
		}
	}
	*total = len;
	return len - trailing;
}

dd_status txt_md_escape(const dd_string text, const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(len != NULL);
	size_t total = 0;
	const size_t kept = md_escape_into(text, dd_slice_u8_make(NULL, 0), &total);
	*len = kept;
	if (kept > out.len)
	{
		return DD_TOO_SMALL;
	}
	(void)md_escape_into(text, dd_slice_u8_make(out.p, kept), &total);
	return DD_OK;
}

// ---- HTML to Markdown ----------------------------------------------------------------------------------------------

// A growable byte string in the caller's arena. Growing copies into a doubled block and leaves the old one in the
// arena; a failure is sticky, and the caller checks it once at the end.
typedef struct md_buf
{
	dd_arena* arena;
	uint8_t* p;
	size_t len;
	size_t cap;
	bool failed;
} md_buf;

static void md_buf_reserve(md_buf* b, const size_t extra)
{
	if (b->failed)
	{
		return;
	}
	size_t need = 0;
	if (!dd_add_size(b->len, extra, &need))
	{
		b->failed = true;
		return;
	}
	if (need <= b->cap)
	{
		return;
	}
	size_t cap = b->cap * 2;
	if (cap < need)
	{
		cap = need;
	}
	if (cap < 64)
	{
		cap = 64;
	}
	uint8_t* p = dd_arena_alloc_uninit(b->arena, cap, 1);
	if (p == NULL)
	{
		b->failed = true;
		return;
	}
	if (b->len != 0)
	{
		memcpy(p, b->p, b->len);
	}
	b->p = p;
	b->cap = cap;
}

static void md_buf_put(md_buf* b, const uint8_t* s, const size_t n)
{
	md_buf_reserve(b, n);
	if (b->failed || n == 0)
	{
		return;
	}
	LD_CHECK(b->p != NULL);
	memcpy(b->p + b->len, s, n);
	b->len += n;
}

static void md_buf_byte(md_buf* b, const uint8_t c)
{
	md_buf_reserve(b, 1);
	if (b->failed)
	{
		return;
	}
	LD_CHECK(b->p != NULL);
	b->p[b->len++] = c;
}

static void md_buf_str(md_buf* b, const char* s)
{
	md_buf_put(b, (const uint8_t*)s, strlen(s));
}

// Appends the UTF-8 of a code point as a reader sees it: a surrogate or a value past U+10FFFF is U+FFFD.
static void md_buf_code_point(md_buf* b, uint32_t cp)
{
	if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu))
	{
		cp = 0xFFFDu;
	}
	uint8_t bytes[4];
	const size_t n = txt_utf8_encode(cp, (dd_slice_u8){bytes, sizeof bytes});
	LD_CHECK(n != 0);
	md_buf_put(b, bytes, n);
}

static int32_t md_hex_digit(const uint8_t c)
{
	if (c >= '0' && c <= '9')
	{
		return c - '0';
	}
	if (c >= 'a' && c <= 'f')
	{
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F')
	{
		return c - 'A' + 10;
	}
	return -1;
}

typedef struct md_named_entity
{
	const char* name;
	const char* value;
} md_named_entity;

static const md_named_entity md_entities[] = {
	{"amp", "&"},
	{"lt", "<"},
	{"gt", ">"},
	{"quot", "\""},
	{"apos", "'"},
	{"nbsp", " "},
	{"ndash", "\xe2\x80\x93"},
	{"mdash", "\xe2\x80\x94"},
	{"hellip", "\xe2\x80\xa6"},
	{"lsquo", "\xe2\x80\x98"},
	{"rsquo", "\xe2\x80\x99"},
	{"ldquo", "\xe2\x80\x9c"},
	{"rdquo", "\xe2\x80\x9d"},
	{"bull", "\xe2\x80\xa2"},
	{"middot", "\xc2\xb7"},
	{"copy", "\xc2\xa9"},
	{"reg", "\xc2\xae"},
	{"trade", "\xe2\x84\xa2"},
};

// Decodes an entity's name - "amp", "#38" or "#x26" - into sink. A name it does not know appends nothing.
static bool md_decode_entity(const dd_string name, md_buf* sink)
{
	if (name.len == 0)
	{
		return false;
	}

	if (name.p[0] == '#')
	{
		size_t i = 1;
		uint32_t base = 10;
		if (i < name.len && (name.p[i] == 'x' || name.p[i] == 'X'))
		{
			base = 16;
			++i;
		}
		if (i >= name.len)
		{
			return false;
		}

		uint32_t cp = 0;
		for (; i < name.len; ++i)
		{
			const int32_t d = md_hex_digit(name.p[i]);
			if (d < 0 || (uint32_t)d >= base)
			{
				return false;
			}
			cp = cp * base + (uint32_t)d;
			if (cp > 0x10FFFFu)
			{
				return false;
			}
		}
		md_buf_code_point(sink, cp);
		return true;
	}

	for (size_t k = 0; k < sizeof md_entities / sizeof md_entities[0]; ++k)
	{
		if (name.len == strlen(md_entities[k].name) && memcmp(name.p, md_entities[k].name, name.len) == 0)
		{
			md_buf_str(sink, md_entities[k].value);
			return true;
		}
	}
	return false;
}

// The value of name="..." (or an unquoted token) inside a tag's attributes, with its entities decoded. Empty when the
// attribute is not there.
static dd_string md_attribute(const dd_string attrs, const char* name, dd_arena* arena, md_buf* value)
{
	const size_t nlen = strlen(name);
	const dd_string empty = {NULL, 0};

	for (size_t i = 0; i + nlen <= attrs.len; ++i)
	{
		if (!md_iequal_n(attrs.p + i, name, nlen))
		{
			continue;
		}
		if (i > 0 && !md_is_space(attrs.p[i - 1]))
		{
			continue;
		}

		size_t j = i + nlen;
		while (j < attrs.len && md_is_space(attrs.p[j]))
		{
			++j;
		}
		if (j >= attrs.len || attrs.p[j] != '=')
		{
			continue;
		}
		++j;
		while (j < attrs.len && md_is_space(attrs.p[j]))
		{
			++j;
		}
		if (j >= attrs.len)
		{
			return empty;
		}

		dd_string raw;
		if (attrs.p[j] == '"' || attrs.p[j] == '\'')
		{
			bool found = false;
			const size_t end = md_find_byte(attrs, j + 1, attrs.p[j], &found);
			if (!found)
			{
				return empty;
			}
			raw = (dd_string){attrs.p + j + 1, end - j - 1};
		}
		else
		{
			size_t end = j;
			while (end < attrs.len && !md_is_space(attrs.p[end]) && attrs.p[end] != '>')
			{
				++end;
			}
			raw = (dd_string){attrs.p + j, end - j};
		}

		value->arena = arena;
		value->len = 0;
		// Attribute values carry entities too - &amp; is common in query strings.
		for (size_t k = 0; k < raw.len;)
		{
			if (raw.p[k] == '&')
			{
				bool found = false;
				const size_t limit = raw.len - k > 11 ? k + 11 : raw.len;
				const size_t semi = md_find_byte_limit(raw, k + 1, limit, ';', &found);
				if (found && semi - k <= 10)
				{
					const dd_string name_text = {raw.p + k + 1, semi - k - 1};
					if (md_decode_entity(name_text, value))
					{
						k = semi + 1;
						continue;
					}
				}
			}
			md_buf_byte(value, raw.p[k++]);
		}
		if (value->failed)
		{
			return empty;
		}
		return (dd_string){value->p, value->len};
	}
	return empty;
}

// The URL with the whitespace taken out: mailers fold long values across lines, and no URL wants it.
static dd_string md_clean_url(const dd_string url, dd_arena* arena, md_buf* out)
{
	out->arena = arena;
	out->len = 0;
	for (size_t i = 0; i < url.len; ++i)
	{
		if (url.p[i] > ' ')
		{
			md_buf_byte(out, url.p[i]);
		}
	}
	if (out->failed)
	{
		return (dd_string){NULL, 0};
	}
	return (dd_string){out->p, out->len};
}

// The state of the reducer: its output, the element each of bold, italic and link is inside, and the line's state.
typedef struct md_html
{
	dd_arena* arena;
	md_buf out;
	md_buf body;
	md_buf tmp;
	md_buf attr;
	md_buf url;
	size_t bold_pos;
	size_t bold_before;
	int32_t bold_newlines;
	bool bold_space;
	size_t italic_pos;
	size_t italic_before;
	int32_t italic_newlines;
	bool italic_space;
	size_t link_pos;
	size_t link_before;
	int32_t link_newlines;
	bool link_space;
	dd_string href;
	int32_t quote_depth;
	bool pre;
	bool space_pending;
	int32_t newlines;
} md_html;

typedef enum md_mark_kind
{
	MD_MARK_BOLD,
	MD_MARK_ITALIC,
	MD_MARK_LINK,
} md_mark_kind;

static size_t* md_mark_pos(md_html* h, const md_mark_kind kind)
{
	return kind == MD_MARK_BOLD ? &h->bold_pos : (kind == MD_MARK_ITALIC ? &h->italic_pos : &h->link_pos);
}

static size_t* md_mark_before(md_html* h, const md_mark_kind kind)
{
	return kind == MD_MARK_BOLD ? &h->bold_before : (kind == MD_MARK_ITALIC ? &h->italic_before : &h->link_before);
}

static int32_t* md_mark_newlines(md_html* h, const md_mark_kind kind)
{
	return kind == MD_MARK_BOLD ? &h->bold_newlines
	                            : (kind == MD_MARK_ITALIC ? &h->italic_newlines : &h->link_newlines);
}

static bool* md_mark_space(md_html* h, const md_mark_kind kind)
{
	return kind == MD_MARK_BOLD ? &h->bold_space : (kind == MD_MARK_ITALIC ? &h->italic_space : &h->link_space);
}

static bool md_html_ends_open(const md_html* h)
{
	return h->out.len == 0 || h->out.p[h->out.len - 1] == ' ' || h->out.p[h->out.len - 1] == '\n';
}

// Everything visible goes through here, so a pending space and the quote prefix are each applied exactly once per line.
static void md_html_open_line(md_html* h)
{
	if (h->newlines > 0)
	{
		h->space_pending = false;
		if (h->quote_depth > 0)
		{
			md_buf_str(&h->out, "> ");
		}
	}
	if (h->space_pending)
	{
		if (!md_html_ends_open(h))
		{
			md_buf_byte(&h->out, ' ');
		}
		h->space_pending = false;
	}
	h->newlines = 0;
}

// Message text must never be able to invent markup of its own.
static void md_html_put_text(md_html* h, const uint8_t c)
{
	md_html_open_line(h);
	if (!h->pre && (c == '*' || c == '`' || c == '[' || c == '\\'))
	{
		md_buf_byte(&h->out, '\\');
	}
	md_buf_byte(&h->out, c);
}

static void md_html_marker(md_html* h, const char* text)
{
	md_html_open_line(h);
	md_buf_str(&h->out, text);
}

static void md_html_newline(md_html* h, const int32_t count)
{
	h->space_pending = false;
	while (h->newlines < count)
	{
		md_buf_byte(&h->out, '\n');
		++h->newlines;
	}
}

static void md_html_emit_char(md_html* h, const uint8_t c)
{
	if (md_is_space(c) && !h->pre)
	{
		h->space_pending = true;
		return;
	}
	if (h->pre && c == '\r')
	{
		return;
	}
	if (h->pre && c == '\n')
	{
		h->space_pending = false;
		md_buf_byte(&h->out, '\n');
		++h->newlines;
		return;
	}
	md_html_put_text(h, c);
}

// Opens an element at the current end of the output, unless the same element is already open in itself.
static void md_html_open_mark(md_html* h, const md_mark_kind kind, const char* text)
{
	if (*md_mark_pos(h, kind) != md_nowhere)
	{
		return;
	}
	*md_mark_before(h, kind) = h->out.len;
	*md_mark_newlines(h, kind) = h->newlines;
	*md_mark_space(h, kind) = h->space_pending;
	md_html_open_line(h);
	*md_mark_pos(h, kind) = h->out.len;
	md_buf_str(&h->out, text);
}

// The text an element holds, with the whitespace that markdown would not tolerate inside its markers moved back out:
// copied into h->body, with leading and trailing reporting what was moved. An element that holds nothing has an empty
// body.
static void md_html_take_body(md_html* h, const size_t marker_pos, const size_t marker_len, bool* leading,
                              bool* trailing)
{
	h->body.len = 0;
	*leading = false;
	*trailing = false;
	const size_t from = marker_pos + marker_len;
	if (from > h->out.len)
	{
		return;
	}

	size_t b = from;
	size_t e = h->out.len;
	while (b < e && md_is_space(h->out.p[b]))
	{
		++b;
	}
	while (e > b && md_is_space(h->out.p[e - 1]))
	{
		--e;
	}
	*leading = b > from;
	*trailing = e < h->out.len;
	md_buf_put(&h->body, h->out.p + b, e - b);
}

// The output cut back to len, which is never longer than it is.
static void md_html_truncate(md_html* h, const size_t len)
{
	if (len < h->out.len)
	{
		h->out.len = len;
	}
}

static void md_html_close_link(md_html* h);
static void md_html_close_mark(md_html* h, md_mark_kind kind, const char* text);

// Markdown cannot cross its markers, so the elements opened inside the one at pos close with it, innermost first; their
// end tags, when they come, close nothing. Each keeps its text.
static void md_html_close_inner(md_html* h, const size_t pos)
{
	for (;;)
	{
		md_mark_kind inner = MD_MARK_BOLD;
		size_t inner_pos = pos;
		for (int32_t i = MD_MARK_BOLD; i <= MD_MARK_LINK; ++i)
		{
			const md_mark_kind k = (md_mark_kind)i;
			const size_t p = *md_mark_pos(h, k);
			if (p != md_nowhere && p > inner_pos)
			{
				inner = k;
				inner_pos = p;
			}
		}
		if (inner_pos == pos)
		{
			return;
		}
		if (inner == MD_MARK_LINK)
		{
			md_html_close_link(h);
		}
		else
		{
			md_html_close_mark(h, inner, inner == MD_MARK_BOLD ? "**" : "*");
		}
	}
}

static void md_html_close_mark(md_html* h, const md_mark_kind kind, const char* text)
{
	const size_t pos = *md_mark_pos(h, kind);
	if (pos == md_nowhere)
	{
		return;
	}
	md_html_close_inner(h, pos);

	bool leading = false;
	bool trailing = false;
	md_html_take_body(h, pos, strlen(text), &leading, &trailing);

	if (h->body.len == 0)
	{
		md_html_truncate(h, *md_mark_before(h, kind));
		h->newlines = *md_mark_newlines(h, kind);
		h->space_pending = *md_mark_space(h, kind);
	}
	else
	{
		md_html_truncate(h, pos);
		if (leading && !md_html_ends_open(h))
		{
			md_buf_byte(&h->out, ' ');
		}
		md_buf_str(&h->out, text);
		md_buf_put(&h->out, h->body.p, h->body.len);
		md_buf_str(&h->out, text);
		h->newlines = 0;
		if (trailing)
		{
			h->space_pending = true;
		}
	}
	*md_mark_pos(h, kind) = md_nowhere;
}

static void md_html_close_link(md_html* h)
{
	if (h->link_pos == md_nowhere)
	{
		return;
	}
	md_html_close_inner(h, h->link_pos);

	bool leading = false;
	bool trailing = false;
	md_html_take_body(h, h->link_pos, 1, &leading, &trailing);

	md_html_truncate(h, h->link_pos);
	if (leading && !md_html_ends_open(h))
	{
		md_buf_byte(&h->out, ' ');
	}
	md_buf_byte(&h->out, '[');
	// An image-only anchor still needs a label, so the target stands in for one.
	if (h->body.len == 0)
	{
		md_buf_put(&h->out, h->href.p, h->href.len);
	}
	else
	{
		md_buf_put(&h->out, h->body.p, h->body.len);
	}
	md_buf_str(&h->out, "](");
	md_buf_put(&h->out, h->href.p, h->href.len);
	md_buf_byte(&h->out, ')');
	h->newlines = 0;
	if (trailing)
	{
		h->space_pending = true;
	}
	h->link_pos = md_nowhere;
	h->href = (dd_string){NULL, 0};
}

// Whether the end tag for name begins at offset at: "</" and the name, in any ASCII case.
static bool md_is_end_tag_at(const dd_string html, const size_t at, const dd_string name)
{
	return html.p[at] == '<' && html.p[at + 1] == '/' && md_iequal_n(html.p + at + 2, (const char*)name.p, name.len);
}

dd_status txt_html_to_markdown(const dd_string html, dd_arena* scratch, const dd_slice_u8 out, size_t* len)
{
	LD_CHECK(scratch != NULL && len != NULL);
	const txt_arena_guard guard = txt_arena_save(scratch);
	dd_arena* arena = scratch;

	md_html h;
	memset(&h, 0, sizeof h);
	h.arena = arena;
	h.out.arena = arena;
	h.body.arena = arena;
	h.tmp.arena = arena;
	h.attr.arena = arena;
	h.url.arena = arena;
	h.bold_pos = md_nowhere;
	h.italic_pos = md_nowhere;
	h.link_pos = md_nowhere;
	h.newlines = 2; /* suppresses leading blank lines */

	size_t i = 0;
	while (i < html.len)
	{
		const uint8_t c = html.p[i];

		if (c == '<')
		{
			if (md_has_prefix_at(html, i, "<!--"))
			{
				bool found = false;
				const size_t end = md_find_literal(html, i + 4, "-->", &found);
				if (!found)
				{
					break;
				}
				i = end + 3;
				continue;
			}

			// A '>' inside a quoted attribute value does not end the tag.
			size_t scan = i + 1;
			uint8_t quoted = 0;
			while (scan < html.len)
			{
				const uint8_t t = html.p[scan];
				if (quoted != 0)
				{
					if (t == quoted)
					{
						quoted = 0;
					}
				}
				else if (t == '"' || t == '\'')
				{
					quoted = t;
				}
				else if (t == '>')
				{
					break;
				}
				++scan;
			}
			if (scan >= html.len)
			{
				break;
			}

			dd_string tag = {html.p + i + 1, scan - i - 1};
			i = scan + 1;

			if (tag.len != 0 && (tag.p[0] == '!' || tag.p[0] == '?'))
			{
				continue;
			}

			const bool closing = tag.len != 0 && tag.p[0] == '/';
			if (closing)
			{
				tag.p += 1;
				tag.len -= 1;
			}

			size_t n = 0;
			while (n < tag.len && !md_is_space(tag.p[n]) && tag.p[n] != '/')
			{
				++n;
			}
			const dd_string name = {tag.p, n};
			const dd_string attrs = {tag.p + n, tag.len - n};

			// Script and style bodies are not text; skip to the matching close.
			if (!closing && (md_iequals(name, "script") || md_iequals(name, "style") || md_iequals(name, "head")))
			{
				size_t at = i;
				while (at + 2 + name.len <= html.len && !md_is_end_tag_at(html, at, name))
				{
					++at;
				}
				if (at + 2 + name.len > html.len)
				{
					break;
				}
				bool found = false;
				const size_t close = md_find_byte(html, at, '>', &found);
				i = found ? close + 1 : html.len;
				continue;
			}

			if (md_iequals(name, "br"))
			{
				if (h.pre)
				{
					md_buf_byte(&h.out, '\n');
					++h.newlines;
					h.space_pending = false;
				}
				else
				{
					md_html_newline(&h, 1);
				}
			}
			else if (md_iequals(name, "hr"))
			{
				md_html_newline(&h, 1);
				md_html_marker(&h, "---");
				md_html_newline(&h, 1);
			}
			else if (md_iequals(name, "img"))
			{
				if (!closing)
				{
					const dd_string alt = md_attribute(attrs, "alt", arena, &h.attr);
					for (size_t k = 0; k < alt.len; ++k)
					{
						md_html_emit_char(&h, alt.p[k]);
					}
				}
			}
			else if (md_iequals(name, "li"))
			{
				md_html_newline(&h, 1);
				if (!closing)
				{
					md_html_marker(&h, "- ");
				}
			}
			else if (name.len == 2 && md_lower(name.p[0]) == 'h' && name.p[1] >= '1' && name.p[1] <= '6')
			{
				md_html_newline(&h, 2);
				if (!closing)
				{
					md_html_marker(&h, name.p[1] == '1' ? "# " : (name.p[1] == '2' ? "## " : "### "));
				}
			}
			else if (md_iequals(name, "pre"))
			{
				md_html_newline(&h, closing ? 1 : 2);
				h.pre = !closing;
				md_html_marker(&h, "```");
				md_html_newline(&h, closing ? 2 : 1);
			}
			else if (md_iequals(name, "blockquote"))
			{
				md_html_newline(&h, 2);
				if (closing)
				{
					if (h.quote_depth > 0)
					{
						--h.quote_depth;
					}
				}
				else
				{
					++h.quote_depth;
				}
			}
			else if (md_iequals(name, "p") || md_iequals(name, "div") || md_iequals(name, "ul") ||
			         md_iequals(name, "ol") || md_iequals(name, "table") || md_iequals(name, "section") ||
			         md_iequals(name, "article") || md_iequals(name, "body") || md_iequals(name, "form"))
			{
				md_html_newline(&h, 2);
			}
			else if (md_iequals(name, "tr") || md_iequals(name, "td") || md_iequals(name, "th"))
			{
				md_html_newline(&h, 1);
			}
			else if (md_iequals(name, "b") || md_iequals(name, "strong"))
			{
				if (closing)
				{
					md_html_close_mark(&h, MD_MARK_BOLD, "**");
				}
				else
				{
					md_html_open_mark(&h, MD_MARK_BOLD, "**");
				}
			}
			else if (md_iequals(name, "i") || md_iequals(name, "em"))
			{
				if (closing)
				{
					md_html_close_mark(&h, MD_MARK_ITALIC, "*");
				}
				else
				{
					md_html_open_mark(&h, MD_MARK_ITALIC, "*");
				}
			}
			else if (md_iequals(name, "a"))
			{
				if (closing)
				{
					md_html_close_link(&h);
				}
				else if (h.link_pos == md_nowhere)
				{
					// The target keeps its own reusable buffer: entity decoding reuses h.tmp while the link is open.
					const dd_string raw_href = md_attribute(attrs, "href", arena, &h.attr);
					h.href = md_clean_url(raw_href, arena, &h.url);
					// A ')' would end the markdown link early; a scheme we will not open must not look clickable.
					bool has_paren = false;
					for (size_t k = 0; k < h.href.len && !has_paren; ++k)
					{
						has_paren = h.href.p[k] == ')';
					}
					const bool web = h.href.len >= 7 && (md_iequal_n(h.href.p, "http://", 7) ||
					                                     (h.href.len >= 8 && md_iequal_n(h.href.p, "https://", 8)));
					if (web && !has_paren)
					{
						md_html_open_mark(&h, MD_MARK_LINK, "[");
					}
					else
					{
						h.href = (dd_string){NULL, 0};
					}
				}
			}
			continue;
		}

		if (c == '&')
		{
			bool found = false;
			const size_t limit = html.len - i > 11 ? i + 11 : html.len;
			const size_t semi = md_find_byte_limit(html, i + 1, limit, ';', &found);
			if (found && semi - i <= 10)
			{
				h.tmp.arena = arena;
				h.tmp.len = 0;
				const dd_string name = {html.p + i + 1, semi - i - 1};
				if (md_decode_entity(name, &h.tmp))
				{
					for (size_t k = 0; k < h.tmp.len; ++k)
					{
						md_html_emit_char(&h, h.tmp.p[k]);
					}
					i = semi + 1;
					continue;
				}
			}
		}

		md_html_emit_char(&h, c);
		++i;
	}

	md_html_close_mark(&h, MD_MARK_ITALIC, "*");
	md_html_close_mark(&h, MD_MARK_BOLD, "**");
	md_html_close_link(&h);

	dd_status status = DD_OK;
	if ((!guard.failed && scratch->failed) || h.out.failed || h.body.failed || h.tmp.failed || h.attr.failed ||
	    h.url.failed)
	{
		status = DD_NO_MEMORY;
	}
	else
	{
		*len = h.out.len;
		if (h.out.len > out.len)
		{
			status = DD_TOO_SMALL;
		}
		else if (h.out.len != 0)
		{
			memcpy(out.p, h.out.p, h.out.len);
		}
	}
	txt_arena_restore(scratch, guard);
	return status;
}

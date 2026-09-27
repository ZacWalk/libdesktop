// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Markdown source-line and inline span parsing.

#include "libdesktop/text/markdown.h"
#include "txt_internal.h"

#include <string.h>

static const size_t md_nowhere = SIZE_MAX;

static bool md_is_space(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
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

// The first occurrence of ch from start on, if any.
static size_t md_find_byte(const dd_string text, const size_t start, const uint8_t ch, bool* found)
{
	*found = false;
	for (size_t i = start; i < text.len; ++i)
	{
		if (text.p[i] == ch)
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

// The inline state of one run of text: which span is open, the emphasis, and where the next span starts.
typedef struct md_inline
{
	dd_string text;
	txt_md_span_slice spans;
	size_t count;
	size_t start;
	bool bold;
	bool italic;
	size_t bracket;  // the ']' found last, or md_nowhere
	bool no_bracket; // no ']' or no ')' is left, so a link cannot follow
	bool no_paren;
} md_inline;

static void md_inline_push(md_inline* st, const dd_string text, const dd_string link, const bool code)
{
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

// The first ch from start on. Once there is none, *none says so, so no later place searches again.
static bool md_find_close(const dd_string text, const size_t start, const uint8_t ch, bool* none, size_t* at)
{
	bool found = false;
	if (!*none)
	{
		*at = md_find_byte(text, start, ch, &found);
		*none = !found;
	}
	return found;
}

// The target in the parentheses that open at open, without a title after it, and where they end.
static bool md_target_at(const dd_string s, const size_t open, bool* none, dd_string* target, size_t* end)
{
	size_t paren = 0;
	if (open >= s.len || s.p[open] != '(' || !md_find_close(s, open + 1, ')', none, &paren))
	{
		return false;
	}
	size_t last = open + 1;
	while (last < paren && !md_is_space(s.p[last]))
	{
		++last;
	}
	*target = (dd_string){s.p + open + 1, last - open - 1};
	*end = paren + 1;
	return true;
}

// The [label](target) whose bracket is at open.
static bool md_link_at(md_inline* st, const size_t open, dd_string* label, dd_string* target, size_t* end)
{
	const dd_string s = st->text;
	if (st->no_paren)
	{
		return false;
	}
	if (st->bracket == md_nowhere || st->bracket <= open)
	{
		size_t close = 0;
		if (!md_find_close(s, open + 1, ']', &st->no_bracket, &close))
		{
			return false;
		}
		st->bracket = close;
	}
	*label = (dd_string){s.p + open + 1, st->bracket - open - 1};
	return md_target_at(s, st->bracket + 1, &st->no_paren, target, end);
}

// A link, or an image, which shows as its description and links to its file; an image within a link shows as its
// description and links where the link does.
static bool md_link_or_image(md_inline* st, const size_t at, dd_string* label, dd_string* target, size_t* end)
{
	const dd_string s = st->text;
	const bool image = s.p[at] == '!';
	const bool nested = !image && at + 2 < s.len && s.p[at + 1] == '!' && s.p[at + 2] == '[';
	if (!image && !nested)
	{
		return md_link_at(st, at, label, target, end);
	}
	if (!md_link_at(st, image ? at + 1 : at + 2, label, target, end))
	{
		return false;
	}
	if (label->len == 0)
	{
		*label = *target;
	}
	bool none = false; // the image's own ')' comes before this search, so its answer is not the line's
	return image || (*end < s.len && s.p[*end] == ']' && md_target_at(s, *end + 1, &none, target, end));
}

static void md_parse_inline_run(md_inline* st)
{
	const dd_string s = st->text;
	size_t i = 0;
	bool no_backtick = false;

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

		if (s.p[i] == '[' || (s.p[i] == '!' && i + 1 < s.len && s.p[i + 1] == '['))
		{
			dd_string label;
			dd_string target;
			size_t end = 0;
			if (md_link_or_image(st, i, &label, &target, &end))
			{
				md_inline_flush(st, i);
				md_inline_push(st, label, target, false);
				i = end;
				st->start = i;
				continue;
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
	md_inline st = {.text = text, .spans = spans, .bracket = md_nowhere};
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
		md_inline st = {.text = h.body, .spans = spans, .bracket = md_nowhere};
		md_parse_inline_run(&st);
		out->span_count = st.count;
	}
	return DD_OK;
}

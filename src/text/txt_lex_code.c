// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the lexers of the compiled languages and Python: C, C++, Go, Rust, C#, Python.

#include "txt_lex_internal.h"

// A comment to the line's end. The line's end decides whether it carries on.
static bool lex_line_comment(txt_lexer* l, txt_token* t, const size_t start, const bool resumed)
{
	l->state |= LEX_LINE;
	return lex_emit_part(l, t, start, l->line_end, TXT_TOKEN_COMMENT, 0, resumed);
}

// "//" and "/*" at i.
static bool lex_slash_comment(txt_lexer* l, txt_token* t, const size_t i)
{
	return lex_at(l, i + 1) == '/' ? lex_line_comment(l, t, i, false) : txt_lex_block(l, t, i, i + 2, "*/", false);
}

static bool lex_starts_slash_comment(const txt_lexer* l, const size_t i)
{
	return lex_at(l, i) == '/' && (lex_at(l, i + 1) == '/' || lex_at(l, i + 1) == '*');
}

// How many of byte follow each other from i on.
static size_t lex_run(const txt_lexer* l, const size_t i, const uint8_t byte)
{
	size_t end = i;
	while (lex_at(l, end) == byte && end < l->line_end)
	{
		++end;
	}
	return end - i;
}

// ---------------------------------------------------------------- C and C++

enum
{
	LEX_DIRECTIVE_NAME = 1, // the directive's name comes next
	LEX_DIRECTIVE_PATH = 2, // an #include's path comes next
	LEX_DELIMITER_MAX = 16,
};

// The text of a raw string from i on, whose delimiter's hash is in the state.
static bool lex_raw_text(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	const uint64_t hash = lex_up(l);
	size_t end = l->line_end;
	while (i < l->line_end)
	{
		const uint8_t* at = memchr(l->text.p + i, ')', l->line_end - i);
		if (at == NULL)
		{
			break;
		}
		i = (size_t)(at - l->text.p) + 1;
		size_t quote = i;
		while (quote < l->line_end && quote - i <= LEX_DELIMITER_MAX && l->text.p[quote] != '"')
		{
			++quote;
		}
		if (lex_at(l, quote) == '"' && txt_lex_hash(l->text.p + i, quote - i) >> LEX_UP == hash)
		{
			end = quote + 1;
			lex_emit_part(l, t, start, end, TXT_TOKEN_STRING, 0, resumed);
			l->state &= LEX_FLAGS & ~(uint64_t)LEX_TEMPLATE;
			return true;
		}
	}
	return lex_emit_part(l, t, start, end, TXT_TOKEN_STRING, 0, resumed);
}

// A string or a character whose prefix, if any, is from start to quote.
static bool lex_c_quoted(txt_lexer* l, txt_token* t, const size_t start, const size_t quote)
{
	if (l->text.p[quote] == '\'')
	{
		return txt_lex_quoted(l, t, start, quote + 1, '\'', '\\', false, LEX_CHAR, TXT_TOKEN_CHARACTER, false);
	}
	if (l->language == TXT_LANG_CPP && quote > start && l->text.p[quote - 1] == 'R')
	{
		size_t open = quote + 1;
		while (open < l->line_end && open - quote <= LEX_DELIMITER_MAX + 1 && l->text.p[open] != '(' &&
		       l->text.p[open] != ')' && l->text.p[open] != '\\' && !lex_is_blank(l->text.p[open]))
		{
			++open;
		}
		if (lex_at(l, open) == '(')
		{
			lex_set_up(l, txt_lex_hash(l->text.p + quote + 1, open - quote - 1) >> LEX_UP);
			l->state |= LEX_TEMPLATE;
			return lex_raw_text(l, t, start, open + 1, false);
		}
	}
	return txt_lex_quoted(l, t, start, quote + 1, '"', '\\', false, LEX_STRING, TXT_TOKEN_STRING, false);
}

static bool lex_is_c_prefix(const txt_lexer* l, const size_t start, const size_t end)
{
	const uint8_t* p = l->text.p + start;
	const uint8_t quote = lex_at(l, end);
	size_t len = end - start;
	if (len > 3 || (quote != '"' && quote != '\''))
	{
		return false;
	}
	if (p[len - 1] == 'R')
	{
		--len;
		if (quote == '\'' || l->language != TXT_LANG_CPP)
		{
			return false;
		}
	}
	return len == 0 || (len == 1 && (p[0] == 'u' || p[0] == 'U' || p[0] == 'L')) ||
	       (len == 2 && p[0] == 'u' && p[1] == '8');
}

static bool lex_c_directive_word(txt_lexer* l, txt_token* t, const size_t start, const size_t end)
{
	l->directive = 0;
	lex_emit(l, t, start, end, TXT_TOKEN_WORD);
	if (lex_range_is(l, start, end, "include") || lex_range_is(l, start, end, "include_next") ||
	    lex_range_is(l, start, end, "import"))
	{
		l->directive = LEX_DIRECTIVE_PATH;
	}
	else if (lex_range_is(l, start, end, "error") || lex_range_is(l, start, end, "warning") ||
	         lex_range_is(l, start, end, "region") || lex_range_is(l, start, end, "endregion"))
	{
		l->state |= LEX_VALUE;
	}
	return true;
}

bool txt_lex_c(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_LINE)
	{
		return lex_line_comment(l, t, l->pos, true);
	}
	if (l->state & LEX_BLOCK)
	{
		return txt_lex_block(l, t, l->pos, l->pos, "*/", true);
	}
	if (l->state & LEX_TEMPLATE)
	{
		return lex_raw_text(l, t, l->pos, l->pos, true);
	}
	if (l->state & LEX_STRING)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '"', '\\', false, LEX_STRING, TXT_TOKEN_STRING, true);
	}
	if (l->state & LEX_CHAR)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '\'', '\\', false, LEX_CHAR, TXT_TOKEN_CHARACTER, true);
	}

	const size_t i = lex_skip_blanks(l, l->pos);
	const uint8_t c = lex_at(l, i);
	if (i == l->line_end || (c == '\\' && lex_skip_blanks(l, i + 1) == l->line_end))
	{
		return lex_line_done(l);
	}
	if ((l->state & LEX_VALUE) != 0)
	{
		return lex_emit(l, t, i, l->line_end, TXT_TOKEN_TEXT);
	}
	if (lex_starts_slash_comment(l, i))
	{
		return lex_slash_comment(l, t, i);
	}
	if (c == '#' && l->fresh && (l->state & LEX_DIRECTIVE) == 0)
	{
		l->state |= LEX_DIRECTIVE;
		l->directive = LEX_DIRECTIVE_NAME;
		return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
	}
	if (lex_is_word_start(c))
	{
		const size_t end = lex_word_end(l, i);
		if (l->directive == LEX_DIRECTIVE_NAME)
		{
			return lex_c_directive_word(l, t, i, end);
		}
		return lex_is_c_prefix(l, i, end) ? lex_c_quoted(l, t, i, end) : lex_emit(l, t, i, end, TXT_TOKEN_WORD);
	}
	if (c == '<' && l->directive == LEX_DIRECTIVE_PATH)
	{
		l->directive = 0;
		const size_t close = txt_lex_find(l, i, ">");
		return lex_emit(l, t, i, close == SIZE_MAX ? l->line_end : close + 1, TXT_TOKEN_STRING);
	}
	if (c == '"' || c == '\'')
	{
		return lex_c_quoted(l, t, i, i);
	}
	if (lex_starts_number(l, i))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	return lex_emit(l, t, i, txt_lex_punct_end(l, i), TXT_TOKEN_PUNCT);
}

void txt_lex_c_line_end(txt_lexer* l)
{
	if ((l->state & (LEX_BLOCK | LEX_TEMPLATE)) == 0 && l->state != 0 && !txt_lex_spliced(l))
	{
		l->state = 0;
	}
}

// ---------------------------------------------------------------- Go

bool txt_lex_go(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_BLOCK)
	{
		return txt_lex_block(l, t, l->pos, l->pos, "*/", true);
	}
	if (l->state & LEX_TEMPLATE)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '`', 0, false, LEX_TEMPLATE, TXT_TOKEN_STRING, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	if (lex_is_word_start(c))
	{
		return lex_emit(l, t, i, lex_word_end(l, i), TXT_TOKEN_WORD);
	}
	if (lex_starts_slash_comment(l, i))
	{
		return lex_slash_comment(l, t, i);
	}
	if (lex_starts_number(l, i))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	switch (c)
	{
	case '"': return txt_lex_quoted(l, t, i, i + 1, '"', '\\', false, LEX_STRING, TXT_TOKEN_STRING, false);
	case '\'': return txt_lex_quoted(l, t, i, i + 1, '\'', '\\', false, LEX_CHAR, TXT_TOKEN_CHARACTER, false);
	case '`': return txt_lex_quoted(l, t, i, i + 1, '`', 0, false, LEX_TEMPLATE, TXT_TOKEN_STRING, false);
	default: return lex_emit(l, t, i, txt_lex_punct_end(l, i), TXT_TOKEN_PUNCT);
	}
}

// ---------------------------------------------------------------- Rust

// A block comment, which nests: the state counts how deep, from 1.
static bool lex_rust_comment(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	uint64_t depth = lex_up(l);
	while (i < l->line_end && depth != 0)
	{
		if (lex_starts(l, i, "/*"))
		{
			++depth;
			i += 2;
		}
		else if (lex_starts(l, i, "*/"))
		{
			--depth;
			i += 2;
		}
		else
		{
			++i;
		}
	}
	lex_emit_part(l, t, start, i, TXT_TOKEN_COMMENT, 0, resumed);
	lex_set_up(l, depth);
	if (depth == 0)
	{
		l->state &= ~(uint64_t)LEX_BLOCK;
	}
	return true;
}

// The text of a raw string, which a quote and as many '#' as opened it close.
static bool lex_rust_raw(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	const size_t hashes = (size_t)lex_up(l);
	while (i < l->line_end)
	{
		if (l->text.p[i] == '"' && lex_run(l, i + 1, '#') >= hashes)
		{
			lex_emit_part(l, t, start, i + 1 + hashes, TXT_TOKEN_STRING, 0, resumed);
			l->state = 0;
			return true;
		}
		++i;
	}
	return lex_emit_part(l, t, start, l->line_end, TXT_TOKEN_STRING, 0, resumed);
}

// 'a' or 'a: a character, a lifetime, or a stray quote. start is the literal's, before a "b".
static bool lex_rust_quote(txt_lexer* l, txt_token* t, const size_t start, const size_t quote)
{
	size_t i = quote + 1;
	if (lex_at(l, i) == '\\')
	{
		bool closed = false;
		const size_t end = txt_lex_quote_end(l, i, '\'', '\\', false, &closed);
		lex_emit(l, t, start, end, TXT_TOKEN_CHARACTER);
		t->escape = '\\';
		return true;
	}
	if (i < l->line_end)
	{
		++i;
		while (i < l->line_end && (l->text.p[i] & 0xC0) == 0x80)
		{
			++i;
		}
		if (lex_at(l, i) == '\'')
		{
			return lex_emit(l, t, start, i + 1, TXT_TOKEN_CHARACTER);
		}
	}
	if (lex_is_word_start(lex_at(l, quote + 1)))
	{
		return lex_emit(l, t, start, lex_word_end(l, quote + 1), TXT_TOKEN_LABEL);
	}
	return lex_emit(l, t, start, quote + 1, TXT_TOKEN_PUNCT);
}

static bool lex_rust_word(txt_lexer* l, txt_token* t, const size_t i)
{
	const size_t end = lex_word_end(l, i);
	const uint8_t* p = l->text.p + i;
	const size_t len = end - i;
	const uint8_t next = lex_at(l, end);
	const bool cooked = len == 1 && (p[0] == 'b' || p[0] == 'c');
	const bool raw = (len == 1 && p[0] == 'r') || (len == 2 && (p[0] == 'b' || p[0] == 'c') && p[1] == 'r');
	if (cooked && next == '"')
	{
		return txt_lex_quoted(l, t, i, end + 1, '"', '\\', false, LEX_STRING, TXT_TOKEN_STRING, false);
	}
	if (cooked && p[0] == 'b' && next == '\'')
	{
		return lex_rust_quote(l, t, i, end);
	}
	if (raw && (next == '"' || next == '#'))
	{
		const size_t hashes = lex_run(l, end, '#');
		if (lex_at(l, end + hashes) == '"')
		{
			l->state = LEX_TEMPLATE;
			lex_set_up(l, hashes);
			return lex_rust_raw(l, t, i, end + hashes + 1, false);
		}
		if (len == 1 && hashes == 1 && lex_is_word_start(lex_at(l, end + 1)))
		{
			return lex_emit(l, t, i, lex_word_end(l, end + 1), TXT_TOKEN_WORD);
		}
	}
	return lex_emit(l, t, i, end, TXT_TOKEN_WORD);
}

bool txt_lex_rust(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_BLOCK)
	{
		return lex_rust_comment(l, t, l->pos, l->pos, true);
	}
	if (l->state & LEX_TEMPLATE)
	{
		return lex_rust_raw(l, t, l->pos, l->pos, true);
	}
	if (l->state & LEX_STRING)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '"', '\\', false, LEX_STRING, TXT_TOKEN_STRING, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	if (lex_is_word_start(c))
	{
		return lex_rust_word(l, t, i);
	}
	if (lex_starts(l, i, "//") || (i == 0 && lex_starts(l, i, "#!") && lex_at(l, lex_skip_blanks(l, i + 2)) != '['))
	{
		return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
	}
	if (lex_starts(l, i, "/*"))
	{
		l->state = LEX_BLOCK;
		lex_set_up(l, 1);
		return lex_rust_comment(l, t, i, i + 2, false);
	}
	if (c == '"')
	{
		return txt_lex_quoted(l, t, i, i + 1, '"', '\\', false, LEX_STRING, TXT_TOKEN_STRING, false);
	}
	if (c == '\'')
	{
		return lex_rust_quote(l, t, i, i);
	}
	if (lex_is_digit(c))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	return lex_emit(l, t, i, txt_lex_punct_end(l, i), TXT_TOKEN_PUNCT);
}

// ---------------------------------------------------------------- C#

// A string on the stack, in 14 bits. LEX_STRING says the text of the top one comes next; without it, the code of its
// hole does.
enum
{
	LEX_CS_WIDTH = 14,
	LEX_CS_PRESENT = 0x0001,
	LEX_CS_REGULAR = 0x0000,
	LEX_CS_VERBATIM = 0x0002,
	LEX_CS_RAW = 0x0004,
	LEX_CS_KIND = 0x0006,
	LEX_CS_DOLLARS_SHIFT = 3,
	LEX_CS_QUOTES_SHIFT = 6,
	LEX_CS_SPEC = 0x0200, // in a hole's format, after its ':'
	LEX_CS_DEPTH_SHIFT = 10,
	LEX_CS_DEPTH = 0x3C00,
	LEX_CS_FRAME = 0x3FFF,
};

static size_t lex_cs_dollars(const uint64_t frame)
{
	return (size_t)(frame >> LEX_CS_DOLLARS_SHIFT) & 7;
}

static bool lex_cs_text(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	const uint64_t frame = lex_up(l);
	const uint64_t kind = frame & LEX_CS_KIND;
	const size_t dollars = lex_cs_dollars(frame);
	const size_t quotes = (size_t)(frame >> LEX_CS_QUOTES_SHIFT) & 7;
	const uint8_t escape = kind == LEX_CS_REGULAR ? '\\' : 0;
	while (i < l->line_end)
	{
		const uint8_t c = l->text.p[i];
		size_t hole = 0;
		if ((frame & LEX_CS_SPEC) != 0)
		{
			hole = c == '}' ? lex_min(lex_run(l, i, '}'), dollars) : 0;
		}
		else if (c == '"')
		{
			const size_t run = lex_run(l, i, '"');
			if (kind == LEX_CS_VERBATIM && run >= 2)
			{
				i += 2;
				continue;
			}
			if (kind == LEX_CS_RAW && run < quotes)
			{
				i += run;
				continue;
			}
			i += kind == LEX_CS_RAW ? run : 1;
			i += lex_starts(l, i, "u8") ? 2 : 0;
			lex_emit_part(l, t, start, i, TXT_TOKEN_STRING, escape, resumed);
			l->state &= ~(uint64_t)LEX_STRING;
			lex_set_up(l, frame >> LEX_CS_WIDTH);
			return true;
		}
		else if (c == '\\' && escape != 0)
		{
			i += 2;
			continue;
		}
		else if (c == '{' && dollars != 0)
		{
			const size_t run = lex_run(l, i, '{');
			if (kind == LEX_CS_RAW)
			{
				if (run >= dollars)
				{
					i += run - dollars;
					hole = dollars;
				}
				else
				{
					i += run;
					continue;
				}
			}
			else if (run >= 2)
			{
				i += 2;
				continue;
			}
			else
			{
				hole = 1;
			}
		}
		if (hole == 0)
		{
			++i;
			continue;
		}
		if (i > start)
		{
			return lex_emit_part(l, t, start, i, TXT_TOKEN_STRING, escape, resumed);
		}
		if ((frame & LEX_CS_SPEC) == 0)
		{
			l->state &= ~(uint64_t)LEX_STRING;
		}
		lex_set_up(l, frame & ~(uint64_t)(LEX_CS_SPEC | LEX_CS_DEPTH));
		return lex_emit(l, t, i, i + hole, TXT_TOKEN_HOLE);
	}
	return lex_emit_part(l, t, start, l->line_end, TXT_TOKEN_STRING, escape, resumed);
}

// A string whose '$', '@' and quotes start at i. False when none does.
static bool lex_cs_string(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint8_t before = lex_before(l, i);
	if (before == '$' || before == '@')
	{
		// The byte before was tried first, and its run is this one.
		return false;
	}
	size_t j = i;
	uint64_t dollars = 0;
	bool verbatim = false;
	for (; lex_at(l, j) == '$' || lex_at(l, j) == '@'; ++j)
	{
		verbatim = verbatim || l->text.p[j] == '@';
		dollars += l->text.p[j] == '$';
	}
	const size_t quotes = lex_run(l, j, '"');
	if (quotes == 0)
	{
		return false;
	}
	const bool raw = !verbatim && quotes >= 3;
	const uint64_t kind = verbatim ? LEX_CS_VERBATIM : raw ? LEX_CS_RAW : LEX_CS_REGULAR;
	const uint64_t frame = LEX_CS_PRESENT | kind | (uint64_t)lex_min(dollars, 7) << LEX_CS_DOLLARS_SHIFT |
	                       (uint64_t)(raw ? lex_min(quotes, 7) : 1) << LEX_CS_QUOTES_SHIFT;
	lex_set_up(l, lex_up(l) << LEX_CS_WIDTH | frame);
	l->state |= LEX_STRING;
	return lex_cs_text(l, t, i, j + (raw ? quotes : 1), false);
}

// A bracket, a colon or a brace inside a string's hole. False when it is only code.
static bool lex_cs_hole(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint64_t frame = lex_up(l);
	const uint64_t depth = (frame & LEX_CS_DEPTH) >> LEX_CS_DEPTH_SHIFT;
	const uint8_t c = l->text.p[i];
	if (c == '(' || c == '[' || c == '{')
	{
		if (depth < 15)
		{
			lex_set_up(l, frame + (1u << LEX_CS_DEPTH_SHIFT));
		}
	}
	else if ((c == ')' || c == ']' || c == '}') && depth != 0)
	{
		lex_set_up(l, frame - (1u << LEX_CS_DEPTH_SHIFT));
	}
	else if (c == '}')
	{
		l->state |= LEX_STRING;
		return lex_emit(l, t, i, i + lex_min(lex_run(l, i, '}'), lex_max(lex_cs_dollars(frame), 1)), TXT_TOKEN_HOLE);
	}
	else if (c == ':' && depth == 0 && lex_at(l, i + 1) != ':')
	{
		l->state |= LEX_STRING;
		lex_set_up(l, frame | LEX_CS_SPEC);
		return lex_cs_text(l, t, i, i + 1, false);
	}
	return false;
}

bool txt_lex_csharp(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_BLOCK)
	{
		return txt_lex_block(l, t, l->pos, l->pos, "*/", true);
	}
	if (l->state & LEX_STRING)
	{
		return lex_cs_text(l, t, l->pos, l->pos, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	if ((l->state & LEX_VALUE) != 0)
	{
		return lex_emit(l, t, i, l->line_end, TXT_TOKEN_TEXT);
	}
	if (lex_is_word_start(c) || (c == '@' && lex_is_word_start(lex_at(l, i + 1))))
	{
		const size_t end = lex_word_end(l, i + 1);
		lex_emit(l, t, i, end, TXT_TOKEN_WORD);
		if (l->directive == LEX_DIRECTIVE_NAME &&
		    (lex_range_is(l, i, end, "region") || lex_range_is(l, i, end, "endregion") ||
		     lex_range_is(l, i, end, "error") || lex_range_is(l, i, end, "warning")))
		{
			l->state |= LEX_VALUE;
		}
		l->directive = 0;
		return true;
	}
	if (lex_starts_slash_comment(l, i))
	{
		return lex_slash_comment(l, t, i);
	}
	if ((c == '"' || c == '$' || c == '@') && lex_cs_string(l, t, i))
	{
		return true;
	}
	if (c == '\'')
	{
		return txt_lex_quoted(l, t, i, i + 1, '\'', '\\', false, LEX_CHAR, TXT_TOKEN_CHARACTER, false);
	}
	if (lex_starts_number(l, i))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	if (lex_up(l) != 0)
	{
		if (lex_cs_hole(l, t, i))
		{
			return true;
		}
	}
	else if (c == '#' && l->fresh)
	{
		// "#!" and "#:" lines speak to the tool that runs the file.
		l->state |= LEX_DIRECTIVE;
		l->state |= lex_at(l, i + 1) == '!' || lex_at(l, i + 1) == ':' ? LEX_VALUE : 0;
		l->directive = LEX_DIRECTIVE_NAME;
		return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
	}
	return lex_emit(l, t, i, txt_lex_punct_end(l, i), TXT_TOKEN_PUNCT);
}

void txt_lex_csharp_line_end(txt_lexer* l)
{
	const uint64_t up = lex_up(l);
	const bool cut = (l->state & LEX_STRING) != 0 && (up & LEX_CS_KIND) == LEX_CS_REGULAR;
	l->state &= ~LEX_FLAGS | LEX_BLOCK | LEX_STRING;
	if (cut)
	{
		// A regular string ends with its line, whether or not it was closed.
		l->state &= ~(uint64_t)LEX_STRING;
		lex_set_up(l, up >> LEX_CS_WIDTH);
	}
}

// ---------------------------------------------------------------- Python

// A string on the stack, in 10 bits, as for C#.
enum
{
	LEX_PY_WIDTH = 10,
	LEX_PY_PRESENT = 0x001,
	LEX_PY_DOUBLE = 0x002,
	LEX_PY_TRIPLE = 0x004,
	LEX_PY_FORMAT = 0x008,
	LEX_PY_RAW = 0x010,
	LEX_PY_SPEC = 0x020,
	LEX_PY_DEPTH_SHIFT = 6,
	LEX_PY_DEPTH = 0x3C0,
};

static bool lex_py_text(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	const uint64_t frame = lex_up(l);
	const bool format = (frame & LEX_PY_FORMAT) != 0;
	const bool spec = (frame & LEX_PY_SPEC) != 0;
	const uint8_t quote = (frame & LEX_PY_DOUBLE) != 0 ? '"' : '\'';
	const uint8_t escape = (frame & LEX_PY_RAW) != 0 ? 0 : '\\';
	while (i < l->line_end)
	{
		const uint8_t c = l->text.p[i];
		const uint8_t next = lex_at(l, i + 1);
		if (c == '\\')
		{
			// In a raw string the backslash still keeps the quote after it from closing; in neither does it a brace.
			if (format && escape != 0 && next == 'N' && lex_at(l, i + 2) == '{')
			{
				const size_t close = txt_lex_find(l, i, "}");
				i = close == SIZE_MAX ? l->line_end : close + 1;
				continue;
			}
			i += format && (next == '{' || next == '}') ? 1 : 2;
			continue;
		}
		if (c == quote && ((frame & LEX_PY_TRIPLE) == 0 || lex_run(l, i, quote) >= 3))
		{
			lex_emit_part(l, t, start, i + ((frame & LEX_PY_TRIPLE) != 0 ? 3 : 1), TXT_TOKEN_STRING, escape, resumed);
			l->state &= ~(uint64_t)LEX_STRING;
			lex_set_up(l, frame >> LEX_PY_WIDTH);
			return true;
		}
		if (format && !spec && (c == '{' || c == '}') && next == c)
		{
			i += 2;
			continue;
		}
		if (!format || !(c == '{' || (c == '}' && spec)))
		{
			++i;
			continue;
		}
		if (i > start)
		{
			return lex_emit_part(l, t, start, i, TXT_TOKEN_STRING, escape, resumed);
		}
		if (c == '{')
		{
			// A hole inside a format keeps LEX_PY_SPEC, to come back to the format.
			l->state &= ~(uint64_t)LEX_STRING;
			lex_set_up(l, frame & ~(uint64_t)LEX_PY_DEPTH);
		}
		else
		{
			lex_set_up(l, frame & ~(uint64_t)LEX_PY_SPEC);
		}
		return lex_emit(l, t, i, i + 1, TXT_TOKEN_HOLE);
	}
	return lex_emit_part(l, t, start, l->line_end, TXT_TOKEN_STRING, escape, resumed);
}

// A string whose quote is at i, its prefix from start.
static bool lex_py_string(txt_lexer* l, txt_token* t, const size_t start, const size_t i)
{
	uint64_t frame = LEX_PY_PRESENT;
	for (size_t j = start; j < i; ++j)
	{
		const uint8_t c = l->text.p[j] | 0x20;
		frame |= c == 'r' ? LEX_PY_RAW : c == 'f' || c == 't' ? LEX_PY_FORMAT : 0;
	}
	const uint8_t quote = l->text.p[i];
	const bool triple = lex_run(l, i, quote) >= 3;
	frame |= quote == '"' ? LEX_PY_DOUBLE : 0;
	frame |= triple ? LEX_PY_TRIPLE : 0;
	l->state |= LEX_STRING;
	lex_set_up(l, lex_up(l) << LEX_PY_WIDTH | frame);
	return lex_py_text(l, t, start, i + (triple ? 3 : 1), false);
}

static bool lex_is_py_prefix(const txt_lexer* l, const size_t start, const size_t end)
{
	if (end - start > 2 || (lex_at(l, end) != '"' && lex_at(l, end) != '\''))
	{
		return false;
	}
	for (size_t i = start; i < end; ++i)
	{
		if (strchr("rbuft", l->text.p[i] | 0x20) == NULL)
		{
			return false;
		}
	}
	return true;
}

static bool lex_py_hole(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint64_t frame = lex_up(l);
	const uint64_t depth = (frame & LEX_PY_DEPTH) >> LEX_PY_DEPTH_SHIFT;
	const uint8_t c = l->text.p[i];
	if (c == '(' || c == '[' || c == '{')
	{
		if (depth < 15)
		{
			lex_set_up(l, frame + (1u << LEX_PY_DEPTH_SHIFT));
		}
	}
	else if ((c == ')' || c == ']' || c == '}') && depth != 0)
	{
		lex_set_up(l, frame - (1u << LEX_PY_DEPTH_SHIFT));
	}
	else if (c == '}')
	{
		l->state |= LEX_STRING;
		return lex_emit(l, t, i, i + 1, TXT_TOKEN_HOLE);
	}
	else if (c == ':' && depth == 0)
	{
		l->state |= LEX_STRING;
		lex_set_up(l, frame | LEX_PY_SPEC);
		return lex_py_text(l, t, i, i + 1, false);
	}
	return false;
}

bool txt_lex_python(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_STRING)
	{
		return lex_py_text(l, t, l->pos, l->pos, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	const uint8_t c = lex_at(l, i);
	if (i == l->line_end || (c == '\\' && i + 1 == l->line_end))
	{
		return lex_line_done(l);
	}
	if (lex_is_word_start(c))
	{
		const size_t end = lex_word_end(l, i);
		return lex_is_py_prefix(l, i, end) ? lex_py_string(l, t, i, end) : lex_emit(l, t, i, end, TXT_TOKEN_WORD);
	}
	if (c == '#')
	{
		return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
	}
	if (c == '"' || c == '\'')
	{
		return lex_py_string(l, t, i, i);
	}
	if (lex_starts_number(l, i))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	if (lex_up(l) != 0 && lex_py_hole(l, t, i))
	{
		return true;
	}
	return lex_emit(l, t, i, txt_lex_punct_end(l, i), TXT_TOKEN_PUNCT);
}

void txt_lex_python_line_end(txt_lexer* l)
{
	const uint64_t up = lex_up(l);
	if ((l->state & LEX_STRING) != 0 && (up & LEX_PY_TRIPLE) == 0 && !txt_lex_spliced(l))
	{
		l->state &= ~(uint64_t)LEX_STRING;
		lex_set_up(l, up >> LEX_PY_WIDTH);
	}
}

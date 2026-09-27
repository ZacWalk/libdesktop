// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the lexer of JavaScript and TypeScript, with regular expressions, nested templates and JSX.

#include "txt_lex_internal.h"

// What holds code within text, in 7 bits: what it is and a depth, kept one more than it is so no entry is 0. For a
// template and a hole the depth counts the braces open in the code; for a JSX element, the elements open. The flags say
// which part of the top entry comes next: LEX_TEMPLATE a template's text, LEX_TAG the inside of a tag (LEX_DIRECTIVE
// when it is a closing one), and neither its code or its children.
enum
{
	LEX_JS_WIDTH = 7,
	LEX_JS_TEMPLATE = 0,
	LEX_JS_ELEMENT = 1,
	LEX_JS_HOLE_ATTRIBUTE = 2,
	LEX_JS_HOLE_CHILD = 3,
	LEX_JS_TYPE = 3,
	LEX_JS_DEPTH_ONE = 4,
	LEX_JS_DEPTH_MAX = 31,
	LEX_JS_FRAME = 0x7F,
};

// Seven entries. The bits above them are HTML's.
#define LEX_JS_STACK ((1ull << 49) - 1)

static uint64_t lex_js_stack(const txt_lexer* l)
{
	return lex_up(l) & LEX_JS_STACK;
}

static void lex_js_set_stack(txt_lexer* l, const uint64_t stack)
{
	l->state = (l->state & (LEX_FLAGS | LEX_EMBED_MASK)) | (stack & LEX_JS_STACK) << LEX_UP;
}

static void lex_js_push(txt_lexer* l, const uint64_t type)
{
	lex_js_set_stack(l, lex_js_stack(l) << LEX_JS_WIDTH | LEX_JS_DEPTH_ONE | type);
}

static void lex_js_pop(txt_lexer* l)
{
	lex_js_set_stack(l, lex_js_stack(l) >> LEX_JS_WIDTH);
}

static unsigned lex_js_depth(const txt_lexer* l)
{
	return (unsigned)(lex_js_stack(l) & LEX_JS_FRAME) / LEX_JS_DEPTH_ONE - 1;
}

static void lex_js_deepen(txt_lexer* l)
{
	if (lex_js_depth(l) + 1 < LEX_JS_DEPTH_MAX)
	{
		lex_js_set_stack(l, lex_js_stack(l) + LEX_JS_DEPTH_ONE);
	}
}

static bool lex_js_in(const txt_lexer* l, const uint64_t type)
{
	return lex_js_stack(l) != 0 && (lex_js_stack(l) & LEX_JS_TYPE) == type;
}

static void lex_js_flags(txt_lexer* l, const uint64_t clear, const uint64_t set)
{
	l->state = (l->state & ~clear) | set;
}

static size_t lex_js_name_end(const txt_lexer* l, size_t i)
{
	while (i < l->line_end && (lex_is_word(l->text.p[i]) || l->text.p[i] == '$'))
	{
		++i;
	}
	return i;
}

// A tag's or an attribute's name: "Menu.Item", "xlink:href", "data-id".
static size_t lex_jsx_name_end(const txt_lexer* l, size_t i)
{
	while (i < l->line_end && (lex_is_word(l->text.p[i]) || strchr("$.:-", l->text.p[i]) != NULL))
	{
		++i;
	}
	return i;
}

static bool lex_js_template(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	while (i < l->line_end)
	{
		const uint8_t c = l->text.p[i];
		if (c == '\\')
		{
			i += 2;
			continue;
		}
		if (c == '`')
		{
			lex_emit_part(l, t, start, i + 1, TXT_TOKEN_STRING, '\\', resumed);
			lex_js_pop(l);
			lex_js_flags(l, LEX_TEMPLATE, LEX_VALUE);
			return true;
		}
		if (c == '$' && lex_at(l, i + 1) == '{')
		{
			if (i > start)
			{
				return lex_emit_part(l, t, start, i, TXT_TOKEN_STRING, '\\', resumed);
			}
			lex_js_flags(l, LEX_TEMPLATE | LEX_VALUE, 0);
			return lex_emit(l, t, i, i + 2, TXT_TOKEN_HOLE);
		}
		++i;
	}
	return lex_emit_part(l, t, start, l->line_end, TXT_TOKEN_STRING, '\\', resumed);
}

// "<name" or "</name", with the type arguments that may follow it, which starts a tag.
static bool lex_jsx_open(txt_lexer* l, txt_token* t, const size_t i)
{
	const bool closing = lex_at(l, i + 1) == '/';
	size_t end = lex_jsx_name_end(l, i + (closing ? 2 : 1));
	if (lex_at(l, end) == '<')
	{
		end = txt_lex_balanced_end(l, end, '<', '>');
	}
	if (closing && lex_js_depth(l) != 0)
	{
		lex_js_set_stack(l, lex_js_stack(l) - LEX_JS_DEPTH_ONE);
	}
	lex_js_flags(l, LEX_DIRECTIVE, LEX_TAG | (closing ? LEX_DIRECTIVE : 0));
	return lex_emit(l, t, i, end, TXT_TOKEN_TAG);
}

// The end of a tag, and of the element when nothing is open in it.
static void lex_jsx_close(txt_lexer* l, const bool opens)
{
	const bool closing = (l->state & LEX_DIRECTIVE) != 0;
	lex_js_flags(l, LEX_TAG | LEX_DIRECTIVE, 0);
	if (opens && !closing)
	{
		lex_js_deepen(l);
	}
	else if (lex_js_depth(l) == 0)
	{
		lex_js_pop(l);
		lex_js_flags(l, 0, LEX_VALUE);
	}
}

static bool lex_jsx_tag(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint8_t c = l->text.p[i];
	if (c == '>' || (c == '/' && lex_at(l, i + 1) == '>'))
	{
		lex_emit(l, t, i, i + (c == '>' ? 1 : 2), TXT_TOKEN_TAG);
		lex_jsx_close(l, c == '>');
		return true;
	}
	if (c == '"' || c == '\'')
	{
		// No escapes, and the text may go on over lines.
		return txt_lex_quoted(l, t, i, i + 1, c, 0, false, c == '"' ? LEX_STRING : LEX_CHAR, TXT_TOKEN_STRING, false);
	}
	if (c == '{')
	{
		lex_js_push(l, LEX_JS_HOLE_ATTRIBUTE);
		lex_js_flags(l, LEX_TAG | LEX_VALUE, 0);
		return lex_emit(l, t, i, i + 1, TXT_TOKEN_HOLE);
	}
	if (lex_is_word_start(c) || c == '$')
	{
		return lex_emit(l, t, i, lex_jsx_name_end(l, i), TXT_TOKEN_KEY);
	}
	return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
}

static bool lex_jsx_children(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint8_t c = l->text.p[i];
	const uint8_t next = lex_at(l, i + 1);
	if (c == '{')
	{
		lex_js_push(l, LEX_JS_HOLE_CHILD);
		lex_js_flags(l, LEX_VALUE, 0);
		return lex_emit(l, t, i, i + 1, TXT_TOKEN_HOLE);
	}
	if (c == '<' && (next == '/' || next == '>' || next == '$' || lex_is_word_start(next)))
	{
		return lex_jsx_open(l, t, i);
	}
	size_t end = i + 1;
	while (end < l->line_end && l->text.p[end] != '<' && l->text.p[end] != '{')
	{
		++end;
	}
	return lex_emit(l, t, i, end, TXT_TOKEN_TEXT);
}

// Whether the '<' at i, where an expression may start, opens an element rather than TypeScript's type parameters:
// "<T,>(x: T) => x", "<T extends object>(x: T) => x", "<T>(x: T) => x".
static bool lex_jsx_starts(const txt_lexer* l, const size_t i)
{
	const uint8_t next = lex_at(l, i + 1);
	if (next == '>')
	{
		return true;
	}
	if (!lex_is_word_start(next) && next != '$')
	{
		return false;
	}
	const size_t name = lex_jsx_name_end(l, i + 1);
	const size_t after = lex_skip_blanks(l, name);
	const uint8_t c = lex_at(l, after);
	if (c == ',' || c == '=')
	{
		return false;
	}
	if (lex_starts(l, after, "extends") && lex_is_blank(lex_at(l, after + 7)))
	{
		return false;
	}
	return !(c == '>' && lex_at(l, after + 1) == '(' && txt_lex_find(l, after, "=>") != SIZE_MAX &&
	         txt_lex_find(l, after, "</") == SIZE_MAX);
}

// The end of the regular expression at i, its flags too, or 0 when it does not close on its line and the slash divides.
// A scan that ran to the line's end passed every slash after it, so a scan from one of those is where the first was from
// the next bracket on, and closes before that bracket or not at all. l->heredoc, which is 0 until a scan has failed,
// keeps the bracket the last failed scan met: no slash before it closes either.
static size_t lex_js_regex_end(txt_lexer* l, size_t i)
{
	if (i < l->heredoc)
	{
		return 0;
	}
	bool in_class = false;
	size_t bracket = l->line_end;
	for (++i; i < l->line_end; ++i)
	{
		switch (l->text.p[i])
		{
		case '\\': ++i; break;
		case '[':
		case ']':
			in_class = l->text.p[i] == '[';
			bracket = lex_min(bracket, i);
			if (l->heredoc != 0)
			{
				l->heredoc = bracket;
				return 0;
			}
			break;
		case '/':
			if (!in_class)
			{
				return lex_word_end(l, i + 1);
			}
			break;
		default: break;
		}
	}
	l->heredoc = bracket;
	return 0;
}

// Whether the word is one an expression follows, so that what comes next does not divide it.
static bool lex_js_precedes_value(const txt_lexer* l, const size_t start, const size_t end)
{
	static const char* const words[] = {"return",     "typeof", "case",    "do",      "else",  "in",
	                                    "instanceof", "new",    "void",    "delete",  "throw", "yield",
	                                    "await",      "of",     "extends", "default", "export"};
	// A member may have any name: "x.return / 2".
	if (lex_before(l, start) == '.' && !(start >= l->line_start + 2 && l->text.p[start - 2] == '.'))
	{
		return false;
	}
	for (size_t i = 0; i < sizeof words / sizeof words[0]; ++i)
	{
		if (lex_range_is(l, start, end, words[i]))
		{
			return true;
		}
	}
	return false;
}

static bool lex_js_punct(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint8_t c = l->text.p[i];
	if (lex_js_stack(l) != 0)
	{
		if (c == '{')
		{
			lex_js_deepen(l);
		}
		else if (c == '}' && lex_js_depth(l) != 0)
		{
			lex_js_set_stack(l, lex_js_stack(l) - LEX_JS_DEPTH_ONE);
		}
		else if (c == '}')
		{
			lex_emit(l, t, i, i + 1, TXT_TOKEN_HOLE);
			if (lex_js_in(l, LEX_JS_TEMPLATE))
			{
				lex_js_flags(l, LEX_VALUE, LEX_TEMPLATE);
			}
			else
			{
				const bool attribute = lex_js_in(l, LEX_JS_HOLE_ATTRIBUTE);
				lex_js_pop(l);
				lex_js_flags(l, LEX_VALUE, attribute ? LEX_TAG : 0);
			}
			return true;
		}
	}
	const size_t end = txt_lex_punct_end(l, i);
	lex_emit(l, t, i, end, TXT_TOKEN_PUNCT);
	if (c == ')' || c == ']')
	{
		lex_js_flags(l, 0, LEX_VALUE);
	}
	// "a++ / b" and TypeScript's "a! / b" divide as "a / b" does.
	else if (!(end - i == 2 && (c == '+' || c == '-') && l->text.p[i + 1] == c) && !(c == '!' && end - i == 1))
	{
		lex_js_flags(l, LEX_VALUE, 0);
	}
	return true;
}

static bool lex_js_value(txt_lexer* l, txt_token* t, const size_t i, const size_t end, const txt_token_kind kind)
{
	lex_js_flags(l, 0, LEX_VALUE);
	return lex_emit(l, t, i, end, kind);
}

bool txt_lex_javascript(txt_lexer* l, txt_token* t, const bool jsx)
{
	if (l->state & LEX_BLOCK)
	{
		return txt_lex_block(l, t, l->pos, l->pos, "*/", true);
	}
	const uint8_t escape = (l->state & LEX_TAG) != 0 ? 0 : '\\';
	if (l->state & LEX_STRING)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '"', escape, false, LEX_STRING, TXT_TOKEN_STRING, true);
	}
	if (l->state & LEX_CHAR)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '\'', escape, false, LEX_CHAR, TXT_TOKEN_STRING, true);
	}
	if (l->state & LEX_TEMPLATE)
	{
		return lex_js_template(l, t, l->pos, l->pos, true);
	}

	const size_t i = lex_skip_blanks(l, l->pos);
	const uint8_t c = lex_at(l, i);
	const uint8_t next = lex_at(l, i + 1);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const bool children = (l->state & LEX_TAG) == 0 && lex_js_in(l, LEX_JS_ELEMENT);
	if (children)
	{
		return lex_jsx_children(l, t, i);
	}
	if (c == '/' && next == '*')
	{
		return txt_lex_block(l, t, i, i + 2, "*/", false);
	}
	if ((c == '/' && next == '/') || (c == '#' && next == '!' && i == l->line_start))
	{
		return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
	}
	if (l->state & LEX_TAG)
	{
		return lex_jsx_tag(l, t, i);
	}
	if (lex_is_word_start(c) || c == '$' || (c == '#' && lex_is_word_start(next)))
	{
		const size_t end = lex_js_name_end(l, i + 1);
		const bool precedes = lex_js_precedes_value(l, i, end);
		lex_js_flags(l, LEX_VALUE, precedes ? 0 : LEX_VALUE);
		return lex_emit(l, t, i, end, TXT_TOKEN_WORD);
	}
	if (lex_starts_number(l, i))
	{
		return lex_js_value(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	switch (c)
	{
	case '"':
	case '\'':
		lex_js_flags(l, 0, LEX_VALUE);
		return txt_lex_quoted(l, t, i, i + 1, c, '\\', false, c == '"' ? LEX_STRING : LEX_CHAR, TXT_TOKEN_STRING,
		                      false);
	case '`':
		lex_js_push(l, LEX_JS_TEMPLATE);
		lex_js_flags(l, 0, LEX_TEMPLATE);
		return lex_js_template(l, t, i, i + 1, false);
	case '/':
		if ((l->state & LEX_VALUE) == 0)
		{
			const size_t end = lex_js_regex_end(l, i);
			if (end != 0)
			{
				lex_js_value(l, t, i, end, TXT_TOKEN_REGEX);
				t->escape = '\\';
				return true;
			}
		}
		break;
	case '<':
		if (jsx && (l->state & LEX_VALUE) == 0 && lex_jsx_starts(l, i))
		{
			lex_js_push(l, LEX_JS_ELEMENT);
			return lex_jsx_open(l, t, i);
		}
		break;
	default: break;
	}
	return lex_js_punct(l, t, i);
}

void txt_lex_javascript_line_end(txt_lexer* l)
{
	if ((l->state & (LEX_STRING | LEX_CHAR)) != 0 && (l->state & LEX_TAG) == 0 && !txt_lex_spliced(l))
	{
		l->state &= ~(uint64_t)(LEX_STRING | LEX_CHAR);
	}
}

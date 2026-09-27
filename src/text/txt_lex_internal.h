// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the lexers of the several languages share. A language is two functions: one reads the next token of the
// current line, and one runs at the line's end, to say what the next line inherits.
//
// The state is 64 bits. The low eight are the flags below. The rest are the language's own: a delimiter's hash, a
// nesting depth, or a stack of the strings and tags that hold code, whose oldest entries fall off the top when code
// nests deeper than the bits reach.

#ifndef TXT_LEX_INTERNAL_H
#define TXT_LEX_INTERNAL_H

#include "libdesktop/text/lex.h"

#include <string.h>

#define LEX_LINE 0x01u      /* a line comment, which a spliced line carries on */
#define LEX_DIRECTIVE 0x02u /* a preprocessor directive; in markup, a declaration or a closing tag */
#define LEX_BLOCK 0x04u     /* a block comment */
#define LEX_STRING 0x08u    /* a double-quoted string, or the text of the string on top of the stack */
#define LEX_CHAR 0x10u      /* a single-quoted string */
#define LEX_TEMPLATE 0x20u  /* a raw string, a template's text, a here-document */
#define LEX_VALUE 0x40u     /* the token before ended an expression, so a slash divides */
#define LEX_TAG 0x80u       /* inside a tag's brackets */
#define LEX_FLAGS 0xFFull
#define LEX_UP 8

/* In HTML, what is inside a script or a style element: the element's language in the top two bits. */
#define LEX_EMBED_SHIFT 62
#define LEX_EMBED_MASK (3ull << LEX_EMBED_SHIFT)
#define LEX_EMBED_SCRIPT 1u
#define LEX_EMBED_STYLE 2u

static inline bool lex_is_digit(const uint8_t c)
{
	return (uint8_t)(c - '0') < 10;
}

static inline bool lex_is_word_start(const uint8_t c)
{
	return (uint8_t)((c | 0x20) - 'a') < 26 || c == '_' || c >= 0x80;
}

static inline bool lex_is_word(const uint8_t c)
{
	return lex_is_word_start(c) || lex_is_digit(c);
}

static inline bool lex_is_blank(const uint8_t c)
{
	return c == ' ' || (c >= '\t' && c <= '\r');
}

static inline size_t lex_min(const size_t a, const size_t b)
{
	return a < b ? a : b;
}

static inline size_t lex_max(const size_t a, const size_t b)
{
	return a > b ? a : b;
}

/* The byte at i on the current line, 0 past its end. */
static inline uint8_t lex_at(const txt_lexer* l, const size_t i)
{
	return i < l->line_end ? l->text.p[i] : 0;
}

/* The byte before i on the current line, 0 at its start. */
static inline uint8_t lex_before(const txt_lexer* l, const size_t i)
{
	return i > l->line_start ? l->text.p[i - 1] : 0;
}

static inline size_t lex_skip_blanks(const txt_lexer* l, size_t i)
{
	while (i < l->line_end && lex_is_blank(l->text.p[i]))
	{
		++i;
	}
	return i;
}

static inline size_t lex_word_end(const txt_lexer* l, size_t i)
{
	while (i < l->line_end && lex_is_word(l->text.p[i]))
	{
		++i;
	}
	return i;
}

/* As lex_word_end, with a dash inside a word part of it: "Get-Item". */
static inline size_t lex_dashed_end(const txt_lexer* l, size_t i)
{
	while (i < l->line_end &&
	       (lex_is_word(l->text.p[i]) || (l->text.p[i] == '-' && lex_is_word_start(lex_at(l, i + 1)))))
	{
		++i;
	}
	return i;
}

static inline bool lex_bytes_are(const uint8_t* p, const size_t len, const char* text)
{
	return len == strlen(text) && memcmp(p, text, len) == 0;
}

static inline bool lex_range_is(const txt_lexer* l, const size_t start, const size_t end, const char* text)
{
	return lex_bytes_are(l->text.p + start, end - start, text);
}

/* Whether text is what the line holds at i. */
static inline bool lex_starts(const txt_lexer* l, const size_t i, const char* text)
{
	const size_t len = strlen(text);
	return i + len <= l->line_end && memcmp(l->text.p + i, text, len) == 0;
}

static inline uint64_t lex_up(const txt_lexer* l)
{
	return l->state >> LEX_UP;
}

static inline void lex_set_up(txt_lexer* l, const uint64_t up)
{
	l->state = (l->state & LEX_FLAGS) | up << LEX_UP;
}

/* Fills token with the bytes from start to end, and goes on from there. True, so a lexer can return it. */
static inline bool lex_emit(txt_lexer* l, txt_token* t, const size_t start, const size_t end, const txt_token_kind kind)
{
	*t = (txt_token){
		.offset = start,
		.length = end - start,
		.line = l->line,
		.column = (uint32_t)(start - l->line_start),
		.kind = kind,
		.first_on_line = l->first,
		.in_directive = (l->state & LEX_DIRECTIVE) != 0 &&
	                    (l->language == TXT_LANG_CPP || l->language == TXT_LANG_C || l->language == TXT_LANG_CSHARP),
	};
	l->pos = end;
	l->first = false;
	if (kind != TXT_TOKEN_COMMENT)
	{
		l->fresh = false;
	}
	return true;
}

/* As lex_emit, for what may have begun on an earlier line: resumed says it began before start. */
static inline bool lex_emit_part(txt_lexer* l, txt_token* t, const size_t start, const size_t end,
                                 const txt_token_kind kind, const uint8_t escape, const bool resumed)
{
	const bool continued = resumed && start == l->line_start;
	lex_emit(l, t, start, end, kind);
	t->escape = escape;
	t->continued = continued;
	return true;
}

/* Nothing more on this line. False, so a lexer can return it. */
static inline bool lex_line_done(txt_lexer* l)
{
	l->pos = l->line_end;
	return false;
}

/* Whether a backslash ends the line. */
bool txt_lex_spliced(const txt_lexer* l);

/* Past the first unescaped quote from i on, with closed set, or the line's end. escape is 0 where nothing escapes;
   doubled lets a quote stand for itself by being written twice. */
size_t txt_lex_quote_end(const txt_lexer* l, size_t i, uint8_t quote, uint8_t escape, bool doubled, bool* closed);

/* A quoted string from start, whose text to read begins at from: sets flag in the state while it is open. */
bool txt_lex_quoted(txt_lexer* l, txt_token* t, size_t start, size_t from, uint8_t quote, uint8_t escape, bool doubled,
                    uint64_t flag, txt_token_kind kind, bool resumed);

/* A block comment that close ends, from start, whose text to read begins at from. */
bool txt_lex_block(txt_lexer* l, txt_token* t, size_t start, size_t from, const char* close, bool resumed);

/* Where close starts from i on, or SIZE_MAX. */
size_t txt_lex_find(const txt_lexer* l, size_t i, const char* close);

/* The end of the number at i. */
size_t txt_lex_number_end(const txt_lexer* l, size_t i);

/* Whether a number starts at i: a digit, or a point before one. */
static inline bool lex_starts_number(const txt_lexer* l, const size_t i)
{
	return lex_is_digit(lex_at(l, i)) || (lex_at(l, i) == '.' && lex_is_digit(lex_at(l, i + 1)));
}

/* The end of the operator or bracket at i. */
size_t txt_lex_punct_end(const txt_lexer* l, size_t i);

/* Past the bracket that closes the one at i, counting only that pair, or the line's end. */
size_t txt_lex_balanced_end(const txt_lexer* l, size_t i, uint8_t open, uint8_t close);

/* FNV-1a. */
uint64_t txt_lex_hash(const uint8_t* p, size_t len);

/* In HTML, ends the current line where the element that holds the script or style does. */
void txt_lex_find_embed_end(txt_lexer* l);

/* The languages. */
bool txt_lex_c(txt_lexer* l, txt_token* t);
void txt_lex_c_line_end(txt_lexer* l);
bool txt_lex_go(txt_lexer* l, txt_token* t);
bool txt_lex_rust(txt_lexer* l, txt_token* t);
bool txt_lex_csharp(txt_lexer* l, txt_token* t);
void txt_lex_csharp_line_end(txt_lexer* l);
bool txt_lex_python(txt_lexer* l, txt_token* t);
void txt_lex_python_line_end(txt_lexer* l);
bool txt_lex_javascript(txt_lexer* l, txt_token* t, bool jsx);
void txt_lex_javascript_line_end(txt_lexer* l);
bool txt_lex_powershell(txt_lexer* l, txt_token* t);
bool txt_lex_shell(txt_lexer* l, txt_token* t);
void txt_lex_shell_line_end(txt_lexer* l);
bool txt_lex_cmake(txt_lexer* l, txt_token* t);
bool txt_lex_sql(txt_lexer* l, txt_token* t);
bool txt_lex_json(txt_lexer* l, txt_token* t);
bool txt_lex_toml(txt_lexer* l, txt_token* t);
void txt_lex_toml_line_end(txt_lexer* l);
bool txt_lex_yaml(txt_lexer* l, txt_token* t);
void txt_lex_yaml_line_end(txt_lexer* l);
bool txt_lex_markup(txt_lexer* l, txt_token* t);
bool txt_lex_css(txt_lexer* l, txt_token* t);
void txt_lex_css_line_end(txt_lexer* l);

#endif

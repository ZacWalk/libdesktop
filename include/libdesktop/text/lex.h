// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the tokens of source text, in every language the library knows. One lexer serves a highlighter, which reads a
// line from the state the line before it left, and a symbol parser, which reads a whole file: both see the same tokens. A
// lexer allocates nothing: its tokens are offsets into the text it was given, which the caller keeps alive.

#ifndef LIBDESKTOP_TEXT_LEX_H
#define LIBDESKTOP_TEXT_LEX_H

#include "libdesktop/base.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The languages the library knows. Plain text and Markdown have no lexer. An application may keep a value, so a new
   language goes last, before TXT_LANG_COUNT. */
typedef enum txt_language
{
	TXT_LANG_PLAIN,
	TXT_LANG_MARKDOWN,
	TXT_LANG_CPP,
	TXT_LANG_RUST,
	TXT_LANG_CSHARP,
	/* TypeScript without JSX, where "<T>x" is a cast. */
	TXT_LANG_TYPESCRIPT,
	TXT_LANG_PYTHON,
	TXT_LANG_POWERSHELL,
	TXT_LANG_C,
	/* JavaScript, and TypeScript with JSX. */
	TXT_LANG_JAVASCRIPT,
	TXT_LANG_GO,
	TXT_LANG_JSON,
	TXT_LANG_CMAKE,
	TXT_LANG_TOML,
	TXT_LANG_YAML,
	TXT_LANG_XML,
	TXT_LANG_HTML,
	TXT_LANG_CSS,
	TXT_LANG_SHELL,
	TXT_LANG_SQL,
	TXT_LANG_COUNT,
} txt_language;

typedef enum txt_token_kind
{
	TXT_TOKEN_END,
	/* A name or a keyword. */
	TXT_TOKEN_WORD,
	TXT_TOKEN_NUMBER,
	TXT_TOKEN_STRING,
	/* A character literal, in the languages that have them. */
	TXT_TOKEN_CHARACTER,
	TXT_TOKEN_REGEX,
	TXT_TOKEN_COMMENT,
	/* An operator or a bracket, by its longest spelling; ">>" is two tokens, so type arguments close one at a time. */
	TXT_TOKEN_PUNCT,
	/* What opens or closes code inside a string or markup: "${" and its "}". Never a bracket of the code itself. */
	TXT_TOKEN_HOLE,
	/* A Rust lifetime, a YAML anchor, alias or tag, a markup entity, the line that ends a here-document. */
	TXT_TOKEN_LABEL,
	/* A shell or PowerShell variable, a CMake reference. */
	TXT_TOKEN_VARIABLE,
	/* The name before a value: a JSON, YAML or TOML key, an attribute, a CSS property. */
	TXT_TOKEN_KEY,
	/* A markup or JSX tag's brackets and name, a TOML table's name. */
	TXT_TOKEN_TAG,
	/* What is not code: text between tags, a plain YAML value, the words of an #error or a #region. */
	TXT_TOKEN_TEXT,
} txt_token_kind;

/* One token: length bytes of the text from offset. A token never crosses a line, so a block comment or a string of three
   lines is three tokens, continued on the second and the third. */
typedef struct txt_token
{
	size_t offset;
	size_t length;
	uint32_t line;   /* 0-based */
	uint32_t column; /* bytes from the start of the line */
	txt_token_kind kind;
	uint8_t escape;     /* in a string, the byte that starts an escape; 0 where nothing does */
	bool first_on_line; /* even when the line continues the one before it */
	bool in_directive;  /* inside a preprocessor directive, its continued lines included */
	bool continued;     /* what it belongs to began on an earlier line */
} txt_token;

/* A lexer's place in its text. A copy looks ahead: reading from the copy leaves the original where it was. */
typedef struct txt_lexer
{
	dd_string text;
	uint64_t state; /* what a line hands the next; private to the lexer */
	size_t pos;
	size_t line_start;
	size_t line_end;  /* past the last byte to read on the line, its ending left out */
	size_t next_line; /* the start of the line after it */
	size_t embed_end; /* in HTML, where the line itself ends when its script or style ends before it; else 0 */
	uint64_t heredoc; /* the here-document or block scalar that starts on the next line */
	uint32_t line;
	uint32_t anchor; /* in YAML, the column a block scalar is indented from */
	txt_language language;
	uint8_t directive; /* how far into a directive's name this line is */
	bool first;        /* nothing read on this line yet */
	bool fresh;        /* nothing but comments read on this line yet */
} txt_lexer;

/* Starts a lexer at the first byte of text, which starts a line. state is what txt_lex_state gave at the end of the line
   before it, or 0 for the start of a document, where a byte order mark is passed over. */
void txt_lex_init(txt_lexer* lexer, txt_language language, uint64_t state, dd_string text);

/* The next token, comments included. False at the end of the text, where the token is TXT_TOKEN_END. */
bool txt_lex_next(txt_lexer* lexer, txt_token* token);

/* The state the line after the text starts from. Call it once txt_lex_next has returned false. */
uint64_t txt_lex_state(const txt_lexer* lexer);

/* The token's bytes in text, the text the lexer read. */
static inline dd_string txt_token_text(const dd_string text, const txt_token* token)
{
	return ld_string_sub(text, token->offset, token->length);
}

/* The language a file extension names, with or without its leading dot and in any ASCII case. Plain when unrecognised.
   ext is read, not kept. */
txt_language txt_language_from_extension(dd_string ext);

/* The language of a file, by its extension or by a whole name - CMakeLists.txt. path may name folders too. */
txt_language txt_language_from_path(dd_string path);

#ifdef __cplusplus
}
#endif

#endif

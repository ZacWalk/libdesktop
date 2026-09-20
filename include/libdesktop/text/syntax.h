// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: syntax highlighting for text. A highlighter turns one line into styled runs and returns the cookie the next
// line starts from, so a construct spanning lines - a block comment, a fenced block - continues. It names a txt_style,
// never a colour, so a theme repaints without touching a highlighter. The caller chooses the language, which
// txt_language_from_extension names from a file's extension; nothing here takes a path or reads a file.

#ifndef LIBDESKTOP_TEXT_SYNTAX_H
#define LIBDESKTOP_TEXT_SYNTAX_H

#include "libdesktop/base.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* What a run of text means. The Markdown heading styles depend on the order: TXT_STYLE_MD_HEADING1 + n - 1 is heading
   n. */
typedef enum txt_style
{
	TXT_STYLE_MAIN_WND_CLR,
	TXT_STYLE_TOOL_WND_CLR,
	TXT_STYLE_WHITE_SPACE,
	TXT_STYLE_NORMAL_BKGND,
	TXT_STYLE_NORMAL_TEXT,
	TXT_STYLE_SEL_MARGIN,
	TXT_STYLE_SEL_BKGND,
	TXT_STYLE_SEL_TEXT,
	TXT_STYLE_ERROR_BKGND,
	TXT_STYLE_ERROR_TEXT,
	TXT_STYLE_CODE_KEYWORD,
	TXT_STYLE_CODE_COMMENT,
	TXT_STYLE_CODE_NUMBER,
	TXT_STYLE_CODE_OPERATOR,
	TXT_STYLE_CODE_STRING,
	TXT_STYLE_CODE_PREPROCESSOR,
	/* What decides where code goes next: if, for, return. */
	TXT_STYLE_CODE_CONTROL,
	/* A type or a namespace: a name before ::, after class, or where a declaration puts its type. */
	TXT_STYLE_CODE_TYPE,
	/* A function where it is called or declared. */
	TXT_STYLE_CODE_FUNCTION,
	/* Any other name: a variable, a parameter, a member. */
	TXT_STYLE_CODE_IDENTIFIER,
	/* An ALL_CAPS name: a macro, a constant. */
	TXT_STYLE_CODE_CONSTANT,
	/* An escape inside a string: \n. */
	TXT_STYLE_CODE_ESCAPE,
	TXT_STYLE_MD_HEADING1,
	TXT_STYLE_MD_HEADING2,
	TXT_STYLE_MD_HEADING3,
	TXT_STYLE_MD_BOLD,
	TXT_STYLE_MD_ITALIC,
	TXT_STYLE_MD_CODE,
	TXT_STYLE_MD_LINK_TEXT,
	TXT_STYLE_MD_LINK_URL,
	TXT_STYLE_MD_MARKER,
	TXT_STYLE_MD_BULLET,
	TXT_STYLE_MD_QUOTE,
} txt_style;

/* The languages a highlighter knows. Plain styles numbers and nothing else. */
typedef enum txt_language
{
	TXT_LANG_PLAIN,
	TXT_LANG_MARKDOWN,
	TXT_LANG_CPP,
	TXT_LANG_RUST,
	TXT_LANG_CSHARP,
	TXT_LANG_TYPESCRIPT,
	TXT_LANG_PYTHON,
	TXT_LANG_POWERSHELL,
} txt_language;

/* One styled run: the bytes from pos up to the next run's pos are in style. */
typedef struct txt_block
{
	size_t pos;
	txt_style style;
} txt_block;

/* Runs the caller has room for. */
typedef struct txt_block_slice
{
	txt_block* p;
	size_t len;
} txt_block_slice;

/* The room that always suffices for a line of line_bytes bytes: a run can start at every byte, and a zero-width run may
   share a position with the next. A smaller room is safe, and only truncates the styling of a pathological line.
   Saturates at SIZE_MAX. */
static inline size_t txt_blocks_for_line(size_t line_bytes)
{
	return line_bytes > (SIZE_MAX - 128) / 2 ? SIZE_MAX : line_bytes * 2 + 128;
}

/* Highlights one line in lang. cookie is what the line before it left - 0 for the first line of a document - and the
   return value is what the line after it starts from. The runs go into runs from its start, in position order, and
   *count is how many were written: at most runs.len, and none when runs is empty, which asks for the cookie alone.
   line is read, not kept; count must not be null. */
uint32_t txt_highlight_line(txt_language lang, uint32_t cookie, dd_string line, txt_block_slice runs, size_t* count);

/* The language a file extension names, with or without its leading dot and in any ASCII case. Plain when unrecognised.
   ext is read, not kept. */
txt_language txt_language_from_extension(dd_string ext);

#ifdef __cplusplus
}
#endif

#endif

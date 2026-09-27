// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the highlighter of one line in any language, with those of plain text and Markdown.

#include "libdesktop/text/syntax.h"
#include "txt_internal.h"
#include "txt_syntax_internal.h"

#include <string.h>

/* Markdown's only state: the line is inside a fenced block. */
#define SYN_MD_FENCE 0x01u

static bool syn_is_alnum(const uint8_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool syn_is_digit(const uint8_t c)
{
	return c >= '0' && c <= '9';
}

static void syn_add(const txt_block_slice runs, size_t* count, const size_t pos, const txt_style style)
{
	if (*count >= runs.len)
	{
		return;
	}
	if (*count == 0 || runs.p[*count - 1].pos <= pos)
	{
		runs.p[*count].pos = pos;
		runs.p[*count].style = style;
		++*count;
	}
}

static bool syn_is_number(const dd_string text)
{
	const size_t len = text.len;
	if (len == 0)
	{
		return false;
	}

	if (len > 2 && text.p[0] == '0' && text.p[1] == 'x')
	{
		for (size_t i = 2; i < len; ++i)
		{
			const uint8_t c = text.p[i];
			if (syn_is_digit(c) || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))
			{
				continue;
			}
			return false;
		}
		return true;
	}
	if (!syn_is_digit(text.p[0]))
	{
		return false;
	}

	size_t pos = 1;
	while (pos < len && syn_is_digit(text.p[pos]))
	{
		pos++;
	}

	if (pos < len && text.p[pos] == '.')
	{
		pos++;
		if (pos >= len || !syn_is_digit(text.p[pos]))
		{
			return false;
		}
		while (pos < len && syn_is_digit(text.p[pos]))
		{
			pos++;
		}
	}

	if (pos < len && (text.p[pos] == 'e' || text.p[pos] == 'E'))
	{
		pos++;
		if (pos < len && (text.p[pos] == '+' || text.p[pos] == '-'))
		{
			pos++;
		}
		if (pos >= len || !syn_is_digit(text.p[pos]))
		{
			return false;
		}
		while (pos < len && syn_is_digit(text.p[pos]))
		{
			pos++;
		}
	}

	return pos == len;
}

static void syn_highlight_plain(const dd_string line, const txt_block_slice runs, size_t* count)
{
	*count = 0;
	if (runs.len == 0)
	{
		return;
	}

	const size_t len = line.len;
	size_t block_start = 0;
	bool open = false;
	for (size_t i = 0; i <= len; ++i)
	{
		if (i < len && syn_is_alnum(line.p[i]))
		{
			if (!open)
			{
				block_start = i;
				open = true;
			}
			continue;
		}
		if (open)
		{
			const dd_string block = {line.p + block_start, i - block_start};
			syn_add(runs, count, block_start, syn_is_number(block) ? TXT_STYLE_CODE_NUMBER : TXT_STYLE_NORMAL_TEXT);
			open = false;
		}
	}
}

// The first place from start where count copies of ch stand together, if any.
static size_t syn_find_marker(const dd_string text, const size_t start, const uint8_t ch, const size_t count,
                              bool* found)
{
	*found = false;
	if (text.len < count)
	{
		return 0;
	}
	for (size_t i = start; i <= text.len - count; ++i)
	{
		bool match = true;
		for (size_t j = 0; j < count; ++j)
		{
			if (text.p[i + j] != ch)
			{
				match = false;
				break;
			}
		}
		if (match)
		{
			*found = true;
			return i;
		}
	}
	return 0;
}

static size_t syn_find_char(const dd_string text, const size_t start, const uint8_t ch, bool* found)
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

static void syn_parse_md_inline(const dd_string text, const size_t start, const txt_block_slice runs, size_t* count)
{
	const size_t len = text.len;
	size_t pos = start;
	bool no_bold_star = false;
	bool no_bold_under = false;
	bool no_italic_star = false;
	bool no_italic_under = false;
	bool no_bracket = false;
	size_t cached_bracket = SIZE_MAX;
	bool no_paren = false;

	while (pos < len)
	{
		// Bold: **text** or __text__.
		if (pos + 1 < len &&
		    ((text.p[pos] == '*' && text.p[pos + 1] == '*') || (text.p[pos] == '_' && text.p[pos + 1] == '_')))
		{
			bool* const no_bold = text.p[pos] == '*' ? &no_bold_star : &no_bold_under;
			if (!*no_bold)
			{
				bool found = false;
				const size_t end = syn_find_marker(text, pos + 2, text.p[pos], 2, &found);
				if (found)
				{
					syn_add(runs, count, pos, TXT_STYLE_MD_MARKER);
					syn_add(runs, count, pos + 2, TXT_STYLE_MD_BOLD);
					syn_add(runs, count, end, TXT_STYLE_MD_MARKER);
					if (end + 2 < len)
					{
						syn_add(runs, count, end + 2, TXT_STYLE_NORMAL_TEXT);
					}
					pos = end + 2;
					continue;
				}
				*no_bold = true;
			}
		}

		// Italic: *text* or _text_.
		if (text.p[pos] == '*' || text.p[pos] == '_')
		{
			bool* const no_italic = text.p[pos] == '*' ? &no_italic_star : &no_italic_under;
			if (!*no_italic)
			{
				bool found = false;
				const size_t end = syn_find_marker(text, pos + 1, text.p[pos], 1, &found);
				if (found)
				{
					syn_add(runs, count, pos, TXT_STYLE_MD_MARKER);
					syn_add(runs, count, pos + 1, TXT_STYLE_MD_ITALIC);
					syn_add(runs, count, end, TXT_STYLE_MD_MARKER);
					if (end + 1 < len)
					{
						syn_add(runs, count, end + 1, TXT_STYLE_NORMAL_TEXT);
					}
					pos = end + 1;
					continue;
				}
				*no_italic = true;
			}
		}

		// Link: [text](url).
		if (text.p[pos] == '[' && !no_bracket && !no_paren)
		{
			bool found = false;
			size_t close_bracket = 0;
			if (cached_bracket != SIZE_MAX && pos < cached_bracket)
			{
				found = true;
				close_bracket = cached_bracket;
			}
			else
			{
				close_bracket = syn_find_char(text, pos + 1, ']', &found);
				if (found)
				{
					cached_bracket = close_bracket;
				}
				else
				{
					no_bracket = true;
				}
			}
			if (found && close_bracket + 1 < len && text.p[close_bracket + 1] == '(')
			{
				bool found_paren = false;
				const size_t close_paren = syn_find_char(text, close_bracket + 2, ')', &found_paren);
				if (found_paren)
				{
					syn_add(runs, count, pos, TXT_STYLE_MD_MARKER);
					syn_add(runs, count, pos + 1, TXT_STYLE_MD_LINK_TEXT);
					syn_add(runs, count, close_bracket, TXT_STYLE_MD_MARKER);
					syn_add(runs, count, close_bracket + 2, TXT_STYLE_MD_LINK_URL);
					syn_add(runs, count, close_paren, TXT_STYLE_MD_MARKER);
					if (close_paren + 1 < len)
					{
						syn_add(runs, count, close_paren + 1, TXT_STYLE_NORMAL_TEXT);
					}
					pos = close_paren + 1;
					continue;
				}
				no_paren = true;
			}
		}

		++pos;
	}
}

static uint64_t syn_highlight_markdown(const uint64_t cookie, const dd_string line, const txt_block_slice runs,
                                       size_t* count)
{
	*count = 0;
	const bool fence = txt_md_line_is_fence(line);
	if (fence || (cookie & SYN_MD_FENCE) != 0)
	{
		if (line.len != 0)
		{
			syn_add(runs, count, 0, TXT_STYLE_MD_CODE);
		}
		return fence ? (cookie ^ SYN_MD_FENCE) & SYN_MD_FENCE : SYN_MD_FENCE;
	}
	if (line.len == 0)
	{
		return 0;
	}

	const size_t len = line.len;

	// Heading: # ## ###.
	if (line.p[0] == '#')
	{
		size_t level = 0;
		size_t pos = 0;
		while (pos < len && line.p[pos] == '#' && level < 3)
		{
			level++;
			pos++;
		}
		if (pos < len && line.p[pos] == ' ')
		{
			syn_add(runs, count, 0, TXT_STYLE_MD_MARKER);
			syn_add(runs, count, pos + 1, (txt_style)((int32_t)TXT_STYLE_MD_HEADING1 + (int32_t)level - 1));
			return 0;
		}
	}

	// Unordered list: - or *.
	if (len >= 2 && (line.p[0] == '-' || line.p[0] == '*') && line.p[1] == ' ')
	{
		syn_add(runs, count, 0, TXT_STYLE_MD_BULLET);
		syn_add(runs, count, 2, TXT_STYLE_NORMAL_TEXT);
		syn_parse_md_inline(line, 2, runs, count);
		return 0;
	}

	// Ordered list: digits followed by ". ".
	if (len >= 3 && line.p[0] >= '0' && line.p[0] <= '9')
	{
		size_t p = 0;
		while (p < len && line.p[p] >= '0' && line.p[p] <= '9')
		{
			p++;
		}
		if (p + 1 < len && line.p[p] == '.' && line.p[p + 1] == ' ')
		{
			syn_add(runs, count, 0, TXT_STYLE_MD_BULLET);
			syn_add(runs, count, p + 2, TXT_STYLE_NORMAL_TEXT);
			syn_parse_md_inline(line, p + 2, runs, count);
			return 0;
		}
	}

	// A normal line with inline formatting.
	syn_parse_md_inline(line, 0, runs, count);
	return 0;
}

uint64_t txt_highlight_line(const txt_language lang, const uint64_t cookie, const dd_string line,
                            const txt_block_slice runs, size_t* count)
{
	LD_CHECK(count != NULL);
	if (lang == TXT_LANG_MARKDOWN)
	{
		return syn_highlight_markdown(cookie, line, runs, count);
	}
	if (lang == TXT_LANG_PLAIN || lang >= TXT_LANG_COUNT)
	{
		syn_highlight_plain(line, runs, count);
		return 0;
	}
	return txt_highlight_code(lang, cookie, line, runs, count);
}

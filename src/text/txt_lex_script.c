// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the lexers of the scripting languages: PowerShell, the Unix shell, CMake, SQL.

#include "txt_lex_internal.h"

// ---------------------------------------------------------------- PowerShell and the shell: strings that hold code

// A string on the stack, in 7 bits: whether it is there, what kind it is, and the parentheses open in its "$(" hole.
// LEX_STRING says its text comes next; without it, the hole's code does.
enum
{
	LEX_SH_WIDTH = 7,
	LEX_SH_PRESENT = 0x01,
	LEX_SH_HERE = 0x02, // PowerShell's @" string
	LEX_SH_DEPTH_ONE = 0x04,
	LEX_SH_DEPTH = 0x7C,
};

// The shell keeps four entries, below its here-document. PowerShell keeps as many as fit.
#define LEX_SHELL_STACK ((1ull << 28) - 1)
#define LEX_SHELL_HEREDOC_SHIFT 28

static uint64_t lex_sh_stack(const txt_lexer* l)
{
	return l->language == TXT_LANG_SHELL ? lex_up(l) & LEX_SHELL_STACK : lex_up(l);
}

static void lex_sh_set_stack(txt_lexer* l, const uint64_t stack)
{
	lex_set_up(l, l->language == TXT_LANG_SHELL ? (lex_up(l) & ~LEX_SHELL_STACK) | (stack & LEX_SHELL_STACK) : stack);
}

static void lex_sh_push(txt_lexer* l, const uint64_t kind)
{
	lex_sh_set_stack(l, lex_sh_stack(l) << LEX_SH_WIDTH | LEX_SH_PRESENT | kind);
	l->state |= LEX_STRING;
}

static void lex_sh_pop(txt_lexer* l)
{
	lex_sh_set_stack(l, lex_sh_stack(l) >> LEX_SH_WIDTH);
	l->state &= ~(uint64_t)LEX_STRING;
}

// "$(" inside a string.
static bool lex_sh_open_hole(txt_lexer* l, txt_token* t, const size_t i)
{
	l->state &= ~(uint64_t)LEX_STRING;
	return lex_emit(l, t, i, i + 2, TXT_TOKEN_HOLE);
}

// Counts a parenthesis inside a hole. True when it was the one that closes the hole.
static bool lex_sh_hole(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint64_t stack = lex_sh_stack(l);
	const uint8_t c = l->text.p[i];
	if (stack == 0)
	{
		return false;
	}
	if (c == '(' && (stack & LEX_SH_DEPTH) != LEX_SH_DEPTH)
	{
		lex_sh_set_stack(l, stack + LEX_SH_DEPTH_ONE);
	}
	else if (c == ')' && (stack & LEX_SH_DEPTH) != 0)
	{
		lex_sh_set_stack(l, stack - LEX_SH_DEPTH_ONE);
	}
	else if (c == ')')
	{
		l->state |= LEX_STRING;
		return lex_emit(l, t, i, i + 1, TXT_TOKEN_HOLE);
	}
	return false;
}

// The end of the PowerShell variable at i, or i when there is none: $name, $env:Path, ${any name}, $_, $?. l->heredoc
// is set once the rest of the line is known to hold no "}", so it is looked for once.
static size_t lex_ps_variable_end(txt_lexer* l, const size_t i)
{
	const uint8_t next = lex_at(l, i + 1);
	if (next == '{')
	{
		const size_t close = l->heredoc == 0 ? txt_lex_find(l, i, "}") : SIZE_MAX;
		l->heredoc = close == SIZE_MAX;
		return close == SIZE_MAX ? i : close + 1;
	}
	if (next == '$' || next == '?' || next == '^')
	{
		return i + 2;
	}
	if (!lex_is_word(next))
	{
		return i;
	}
	const size_t end = lex_word_end(l, i + 1);
	return lex_at(l, end) == ':' && lex_is_word(lex_at(l, end + 1)) ? lex_word_end(l, end + 1) : end;
}

static bool lex_ps_text(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	const bool here = (lex_sh_stack(l) & LEX_SH_HERE) != 0;
	if (here && resumed && start == l->line_start && lex_starts(l, start, "\"@"))
	{
		lex_emit_part(l, t, start, start + 2, TXT_TOKEN_STRING, 0, resumed);
		lex_sh_pop(l);
		return true;
	}
	while (i < l->line_end)
	{
		const uint8_t c = l->text.p[i];
		if (c == '`')
		{
			i += 2;
			continue;
		}
		if (c == '"' && !here)
		{
			if (lex_at(l, i + 1) == '"')
			{
				i += 2;
				continue;
			}
			lex_emit_part(l, t, start, i + 1, TXT_TOKEN_STRING, '`', resumed);
			lex_sh_pop(l);
			return true;
		}
		const bool hole = c == '$' && lex_at(l, i + 1) == '(';
		const size_t variable = c == '$' && !hole ? lex_ps_variable_end(l, i) : i;
		if (!hole && variable == i)
		{
			++i;
			continue;
		}
		if (i > start)
		{
			return lex_emit_part(l, t, start, i, TXT_TOKEN_STRING, '`', resumed);
		}
		return hole ? lex_sh_open_hole(l, t, i) : lex_emit(l, t, i, variable, TXT_TOKEN_VARIABLE);
	}
	return lex_emit_part(l, t, start, l->line_end, TXT_TOKEN_STRING, '`', resumed);
}

// The text of a @' string, which only "'@" at a line's start closes.
static bool lex_ps_literal(txt_lexer* l, txt_token* t)
{
	if (l->pos == l->line_start && lex_starts(l, l->pos, "'@"))
	{
		l->state &= ~(uint64_t)(LEX_CHAR | LEX_TEMPLATE);
		return lex_emit_part(l, t, l->pos, l->pos + 2, TXT_TOKEN_STRING, 0, true);
	}
	return lex_emit_part(l, t, l->pos, l->line_end, TXT_TOKEN_STRING, 0, true);
}

bool txt_lex_powershell(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_BLOCK)
	{
		return txt_lex_block(l, t, l->pos, l->pos, "#>", true);
	}
	if (l->state & LEX_TEMPLATE)
	{
		return lex_ps_literal(l, t);
	}
	if (l->state & LEX_CHAR)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '\'', 0, true, LEX_CHAR, TXT_TOKEN_STRING, true);
	}
	if (l->state & LEX_STRING)
	{
		return lex_ps_text(l, t, l->pos, l->pos, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	const uint8_t next = lex_at(l, i + 1);
	if (lex_is_word_start(c))
	{
		return lex_emit(l, t, i, lex_dashed_end(l, i), TXT_TOKEN_WORD);
	}
	switch (c)
	{
	case '<':
		if (next == '#')
		{
			return txt_lex_block(l, t, i, i + 2, "#>", false);
		}
		break;
	case '#':
		// "a#b" is one word to PowerShell.
		if (!lex_is_word(lex_before(l, i)))
		{
			return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
		}
		break;
	case '\'': return txt_lex_quoted(l, t, i, i + 1, '\'', 0, true, LEX_CHAR, TXT_TOKEN_STRING, false);
	case '"': lex_sh_push(l, 0); return lex_ps_text(l, t, i, i + 1, false);
	case '@':
		// A here-string's text starts on the next line.
		if ((next == '"' || next == '\'') && lex_skip_blanks(l, i + 2) == l->line_end)
		{
			if (next == '"')
			{
				lex_sh_push(l, LEX_SH_HERE);
			}
			else
			{
				l->state |= LEX_CHAR | LEX_TEMPLATE;
			}
			return lex_emit(l, t, i, l->line_end, TXT_TOKEN_STRING);
		}
		if (lex_is_word_start(next))
		{
			return lex_emit(l, t, i, lex_word_end(l, i + 1), TXT_TOKEN_VARIABLE);
		}
		break;
	case '$':
	{
		const size_t end = lex_ps_variable_end(l, i);
		if (end != i)
		{
			return lex_emit(l, t, i, end, TXT_TOKEN_VARIABLE);
		}
		break;
	}
	case '`': return lex_emit(l, t, i, lex_min(i + 2, l->line_end), TXT_TOKEN_PUNCT);
	case '(':
	case ')':
		if (lex_sh_hole(l, t, i))
		{
			return true;
		}
		break;
	default:
		if (lex_starts_number(l, i))
		{
			return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
		}
		break;
	}
	return lex_emit(l, t, i, txt_lex_punct_end(l, i), TXT_TOKEN_PUNCT);
}

// ---------------------------------------------------------------- the Unix shell

// The end of the shell variable at i, or i when there is none: $name, $1, $@, ${name:-other}.
static size_t lex_shell_variable_end(const txt_lexer* l, size_t i)
{
	const size_t start = i;
	const uint8_t next = lex_at(l, i + 1);
	if (next == '{')
	{
		size_t depth = 0;
		for (++i; i < l->line_end; ++i)
		{
			const uint8_t c = l->text.p[i];
			if (c == '\\')
			{
				++i;
			}
			else if (c == '{')
			{
				++depth;
			}
			else if (c == '}' && --depth == 0)
			{
				return i + 1;
			}
		}
		return l->line_end;
	}
	if (lex_is_word_start(next))
	{
		return lex_word_end(l, i + 1);
	}
	return next != 0 && (lex_is_digit(next) || strchr("@*#?-$!", next) != NULL) ? start + 2 : start;
}

static bool lex_shell_text(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	while (i < l->line_end)
	{
		const uint8_t c = l->text.p[i];
		if (c == '\\')
		{
			i += 2;
			continue;
		}
		if (c == '"')
		{
			lex_emit_part(l, t, start, i + 1, TXT_TOKEN_STRING, '\\', resumed);
			lex_sh_pop(l);
			return true;
		}
		const bool hole = c == '$' && lex_at(l, i + 1) == '(';
		const size_t variable = c == '$' && !hole ? lex_shell_variable_end(l, i) : i;
		if (!hole && variable == i)
		{
			++i;
			continue;
		}
		if (i > start)
		{
			return lex_emit_part(l, t, start, i, TXT_TOKEN_STRING, '\\', resumed);
		}
		return hole ? lex_sh_open_hole(l, t, i) : lex_emit(l, t, i, variable, TXT_TOKEN_VARIABLE);
	}
	return lex_emit_part(l, t, start, l->line_end, TXT_TOKEN_STRING, '\\', resumed);
}

// What the state keeps of a here-document: its delimiter's hash, and in the low bit whether tabs may come before it.
static uint64_t lex_shell_delimiter(const uint8_t* p, const size_t len, const bool dash)
{
	return (txt_lex_hash(p, len) >> 39 | 1u) << 1 | dash;
}

static bool lex_shell_heredoc_line(txt_lexer* l, txt_token* t)
{
	const uint64_t want = lex_up(l) >> LEX_SHELL_HEREDOC_SHIFT;
	size_t start = l->pos;
	while ((want & 1) != 0 && lex_at(l, start) == '\t')
	{
		++start;
	}
	if (lex_shell_delimiter(l->text.p + start, l->line_end - start, (want & 1) != 0) == want)
	{
		l->state &= ~(uint64_t)LEX_TEMPLATE;
		lex_set_up(l, lex_up(l) & LEX_SHELL_STACK);
		return lex_emit(l, t, start, l->line_end, TXT_TOKEN_LABEL);
	}
	return lex_emit_part(l, t, l->pos, l->line_end, TXT_TOKEN_STRING, 0, true);
}

// "<<" at i, when it starts a here-document: reads the delimiter after it, for the line's end to apply.
static size_t lex_shell_heredoc(txt_lexer* l, const size_t i)
{
	const bool dash = lex_at(l, i + 2) == '-';
	const size_t end = i + (dash ? 3 : 2);
	size_t at = lex_skip_blanks(l, end);
	// "((1 << 2))" shifts. l->anchor keeps how far along the line an earlier "<<" looked, and in the low bit what it found.
	const bool looked = l->anchor != UINT32_MAX;
	size_t open = looked ? l->anchor & 1 : 0;
	for (size_t k = l->line_start + (looked ? l->anchor >> 1 : 0); k + 1 < i; ++k)
	{
		open = lex_starts(l, k, "((") ? 1 : lex_starts(l, k, "))") ? 0 : open;
	}
	const size_t next = i - lex_min(i, l->line_start + 1);
	if (next < INT32_MAX)
	{
		l->anchor = (uint32_t)(next << 1 | open);
	}
	const uint8_t first = lex_at(l, at);
	if (open != 0 || !(lex_is_word_start(first) || first == '"' || first == '\'' || first == '\\'))
	{
		return end;
	}
	size_t stop;
	if (first == '"' || first == '\'')
	{
		bool closed = false;
		stop = txt_lex_quote_end(l, ++at, first, 0, false, &closed);
		stop -= closed;
	}
	else
	{
		at += first == '\\';
		stop = at;
		while (stop < l->line_end && !lex_is_blank(l->text.p[stop]) && strchr(";|&<>()", l->text.p[stop]) == NULL)
		{
			++stop;
		}
	}
	l->heredoc = lex_shell_delimiter(l->text.p + at, stop - at, dash);
	return end;
}

bool txt_lex_shell(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_TEMPLATE)
	{
		return lex_shell_heredoc_line(l, t);
	}
	if (l->state & LEX_CHAR)
	{
		// LEX_VALUE marks $'...', which alone has escapes.
		return txt_lex_quoted(l, t, l->pos, l->pos, '\'', (l->state & LEX_VALUE) != 0 ? '\\' : 0, false, LEX_CHAR,
		                      TXT_TOKEN_STRING, true);
	}
	if (l->state & LEX_STRING)
	{
		return lex_shell_text(l, t, l->pos, l->pos, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	const uint8_t next = lex_at(l, i + 1);
	if (lex_is_word_start(c))
	{
		return lex_emit(l, t, i, lex_dashed_end(l, i), TXT_TOKEN_WORD);
	}
	switch (c)
	{
	case '#':
	{
		const uint8_t before = lex_before(l, i);
		if (before == 0 || lex_is_blank(before) || strchr(";&|()", before) != NULL)
		{
			return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
		}
		break;
	}
	case '\\': return lex_emit(l, t, i, lex_min(i + 2, l->line_end), TXT_TOKEN_PUNCT);
	case '\'':
		l->state &= ~(uint64_t)LEX_VALUE;
		return txt_lex_quoted(l, t, i, i + 1, '\'', 0, false, LEX_CHAR, TXT_TOKEN_STRING, false);
	case '"': lex_sh_push(l, 0); return lex_shell_text(l, t, i, i + 1, false);
	case '$':
	{
		if (next == '\'')
		{
			l->state |= LEX_VALUE;
			return txt_lex_quoted(l, t, i, i + 2, '\'', '\\', false, LEX_CHAR, TXT_TOKEN_STRING, false);
		}
		const size_t end = lex_shell_variable_end(l, i);
		if (end != i)
		{
			return lex_emit(l, t, i, end, TXT_TOKEN_VARIABLE);
		}
		break;
	}
	case '<':
		if (lex_starts(l, i, "<<<"))
		{
			return lex_emit(l, t, i, i + 3, TXT_TOKEN_PUNCT);
		}
		if (next == '<')
		{
			return lex_emit(l, t, i, lex_shell_heredoc(l, i), TXT_TOKEN_PUNCT);
		}
		break;
	case '(':
	case ')':
		if (lex_sh_hole(l, t, i))
		{
			return true;
		}
		break;
	default:
		if (lex_is_digit(c))
		{
			return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
		}
		break;
	}
	return lex_emit(l, t, i, txt_lex_punct_end(l, i), TXT_TOKEN_PUNCT);
}

void txt_lex_shell_line_end(txt_lexer* l)
{
	if (l->heredoc != 0)
	{
		l->state |= LEX_TEMPLATE;
		lex_set_up(l, (lex_up(l) & LEX_SHELL_STACK) | l->heredoc << LEX_SHELL_HEREDOC_SHIFT);
	}
	if ((l->state & LEX_CHAR) == 0)
	{
		l->state &= ~(uint64_t)LEX_VALUE;
	}
}

// ---------------------------------------------------------------- CMake

// The end of the reference at i, those inside it too - ${A_${B}}, $ENV{PATH}, $CACHE{X} - or i when there is none.
static size_t lex_cmake_reference_end(const txt_lexer* l, const size_t i)
{
	const size_t open = lex_word_end(l, i + 1);
	if (lex_at(l, i) != '$' || lex_at(l, open) != '{' ||
	    !(open == i + 1 || lex_range_is(l, i + 1, open, "ENV") || lex_range_is(l, i + 1, open, "CACHE")))
	{
		return i;
	}
	return txt_lex_balanced_end(l, open, '{', '}');
}

static bool lex_cmake_text(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	while (i < l->line_end)
	{
		const uint8_t c = l->text.p[i];
		if (c == '\\')
		{
			i += 2;
			continue;
		}
		if (c == '"')
		{
			l->state &= ~(uint64_t)LEX_STRING;
			return lex_emit_part(l, t, start, i + 1, TXT_TOKEN_STRING, '\\', resumed);
		}
		const size_t reference = c == '$' ? lex_cmake_reference_end(l, i) : i;
		if (reference == i)
		{
			++i;
			continue;
		}
		return i > start ? lex_emit_part(l, t, start, i, TXT_TOKEN_STRING, '\\', resumed)
		                 : lex_emit(l, t, i, reference, TXT_TOKEN_VARIABLE);
	}
	return lex_emit_part(l, t, start, l->line_end, TXT_TOKEN_STRING, '\\', resumed);
}

// The text of a bracket argument or comment, which "]", as many "=" as opened it and "]" close.
static bool lex_cmake_bracket(txt_lexer* l, txt_token* t, const size_t start, size_t i, const bool resumed)
{
	const size_t want = (size_t)lex_up(l);
	const txt_token_kind kind = (l->state & LEX_BLOCK) != 0 ? TXT_TOKEN_COMMENT : TXT_TOKEN_STRING;
	for (; i < l->line_end; ++i)
	{
		if (l->text.p[i] == ']')
		{
			size_t at = i + 1;
			while (lex_at(l, at) == '=')
			{
				++at;
			}
			if (at - i - 1 == want && lex_at(l, at) == ']')
			{
				l->state = 0;
				return lex_emit_part(l, t, start, at + 1, kind, 0, resumed);
			}
		}
	}
	return lex_emit_part(l, t, start, l->line_end, kind, 0, resumed);
}

// "[", any "=" and "[" at i, from start. False when that is not what is there.
static bool lex_cmake_open_bracket(txt_lexer* l, txt_token* t, const size_t start, const size_t i, const uint64_t flag)
{
	if (lex_at(l, i) != '[')
	{
		return false;
	}
	size_t at = i + 1;
	while (lex_at(l, at) == '=')
	{
		++at;
	}
	if (lex_at(l, at) != '[')
	{
		return false;
	}
	l->state = flag;
	lex_set_up(l, at - i - 1);
	return lex_cmake_bracket(l, t, start, at + 1, false);
}

bool txt_lex_cmake(txt_lexer* l, txt_token* t)
{
	if (l->state & (LEX_BLOCK | LEX_TEMPLATE))
	{
		return lex_cmake_bracket(l, t, l->pos, l->pos, true);
	}
	if (l->state & LEX_STRING)
	{
		return lex_cmake_text(l, t, l->pos, l->pos, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	if (c == '#')
	{
		return lex_cmake_open_bracket(l, t, i, i + 1, LEX_BLOCK) || lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
	}
	if (c == '[' && lex_cmake_open_bracket(l, t, i, i, LEX_TEMPLATE))
	{
		return true;
	}
	if (c == '"')
	{
		l->state |= LEX_STRING;
		return lex_cmake_text(l, t, i, i + 1, false);
	}
	if (lex_is_word_start(c))
	{
		return lex_emit(l, t, i, lex_dashed_end(l, i), TXT_TOKEN_WORD);
	}
	if (lex_is_digit(c))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	const size_t reference = lex_cmake_reference_end(l, i);
	if (reference != i)
	{
		return lex_emit(l, t, i, reference, TXT_TOKEN_VARIABLE);
	}
	return lex_emit(l, t, i, c == '\\' ? lex_min(i + 2, l->line_end) : i + 1, TXT_TOKEN_PUNCT);
}

// ---------------------------------------------------------------- SQL

bool txt_lex_sql(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_BLOCK)
	{
		return txt_lex_block(l, t, l->pos, l->pos, "*/", true);
	}
	static const struct
	{
		uint8_t quote;
		uint8_t flag;
	} quotes[] = {{'\'', LEX_CHAR}, {'"', LEX_STRING}, {'`', LEX_TEMPLATE}};
	for (size_t k = 0; k < sizeof quotes / sizeof quotes[0]; ++k)
	{
		if (l->state & quotes[k].flag)
		{
			return txt_lex_quoted(l, t, l->pos, l->pos, quotes[k].quote, 0, true, quotes[k].flag, TXT_TOKEN_STRING,
			                      true);
		}
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	for (size_t k = 0; k < sizeof quotes / sizeof quotes[0]; ++k)
	{
		if (c == quotes[k].quote)
		{
			return txt_lex_quoted(l, t, i, i + 1, c, 0, true, quotes[k].flag, TXT_TOKEN_STRING, false);
		}
	}
	if (lex_is_word_start(c))
	{
		return lex_emit(l, t, i, lex_word_end(l, i), TXT_TOKEN_WORD);
	}
	if (lex_starts(l, i, "--"))
	{
		return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
	}
	if (lex_starts(l, i, "/*"))
	{
		return txt_lex_block(l, t, i, i + 2, "*/", false);
	}
	if (c == '@' && (lex_is_word_start(lex_at(l, i + 1)) || lex_at(l, i + 1) == '@'))
	{
		return lex_emit(l, t, i, lex_word_end(l, i + 2), TXT_TOKEN_VARIABLE);
	}
	if (lex_starts_number(l, i))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	return lex_emit(l, t, i, txt_lex_punct_end(l, i), TXT_TOKEN_PUNCT);
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the lexers of data and markup: JSON, TOML, YAML, XML, HTML, CSS.

#include "txt_lex_internal.h"

// The first byte that is not blank from i on, 0 at the line's end.
static uint8_t lex_next_byte(const txt_lexer* l, const size_t i)
{
	return lex_at(l, lex_skip_blanks(l, i));
}

// ---------------------------------------------------------------- JSON, with JSONC's comments and JSON5's names

bool txt_lex_json(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_BLOCK)
	{
		return txt_lex_block(l, t, l->pos, l->pos, "*/", true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	if (c == '"' || c == '\'')
	{
		txt_lex_quoted(l, t, i, i + 1, c, '\\', false, LEX_STRING, TXT_TOKEN_STRING, false);
		if (lex_next_byte(l, l->pos) == ':')
		{
			t->kind = TXT_TOKEN_KEY;
		}
		return true;
	}
	if (lex_is_word_start(c) || c == '$')
	{
		const size_t end = lex_word_end(l, i + 1);
		return lex_emit(l, t, i, end, lex_next_byte(l, end) == ':' ? TXT_TOKEN_KEY : TXT_TOKEN_WORD);
	}
	if (lex_starts(l, i, "//"))
	{
		return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
	}
	if (lex_starts(l, i, "/*"))
	{
		return txt_lex_block(l, t, i, i + 2, "*/", false);
	}
	if (lex_starts_number(l, i))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
}

// ---------------------------------------------------------------- TOML

static bool lex_toml_triple(txt_lexer* l, txt_token* t, const size_t start, size_t i, const uint8_t quote,
                            const bool resumed)
{
	const uint64_t flags = LEX_TEMPLATE | (quote == '"' ? LEX_STRING : LEX_CHAR);
	const uint8_t escape = quote == '"' ? '\\' : 0;
	while (i < l->line_end)
	{
		size_t run = 0;
		while (run < 5 && lex_at(l, i + run) == quote)
		{
			++run;
		}
		if (run >= 3)
		{
			// The text may end in one or two quotes of its own.
			l->state &= ~flags;
			return lex_emit_part(l, t, start, i + run, TXT_TOKEN_STRING, escape, resumed);
		}
		i += run != 0 ? run : l->text.p[i] == escape && escape != 0 ? 2 : 1;
	}
	l->state |= flags;
	return lex_emit_part(l, t, start, l->line_end, TXT_TOKEN_STRING, escape, resumed);
}

// The end of the key at i, its parts bare or quoted and joined by points, or i when no "=" follows it.
static size_t lex_toml_key_end(const txt_lexer* l, const size_t i)
{
	size_t end = i;
	for (;;)
	{
		const size_t part = end;
		const uint8_t c = lex_at(l, end);
		if (c == '"' || c == '\'')
		{
			bool closed = false;
			end = txt_lex_quote_end(l, end + 1, c, c == '"' ? '\\' : 0, false, &closed);
		}
		while (lex_is_word(lex_at(l, end)) || lex_at(l, end) == '-')
		{
			++end;
		}
		if (end == part)
		{
			return i;
		}
		if (lex_at(l, end) != '.')
		{
			return lex_next_byte(l, end) == '=' ? end : i;
		}
		++end;
	}
}

bool txt_lex_toml(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_TEMPLATE)
	{
		return lex_toml_triple(l, t, l->pos, l->pos, (l->state & LEX_STRING) != 0 ? '"' : '\'', true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	const uint64_t depth = lex_up(l);
	if (c == '#')
	{
		return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
	}
	if (c == '[' && l->fresh && depth == 0)
	{
		const char* close = lex_at(l, i + 1) == '[' ? "]]" : "]";
		const size_t end = txt_lex_find(l, i, close);
		return lex_emit(l, t, i, end == SIZE_MAX ? l->line_end : end + strlen(close), TXT_TOKEN_TAG);
	}
	const size_t key = lex_toml_key_end(l, i);
	if (key != i)
	{
		return lex_emit(l, t, i, key, TXT_TOKEN_KEY);
	}
	if (c == '"' || c == '\'')
	{
		if (lex_at(l, i + 1) == c && lex_at(l, i + 2) == c)
		{
			return lex_toml_triple(l, t, i, i + 3, c, false);
		}
		return txt_lex_quoted(l, t, i, i + 1, c, c == '"' ? '\\' : 0, false, c == '"' ? LEX_STRING : LEX_CHAR,
		                      TXT_TOKEN_STRING, false);
	}
	if (lex_is_word_start(c))
	{
		return lex_emit(l, t, i, lex_word_end(l, i), TXT_TOKEN_WORD);
	}
	if (lex_is_digit(c))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	if (c == '[' || c == '{')
	{
		lex_set_up(l, depth + 1);
	}
	else if ((c == ']' || c == '}') && depth != 0)
	{
		lex_set_up(l, depth - 1);
	}
	return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
}

void txt_lex_toml_line_end(txt_lexer* l)
{
	if ((l->state & LEX_TEMPLATE) == 0)
	{
		l->state &= ~LEX_FLAGS;
	}
}

// ---------------------------------------------------------------- YAML

// The state's upper bits: how far a block scalar's lines are indented at least, and how many flow brackets are open.
enum
{
	LEX_YAML_NEED = 0xFF,
	LEX_YAML_FLOW_ONE = 0x100,
	LEX_YAML_FLOW = 0xFF00,
	LEX_YAML_DOCUMENT = 1, // l->directive: after "---"
};

static bool lex_yaml_in_flow(const txt_lexer* l)
{
	return (lex_up(l) & LEX_YAML_FLOW) != 0;
}

static bool lex_yaml_flow_mark(const uint8_t c)
{
	return c == ',' || c == '[' || c == ']' || c == '{' || c == '}';
}

// Whether an indicator ends at i: a blank or the line's end follows it, or in a flow a bracket or a comma.
static bool lex_yaml_ends(const txt_lexer* l, const size_t i)
{
	return i >= l->line_end || lex_is_blank(l->text.p[i]) || (lex_yaml_in_flow(l) && lex_yaml_flow_mark(l->text.p[i]));
}

static bool lex_yaml_is_number(const txt_lexer* l, size_t i, const size_t end)
{
	i += i < end && (l->text.p[i] == '-' || l->text.p[i] == '+');
	if (i == end)
	{
		return false;
	}
	const bool hex = i + 2 < end && l->text.p[i] == '0' && l->text.p[i + 1] == 'x';
	const bool octal = i + 2 < end && l->text.p[i] == '0' && l->text.p[i + 1] == 'o';
	bool digit = false;
	bool point = false;
	bool exponent = false;
	for (i += hex || octal ? 2 : 0; i < end; ++i)
	{
		const uint8_t c = l->text.p[i];
		if (lex_is_digit(c) || (hex && (uint8_t)((c | 0x20) - 'a') < 6))
		{
			digit = true;
		}
		else if (c == '.' && !point && !exponent && !hex)
		{
			point = true;
		}
		else if ((c | 0x20) == 'e' && digit && !exponent && !hex)
		{
			exponent = true;
			i += i + 1 < end && (l->text.p[i + 1] == '-' || l->text.p[i + 1] == '+');
			digit = false;
		}
		else
		{
			return false;
		}
	}
	return digit;
}

static bool lex_yaml_is_constant(const txt_lexer* l, const size_t start, const size_t end)
{
	static const char* const words[] = {"true",  "false", "null", "~",  "yes", "no",  "on",   "off",   "True",
	                                    "False", "Null",  "Yes",  "No", "On",  "Off", "TRUE", "FALSE", "NULL"};
	for (size_t i = 0; i < sizeof words / sizeof words[0]; ++i)
	{
		if (lex_range_is(l, start, end, words[i]))
		{
			return true;
		}
	}
	return false;
}

// "|" or ">" at i, its indicators and at most a comment: the lines after it are text while they are indented enough.
// False when that is not what is there.
static bool lex_yaml_block_scalar(txt_lexer* l, txt_token* t, const size_t i)
{
	size_t end = i + 1;
	uint32_t indent = 0;
	for (; lex_at(l, end) == '-' || lex_at(l, end) == '+' || lex_is_digit(lex_at(l, end)); ++end)
	{
		indent = lex_is_digit(l->text.p[end]) ? (uint32_t)(l->text.p[end] - '0') : indent;
	}
	const size_t after = lex_skip_blanks(l, end);
	if (after != l->line_end && !(after > end && l->text.p[after] == '#'))
	{
		return false;
	}
	uint32_t need;
	if (l->directive == LEX_YAML_DOCUMENT)
	{
		need = indent;
	}
	else if (l->anchor != UINT32_MAX)
	{
		need = l->anchor + (indent != 0 ? indent : 1);
	}
	else
	{
		need = (uint32_t)(lex_skip_blanks(l, l->line_start) - l->line_start);
	}
	l->heredoc = (uint64_t)lex_min(need, LEX_YAML_NEED) + 1;
	return lex_emit(l, t, i, end, TXT_TOKEN_PUNCT);
}

static bool lex_yaml_quoted(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint8_t c = l->text.p[i];
	const bool twice = c == '\'';
	txt_lex_quoted(l, t, i, i + 1, c, twice ? 0 : '\\', twice, twice ? LEX_CHAR : LEX_STRING, TXT_TOKEN_STRING, false);
	const size_t colon = lex_skip_blanks(l, l->pos);
	if ((l->state & (LEX_STRING | LEX_CHAR)) == 0 && lex_at(l, colon) == ':' &&
	    (lex_yaml_in_flow(l) || lex_yaml_ends(l, colon + 1)))
	{
		t->kind = TXT_TOKEN_KEY;
		l->anchor = t->column;
	}
	return true;
}

static bool lex_yaml_plain(txt_lexer* l, txt_token* t, const size_t i)
{
	size_t end = i;
	bool key = false;
	for (; end < l->line_end; ++end)
	{
		const uint8_t c = l->text.p[end];
		if (c == ':' && end > i && lex_yaml_ends(l, end + 1))
		{
			key = true;
			break;
		}
		if ((c == '#' && lex_is_blank(lex_before(l, end))) || (lex_yaml_in_flow(l) && lex_yaml_flow_mark(c)))
		{
			break;
		}
	}
	while (end > i + 1 && lex_is_blank(l->text.p[end - 1]))
	{
		--end;
	}
	if (key)
	{
		l->anchor = (uint32_t)(i - l->line_start);
		return lex_emit(l, t, i, end, TXT_TOKEN_KEY);
	}
	return lex_emit(l, t, i, lex_max(end, i + 1),
	                lex_yaml_is_number(l, i, end)     ? TXT_TOKEN_NUMBER
	                : lex_yaml_is_constant(l, i, end) ? TXT_TOKEN_WORD
	                                                  : TXT_TOKEN_TEXT);
}

bool txt_lex_yaml(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_STRING)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '"', '\\', false, LEX_STRING, TXT_TOKEN_STRING, true);
	}
	if (l->state & LEX_CHAR)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '\'', 0, true, LEX_CHAR, TXT_TOKEN_STRING, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const bool document = i == l->line_start && (lex_starts(l, i, "---") || lex_starts(l, i, "...")) &&
	                      lex_yaml_ends(l, i + 3);
	if (l->state & LEX_TEMPLATE)
	{
		if (i - l->line_start >= (lex_up(l) & LEX_YAML_NEED) && !document)
		{
			return lex_emit_part(l, t, l->pos, l->line_end, TXT_TOKEN_STRING, 0, true);
		}
		l->state = 0;
	}
	if (document)
	{
		l->directive = LEX_YAML_DOCUMENT;
		return lex_emit(l, t, i, i + 3, TXT_TOKEN_PUNCT);
	}
	const uint8_t c = l->text.p[i];
	switch (c)
	{
	case '#':
		if (i == l->line_start || lex_is_blank(l->text.p[i - 1]))
		{
			return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
		}
		break;
	case '"':
	case '\'': return lex_yaml_quoted(l, t, i);
	case '-':
	case '?':
		if (lex_yaml_ends(l, i + 1))
		{
			l->anchor = (uint32_t)(i - l->line_start);
			return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
		}
		break;
	case ':':
		if (lex_yaml_ends(l, i + 1) || lex_before(l, i) == '"' || lex_before(l, i) == '\'')
		{
			return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
		}
		break;
	case '[':
	case '{':
		if ((lex_up(l) & LEX_YAML_FLOW) != LEX_YAML_FLOW)
		{
			lex_set_up(l, lex_up(l) + LEX_YAML_FLOW_ONE);
		}
		return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
	case ']':
	case '}':
	case ',':
		if (lex_yaml_in_flow(l))
		{
			lex_set_up(l, lex_up(l) - (c == ',' ? 0 : LEX_YAML_FLOW_ONE));
			return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
		}
		break;
	case '&':
	case '*':
	case '!':
	{
		size_t end = i + 1;
		while (!lex_yaml_ends(l, end))
		{
			++end;
		}
		return lex_emit(l, t, i, end, TXT_TOKEN_LABEL);
	}
	case '|':
	case '>':
		if (!lex_yaml_in_flow(l) && lex_yaml_block_scalar(l, t, i))
		{
			return true;
		}
		break;
	default: break;
	}
	return lex_yaml_plain(l, t, i);
}

void txt_lex_yaml_line_end(txt_lexer* l)
{
	if (l->heredoc != 0)
	{
		l->state = LEX_TEMPLATE;
		lex_set_up(l, l->heredoc - 1);
	}
}

// ---------------------------------------------------------------- XML and HTML

// The end of a name in a tag, which may hold what a framework puts in one: "v-on:click.once", "@click", "#slot".
static size_t lex_markup_name_end(const txt_lexer* l, size_t i)
{
	while (i < l->line_end && !lex_is_blank(l->text.p[i]) && strchr("=>/\"'<", l->text.p[i]) == NULL)
	{
		++i;
	}
	return i;
}

// Whether the tag's name is one whose text is in another language.
static bool lex_markup_is(const txt_lexer* l, const size_t start, const size_t end, const char* name)
{
	if (end - start != strlen(name))
	{
		return false;
	}
	for (size_t i = start; i < end; ++i)
	{
		if ((l->text.p[i] | 0x20) != name[i - start])
		{
			return false;
		}
	}
	return true;
}

static bool lex_markup_tag(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint8_t c = l->text.p[i];
	const uint8_t next = lex_at(l, i + 1);
	if (c == '>' || ((c == '/' || c == '?') && next == '>'))
	{
		const uint64_t embed = (l->state & LEX_VALUE) != 0  ? LEX_EMBED_SCRIPT
		                       : (l->state & LEX_LINE) != 0 ? LEX_EMBED_STYLE
		                                                    : 0;
		l->state = embed << LEX_EMBED_SHIFT;
		lex_emit(l, t, i, i + (c == '>' ? 1 : 2), TXT_TOKEN_TAG);
		if (embed != 0)
		{
			txt_lex_find_embed_end(l);
		}
		return true;
	}
	if (c == '"' || c == '\'')
	{
		return txt_lex_quoted(l, t, i, i + 1, c, 0, false, c == '"' ? LEX_STRING : LEX_CHAR, TXT_TOKEN_STRING, false);
	}
	if (c == '=')
	{
		return lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT);
	}
	size_t before = i;
	while (before > l->line_start && lex_is_blank(l->text.p[before - 1]))
	{
		--before;
	}
	if (lex_before(l, before) == '=')
	{
		size_t end = i;
		while (end < l->line_end && !lex_is_blank(l->text.p[end]) && l->text.p[end] != '>')
		{
			++end;
		}
		return lex_emit(l, t, i, end, TXT_TOKEN_STRING);
	}
	const size_t end = lex_markup_name_end(l, i);
	return end == i ? lex_emit(l, t, i, i + 1, TXT_TOKEN_PUNCT) : lex_emit(l, t, i, end, TXT_TOKEN_KEY);
}

// "<![CDATA[" to "]]>", whose text is only text.
static bool lex_markup_cdata(txt_lexer* l, txt_token* t)
{
	const size_t close = txt_lex_find(l, l->pos, "]]>");
	if (close == l->pos)
	{
		l->state &= ~(uint64_t)LEX_TEMPLATE;
		return lex_emit(l, t, close, close + 3, TXT_TOKEN_TAG);
	}
	return lex_emit_part(l, t, l->pos, close == SIZE_MAX ? l->line_end : close, TXT_TOKEN_TEXT, 0, true);
}

static bool lex_markup_open(txt_lexer* l, txt_token* t, const size_t i)
{
	if (lex_starts(l, i, "<!--"))
	{
		return txt_lex_block(l, t, i, i + 4, "-->", false);
	}
	if (lex_starts(l, i, "<![CDATA["))
	{
		l->state |= LEX_TEMPLATE;
		return lex_emit(l, t, i, i + 9, TXT_TOKEN_TAG);
	}
	const uint8_t next = lex_at(l, i + 1);
	const size_t name = i + (next == '/' || next == '!' || next == '?' ? 2 : 1);
	size_t end = lex_markup_name_end(l, name);
	if (next == '?' && end > name && l->text.p[end - 1] == '?')
	{
		--end;
	}
	l->state |= LEX_TAG | (name == i + 2 ? LEX_DIRECTIVE : 0);
	if (l->language == TXT_LANG_HTML && name == i + 1)
	{
		l->state |= lex_markup_is(l, name, end, "script")  ? LEX_VALUE
		            : lex_markup_is(l, name, end, "style") ? LEX_LINE
		                                                   : 0;
	}
	return lex_emit(l, t, i, end, TXT_TOKEN_TAG);
}

bool txt_lex_markup(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_BLOCK)
	{
		return txt_lex_block(l, t, l->pos, l->pos, "-->", true);
	}
	if (l->state & LEX_TEMPLATE)
	{
		return lex_markup_cdata(l, t);
	}
	if (l->state & LEX_STRING)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '"', 0, false, LEX_STRING, TXT_TOKEN_STRING, true);
	}
	if (l->state & LEX_CHAR)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '\'', 0, false, LEX_CHAR, TXT_TOKEN_STRING, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	if (l->state & LEX_TAG)
	{
		return lex_markup_tag(l, t, i);
	}
	const uint8_t c = l->text.p[i];
	const uint8_t next = lex_at(l, i + 1);
	if (c == '<' && (lex_is_word_start(next) || next == '/' || next == '!' || next == '?'))
	{
		return lex_markup_open(l, t, i);
	}
	if (c == '&')
	{
		const size_t name = i + (next == '#' ? 2 : 1);
		const size_t end = lex_word_end(l, name);
		if (end > name && lex_at(l, end) == ';')
		{
			return lex_emit(l, t, i, end + 1, TXT_TOKEN_LABEL);
		}
	}
	size_t end = i + 1;
	while (end < l->line_end && l->text.p[end] != '<' && l->text.p[end] != '&')
	{
		++end;
	}
	return lex_emit(l, t, i, end, TXT_TOKEN_TEXT);
}

// ---------------------------------------------------------------- CSS, with SCSS and Less

// How many braces are open, in the state's upper bits. Those above are HTML's.
#define LEX_CSS_DEPTH 0xFFFFull

static uint64_t lex_css_depth(const txt_lexer* l)
{
	return lex_up(l) & LEX_CSS_DEPTH;
}

// Starts a statement, inside depth braces.
static void lex_css_statement(txt_lexer* l, const uint64_t depth)
{
	l->state = (l->state & LEX_EMBED_MASK) | (depth < LEX_CSS_DEPTH ? depth : LEX_CSS_DEPTH) << LEX_UP;
}

static size_t lex_css_name_end(const txt_lexer* l, size_t i)
{
	while (i < l->line_end && (lex_is_word(l->text.p[i]) || l->text.p[i] == '-'))
	{
		++i;
	}
	return i;
}

// Whether the name from start to end is a property, or a variable being set, and not the start of a selector.
static bool lex_css_is_property(const txt_lexer* l, const size_t start, const size_t end)
{
	const uint8_t c = l->text.p[start];
	if (lex_next_byte(l, end) != ':' || (lex_css_depth(l) == 0 && c != '$' && c != '@' && !lex_starts(l, start, "--")))
	{
		return false;
	}
	for (size_t i = end; i < l->line_end && l->text.p[i] != ';' && l->text.p[i] != '}'; ++i)
	{
		// "a:hover {", but not SCSS's "width: #{$w}".
		if (l->text.p[i] == '{' && l->text.p[i - 1] != '#')
		{
			return false;
		}
	}
	return true;
}

static bool lex_css_name(txt_lexer* l, txt_token* t, const size_t i)
{
	const uint8_t c = l->text.p[i];
	const size_t end = lex_css_name_end(l, i + 1);
	if ((l->state & (LEX_VALUE | LEX_TAG)) != 0)
	{
		const bool variable = c == '$' || c == '@' || lex_starts(l, i, "--");
		return lex_emit(l, t, i, end, variable ? TXT_TOKEN_VARIABLE : TXT_TOKEN_WORD);
	}
	if (lex_css_is_property(l, i, end))
	{
		l->state |= LEX_VALUE;
		return lex_emit(l, t, i, end, c == '$' || c == '@' ? TXT_TOKEN_VARIABLE : TXT_TOKEN_KEY);
	}
	l->state |= LEX_TAG;
	return lex_emit(l, t, i, end, c == '$' ? TXT_TOKEN_VARIABLE : TXT_TOKEN_WORD);
}

bool txt_lex_css(txt_lexer* l, txt_token* t)
{
	if (l->state & LEX_BLOCK)
	{
		return txt_lex_block(l, t, l->pos, l->pos, "*/", true);
	}
	if (l->state & LEX_STRING)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '"', '\\', false, LEX_STRING, TXT_TOKEN_STRING, true);
	}
	if (l->state & LEX_CHAR)
	{
		return txt_lex_quoted(l, t, l->pos, l->pos, '\'', '\\', false, LEX_CHAR, TXT_TOKEN_STRING, true);
	}
	const size_t i = lex_skip_blanks(l, l->pos);
	if (i == l->line_end)
	{
		return lex_line_done(l);
	}
	const uint8_t c = l->text.p[i];
	const uint8_t next = lex_at(l, i + 1);
	if (c == '"' || c == '\'')
	{
		return txt_lex_quoted(l, t, i, i + 1, c, '\\', false, c == '"' ? LEX_STRING : LEX_CHAR, TXT_TOKEN_STRING,
		                      false);
	}
	if (i >= l->line_start + 4 && c != ')' && memcmp(l->text.p + i - 4, "url(", 4) == 0)
	{
		const size_t close = txt_lex_find(l, i, ")");
		return lex_emit(l, t, i, close == SIZE_MAX ? l->line_end : close, TXT_TOKEN_STRING);
	}
	if (c == '/' && next == '*')
	{
		return txt_lex_block(l, t, i, i + 2, "*/", false);
	}
	if (c == '/' && next == '/')
	{
		return lex_emit(l, t, i, l->line_end, TXT_TOKEN_COMMENT);
	}
	if (lex_is_word_start(c) || ((c == '$' || c == '@') && (lex_is_word_start(next) || next == '-')) ||
	    (c == '-' && (next == '-' || lex_is_word_start(next))))
	{
		return lex_css_name(l, t, i);
	}
	if (lex_starts_number(l, i))
	{
		return lex_emit(l, t, i, txt_lex_number_end(l, i), TXT_TOKEN_NUMBER);
	}
	if (c == '#' && (l->state & LEX_VALUE) != 0 && lex_is_word(next))
	{
		return lex_emit(l, t, i, lex_word_end(l, i + 1), TXT_TOKEN_NUMBER);
	}
	if (c == '{' && lex_before(l, i) == '#')
	{
		// SCSS's "#{$name}" is part of what it is in.
		return lex_emit(l, t, i, txt_lex_balanced_end(l, i, '{', '}'), TXT_TOKEN_VARIABLE);
	}
	if (c == '{')
	{
		lex_css_statement(l, lex_css_depth(l) + 1);
	}
	else if (c == '}')
	{
		lex_css_statement(l, lex_css_depth(l) - (lex_css_depth(l) != 0));
	}
	else if (c == ';')
	{
		lex_css_statement(l, lex_css_depth(l));
	}
	else if ((l->state & LEX_VALUE) == 0)
	{
		l->state |= LEX_TAG;
	}
	return lex_emit(l, t, i, c == '\\' ? lex_min(i + 2, l->line_end) : i + 1, TXT_TOKEN_PUNCT);
}

void txt_lex_css_line_end(txt_lexer* l)
{
	if (!txt_lex_spliced(l))
	{
		l->state &= ~(uint64_t)(LEX_STRING | LEX_CHAR);
	}
}

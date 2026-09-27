// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the lexer's lines, what its languages share, and which language a file is in.

#include "txt_lex_internal.h"

bool txt_lex_spliced(const txt_lexer* l)
{
	size_t end = l->line_end;
	while (end > l->line_start && lex_is_blank(l->text.p[end - 1]))
	{
		--end;
	}
	return end > l->line_start && l->text.p[end - 1] == '\\';
}

size_t txt_lex_quote_end(const txt_lexer* l, size_t i, const uint8_t quote, const uint8_t escape, const bool doubled,
                         bool* closed)
{
	const uint8_t* p = l->text.p;
	const size_t end = l->line_end;
	while (i < end)
	{
		if (p[i] == quote)
		{
			if (!doubled || lex_at(l, i + 1) != quote)
			{
				*closed = true;
				return i + 1;
			}
			i += 2;
		}
		else if (p[i] == escape && escape != 0)
		{
			i += 2;
		}
		else
		{
			++i;
		}
	}
	*closed = false;
	return end;
}

bool txt_lex_quoted(txt_lexer* l, txt_token* t, const size_t start, const size_t from, const uint8_t quote,
                    const uint8_t escape, const bool doubled, const uint64_t flag, const txt_token_kind kind,
                    const bool resumed)
{
	bool closed = false;
	const size_t end = txt_lex_quote_end(l, from, quote, escape, doubled, &closed);
	lex_emit_part(l, t, start, end, kind, escape, resumed);
	if (closed)
	{
		l->state &= ~flag;
	}
	else
	{
		l->state |= flag;
	}
	return true;
}

size_t txt_lex_find(const txt_lexer* l, size_t i, const char* close)
{
	const size_t len = strlen(close);
	while (i + len <= l->line_end)
	{
		const uint8_t* at = memchr(l->text.p + i, close[0], l->line_end - len + 1 - i);
		if (at == NULL)
		{
			break;
		}
		if (memcmp(at, close, len) == 0)
		{
			return (size_t)(at - l->text.p);
		}
		i = (size_t)(at - l->text.p) + 1;
	}
	return SIZE_MAX;
}

bool txt_lex_block(txt_lexer* l, txt_token* t, const size_t start, const size_t from, const char* close,
                   const bool resumed)
{
	const size_t at = txt_lex_find(l, from, close);
	lex_emit_part(l, t, start, at == SIZE_MAX ? l->line_end : at + strlen(close), TXT_TOKEN_COMMENT, 0, resumed);
	if (at == SIZE_MAX)
	{
		l->state |= LEX_BLOCK;
	}
	else
	{
		l->state &= ~(uint64_t)LEX_BLOCK;
	}
	return true;
}

size_t txt_lex_number_end(const txt_lexer* l, const size_t i)
{
	const txt_language lang = l->language;
	const bool c_like = lang == TXT_LANG_C || lang == TXT_LANG_CPP;
	const bool hex = lex_at(l, i) == '0' && (lex_at(l, i + 1) | 0x20) == 'x';
	size_t j = i;
	while (j < l->line_end)
	{
		const uint8_t c = l->text.p[j];
		if (lex_is_word(c))
		{
			++j;
			continue;
		}
		const uint8_t next = lex_at(l, j + 1);
		if (c == '.')
		{
			// "0..10" is a range and "1.max()" a call; "1." and "1.e5" are numbers, and so in C is "1.f".
			const bool exponent = (lang == TXT_LANG_PYTHON || lang == TXT_LANG_JAVASCRIPT ||
			                       lang == TXT_LANG_TYPESCRIPT || lang == TXT_LANG_GO) &&
			                      (next | 0x20) == 'e' &&
			                      (lex_is_digit(lex_at(l, j + 2)) || lex_at(l, j + 2) == '-' ||
			                       lex_at(l, j + 2) == '+');
			if (c_like ? next != '.' : lex_is_digit(next) || exponent || (next != '.' && !lex_is_word_start(next)))
			{
				++j;
				continue;
			}
			break;
		}
		if ((c == '+' || c == '-') && j > i + 1)
		{
			const uint8_t mark = l->text.p[j - 1] | 0x20;
			const uint8_t before = l->text.p[j - 2];
			if (lex_is_digit(next) && (mark == (hex ? 'p' : 'e')) &&
			    (before == '.' || before == '_' || lex_is_digit(before) ||
			     (hex && (uint8_t)((before | 0x20) - 'a') < 6)))
			{
				++j;
				continue;
			}
		}
		if (c == '\'' && c_like && j > i && lex_is_word(next))
		{
			++j;
			continue;
		}
		if (lang == TXT_LANG_TOML && (c == '-' || c == ':') && lex_is_digit(next))
		{
			++j;
			continue;
		}
		if (lang == TXT_LANG_CSS && c == '%')
		{
			return j + 1;
		}
		break;
	}
	return j;
}

#define LEX_BIT(lang) (1u << (lang))
#define LEX_JS (LEX_BIT(TXT_LANG_JAVASCRIPT) | LEX_BIT(TXT_LANG_TYPESCRIPT))
#define LEX_CC (LEX_BIT(TXT_LANG_C) | LEX_BIT(TXT_LANG_CPP))
#define LEX_CODE                                                                                                       \
	(LEX_JS | LEX_CC | LEX_BIT(TXT_LANG_RUST) | LEX_BIT(TXT_LANG_CSHARP) | LEX_BIT(TXT_LANG_GO) |                      \
	 LEX_BIT(TXT_LANG_PYTHON))

typedef struct lex_operator
{
	char text[5];
	uint32_t languages;
} lex_operator;

// Longest first. ">>" is absent, so it stays two tokens, and "**" is only where it is a power, not two pointers.
static const lex_operator lex_operators[] = {
	{"...", LEX_CODE},
	{"<=>", LEX_BIT(TXT_LANG_CPP)},
	{"->*", LEX_BIT(TXT_LANG_CPP)},
	{"===", LEX_JS},
	{"!==", LEX_JS},
	{"**=", LEX_JS | LEX_BIT(TXT_LANG_PYTHON)},
	{"&&=", LEX_JS},
	{"||=", LEX_JS},
	{"?\?=", LEX_JS | LEX_BIT(TXT_LANG_CSHARP)},
	{"&^=", LEX_BIT(TXT_LANG_GO)},
	{"//=", LEX_BIT(TXT_LANG_PYTHON)},
	{"..=", LEX_BIT(TXT_LANG_RUST)},
	{"<<=", LEX_CODE},
	{">>=", LEX_CODE},
	{"::", LEX_BIT(TXT_LANG_CPP) | LEX_BIT(TXT_LANG_CSHARP) | LEX_BIT(TXT_LANG_RUST) | LEX_BIT(TXT_LANG_POWERSHELL) |
               LEX_BIT(TXT_LANG_SQL)},
	{"->", LEX_CC | LEX_BIT(TXT_LANG_RUST) | LEX_BIT(TXT_LANG_CSHARP) | LEX_BIT(TXT_LANG_PYTHON)},
	{"=>", LEX_JS | LEX_BIT(TXT_LANG_RUST) | LEX_BIT(TXT_LANG_CSHARP)},
	{"<-", LEX_BIT(TXT_LANG_GO)},
	{":=", LEX_BIT(TXT_LANG_GO) | LEX_BIT(TXT_LANG_PYTHON)},
	{"&^", LEX_BIT(TXT_LANG_GO)},
	{"//", LEX_BIT(TXT_LANG_PYTHON)},
	{"**", LEX_JS | LEX_BIT(TXT_LANG_PYTHON)},
	{"..", LEX_BIT(TXT_LANG_RUST) | LEX_BIT(TXT_LANG_CSHARP) | LEX_BIT(TXT_LANG_POWERSHELL)},
	{".*", LEX_BIT(TXT_LANG_CPP)},
	{"##", LEX_CC},
	{"?\?", LEX_JS | LEX_BIT(TXT_LANG_CSHARP) | LEX_BIT(TXT_LANG_POWERSHELL)},
	{"++", LEX_CODE | LEX_BIT(TXT_LANG_POWERSHELL)},
	{"--", LEX_CODE | LEX_BIT(TXT_LANG_POWERSHELL)},
	{"&&", LEX_CODE | LEX_BIT(TXT_LANG_POWERSHELL) | LEX_BIT(TXT_LANG_SHELL)},
	{"||", LEX_CODE | LEX_BIT(TXT_LANG_POWERSHELL) | LEX_BIT(TXT_LANG_SHELL) | LEX_BIT(TXT_LANG_SQL)},
	{"<<", LEX_CODE},
	{"==", LEX_CODE | LEX_BIT(TXT_LANG_SHELL)},
	{"!=", LEX_CODE | LEX_BIT(TXT_LANG_SHELL) | LEX_BIT(TXT_LANG_SQL)},
	{"<=", LEX_CODE | LEX_BIT(TXT_LANG_SQL)},
	{">=", LEX_CODE | LEX_BIT(TXT_LANG_SQL)},
	{"+=", LEX_CODE | LEX_BIT(TXT_LANG_POWERSHELL) | LEX_BIT(TXT_LANG_SHELL)},
	{"-=", LEX_CODE | LEX_BIT(TXT_LANG_POWERSHELL)},
	{"*=", LEX_CODE | LEX_BIT(TXT_LANG_POWERSHELL)},
	{"/=", LEX_CODE | LEX_BIT(TXT_LANG_POWERSHELL)},
	{"%=", LEX_CODE | LEX_BIT(TXT_LANG_POWERSHELL)},
	{"&=", LEX_CODE},
	{"|=", LEX_CODE},
	{"^=", LEX_CODE},
	{"@=", LEX_BIT(TXT_LANG_PYTHON)},
};

size_t txt_lex_punct_end(const txt_lexer* l, const size_t i)
{
	const uint8_t c = l->text.p[i];
	const uint8_t next = lex_at(l, i + 1);
	// An operator of more than one byte goes on with one of these.
	if (next == 0 || strchr("=<>&|+-*./:?#^", next) == NULL || strchr("()[]{};,~$`\\", c) != NULL)
	{
		return i + 1;
	}
	if (c == '?' && next == '.' && (LEX_BIT(l->language) & (LEX_JS | LEX_BIT(TXT_LANG_CSHARP))) != 0)
	{
		return lex_is_digit(lex_at(l, i + 2)) ? i + 1 : i + 2;
	}
	for (size_t k = 0; k < sizeof lex_operators / sizeof lex_operators[0]; ++k)
	{
		const lex_operator* op = &lex_operators[k];
		if (op->text[0] == (char)c && (op->languages & LEX_BIT(l->language)) != 0 && lex_starts(l, i, op->text))
		{
			return i + strlen(op->text);
		}
	}
	return i + 1;
}

size_t txt_lex_balanced_end(const txt_lexer* l, size_t i, const uint8_t open, const uint8_t close)
{
	size_t depth = 0;
	for (; i < l->line_end; ++i)
	{
		if (l->text.p[i] == open)
		{
			++depth;
		}
		else if (l->text.p[i] == close && --depth == 0)
		{
			return i + 1;
		}
	}
	return l->line_end;
}

uint64_t txt_lex_hash(const uint8_t* p, const size_t len)
{
	uint64_t hash = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < len; ++i)
	{
		hash = (hash ^ p[i]) * 0x100000001b3ull;
	}
	return hash;
}

void txt_lex_find_embed_end(txt_lexer* l)
{
	const uint64_t embed = l->state >> LEX_EMBED_SHIFT;
	const char* name = embed == LEX_EMBED_SCRIPT ? "</script" : "</style";
	const size_t len = strlen(name);
	for (size_t i = l->pos; i + len <= l->line_end; ++i)
	{
		size_t n = 0;
		while (n < len && (l->text.p[i + n] == (uint8_t)name[n] || (n > 1 && (l->text.p[i + n] | 0x20) == name[n])))
		{
			++n;
		}
		if (n == len)
		{
			l->embed_end = l->line_end;
			l->line_end = i;
			return;
		}
	}
}

static uint64_t lex_embed(const txt_lexer* l)
{
	return l->language == TXT_LANG_HTML ? l->state >> LEX_EMBED_SHIFT : 0;
}

static void lex_start_line(txt_lexer* l, const size_t start)
{
	const size_t left = l->text.len - start;
	const uint8_t* newline = left != 0 ? memchr(l->text.p + start, '\n', left) : NULL;
	size_t end = newline != NULL ? (size_t)(newline - l->text.p) : l->text.len;
	l->next_line = end + 1;
	while (end > start && l->text.p[end - 1] == '\r')
	{
		--end;
	}
	l->line_start = start;
	l->line_end = end;
	l->pos = start;
	l->embed_end = 0;
	l->heredoc = 0;
	l->anchor = UINT32_MAX;
	l->directive = 0;
	l->first = true;
	l->fresh = true;
	if (lex_embed(l) != 0)
	{
		txt_lex_find_embed_end(l);
	}
}

void txt_lex_init(txt_lexer* lexer, const txt_language language, const uint64_t state, const dd_string text)
{
	*lexer = (txt_lexer){.text = text, .state = state, .language = language};
	lex_start_line(lexer, 0);
	if (state == 0 && lex_starts(lexer, 0, "\xEF\xBB\xBF"))
	{
		lexer->pos = 3;
	}
}

static bool lex_token(txt_lexer* l, txt_token* t)
{
	switch (l->language)
	{
	case TXT_LANG_C:
	case TXT_LANG_CPP: return txt_lex_c(l, t);
	case TXT_LANG_RUST: return txt_lex_rust(l, t);
	case TXT_LANG_CSHARP: return txt_lex_csharp(l, t);
	case TXT_LANG_TYPESCRIPT: return txt_lex_javascript(l, t, false);
	case TXT_LANG_JAVASCRIPT: return txt_lex_javascript(l, t, true);
	case TXT_LANG_PYTHON: return txt_lex_python(l, t);
	case TXT_LANG_POWERSHELL: return txt_lex_powershell(l, t);
	case TXT_LANG_GO: return txt_lex_go(l, t);
	case TXT_LANG_JSON: return txt_lex_json(l, t);
	case TXT_LANG_CMAKE: return txt_lex_cmake(l, t);
	case TXT_LANG_TOML: return txt_lex_toml(l, t);
	case TXT_LANG_YAML: return txt_lex_yaml(l, t);
	case TXT_LANG_XML: return txt_lex_markup(l, t);
	case TXT_LANG_HTML:
		switch (lex_embed(l))
		{
		case LEX_EMBED_SCRIPT: return txt_lex_javascript(l, t, true);
		case LEX_EMBED_STYLE: return txt_lex_css(l, t);
		default: return txt_lex_markup(l, t);
		}
	case TXT_LANG_CSS: return txt_lex_css(l, t);
	case TXT_LANG_SHELL: return txt_lex_shell(l, t);
	case TXT_LANG_SQL: return txt_lex_sql(l, t);
	case TXT_LANG_PLAIN:
	case TXT_LANG_MARKDOWN:
	case TXT_LANG_COUNT: break;
	}
	return lex_line_done(l);
}

// What the next line inherits. A language not named here inherits all it left open.
static void lex_end_line(txt_lexer* l)
{
	switch (l->language)
	{
	case TXT_LANG_C:
	case TXT_LANG_CPP: txt_lex_c_line_end(l); break;
	case TXT_LANG_CSHARP: txt_lex_csharp_line_end(l); break;
	case TXT_LANG_TYPESCRIPT:
	case TXT_LANG_JAVASCRIPT: txt_lex_javascript_line_end(l); break;
	case TXT_LANG_PYTHON: txt_lex_python_line_end(l); break;
	case TXT_LANG_GO:
	case TXT_LANG_JSON: l->state &= LEX_BLOCK | LEX_TEMPLATE; break;
	case TXT_LANG_TOML: txt_lex_toml_line_end(l); break;
	case TXT_LANG_YAML: txt_lex_yaml_line_end(l); break;
	case TXT_LANG_HTML:
		if (lex_embed(l) == LEX_EMBED_SCRIPT)
		{
			txt_lex_javascript_line_end(l);
		}
		else if (lex_embed(l) == LEX_EMBED_STYLE)
		{
			txt_lex_css_line_end(l);
		}
		break;
	case TXT_LANG_CSS: txt_lex_css_line_end(l); break;
	case TXT_LANG_SHELL: txt_lex_shell_line_end(l); break;
	case TXT_LANG_PLAIN:
	case TXT_LANG_MARKDOWN:
	case TXT_LANG_RUST:
	case TXT_LANG_POWERSHELL:
	case TXT_LANG_CMAKE:
	case TXT_LANG_XML:
	case TXT_LANG_SQL:
	case TXT_LANG_COUNT: break;
	}
}

bool txt_lex_next(txt_lexer* lexer, txt_token* token)
{
	while (lexer->next_line != SIZE_MAX)
	{
		if (lexer->pos < lexer->line_end)
		{
			if (lex_token(lexer, token))
			{
				return true;
			}
			continue;
		}
		if (lexer->embed_end != 0)
		{
			// The script or the style ends here, and its closing tag is markup again.
			lexer->line_end = lexer->embed_end;
			lexer->embed_end = 0;
			lexer->heredoc = 0;
			lexer->state = 0;
			continue;
		}
		lex_end_line(lexer);
		if (lexer->next_line > lexer->text.len)
		{
			lexer->next_line = SIZE_MAX;
			break;
		}
		lex_start_line(lexer, lexer->next_line);
		++lexer->line;
	}
	*token = (txt_token){
		.offset = lexer->text.len,
		.line = lexer->line,
		.column = (uint32_t)(lexer->text.len - lexer->line_start),
		.kind = TXT_TOKEN_END,
	};
	return false;
}

uint64_t txt_lex_state(const txt_lexer* lexer)
{
	return lexer->state;
}

typedef struct lex_extension
{
	const char* name;
	txt_language language;
} lex_extension;

static const lex_extension lex_extensions[] = {
	{"md", TXT_LANG_MARKDOWN},
	{"markdown", TXT_LANG_MARKDOWN},
	{"c", TXT_LANG_C},
	{"cpp", TXT_LANG_CPP},
	{"cxx", TXT_LANG_CPP},
	{"cc", TXT_LANG_CPP},
	{"h", TXT_LANG_CPP},
	{"hh", TXT_LANG_CPP},
	{"hpp", TXT_LANG_CPP},
	{"hxx", TXT_LANG_CPP},
	{"inl", TXT_LANG_CPP},
	{"ixx", TXT_LANG_CPP},
	{"cppm", TXT_LANG_CPP},
	{"in", TXT_LANG_CPP},
	{"m", TXT_LANG_CPP},
	{"mm", TXT_LANG_CPP},
	{"tpp", TXT_LANG_CPP},
	{"ipp", TXT_LANG_CPP},
	{"cu", TXT_LANG_CPP},
	{"cuh", TXT_LANG_CPP},
	{"rs", TXT_LANG_RUST},
	{"cs", TXT_LANG_CSHARP},
	{"csx", TXT_LANG_CSHARP},
	{"ts", TXT_LANG_TYPESCRIPT},
	{"mts", TXT_LANG_TYPESCRIPT},
	{"cts", TXT_LANG_TYPESCRIPT},
	{"tsx", TXT_LANG_JAVASCRIPT},
	{"js", TXT_LANG_JAVASCRIPT},
	{"jsx", TXT_LANG_JAVASCRIPT},
	{"mjs", TXT_LANG_JAVASCRIPT},
	{"cjs", TXT_LANG_JAVASCRIPT},
	{"py", TXT_LANG_PYTHON},
	{"pyw", TXT_LANG_PYTHON},
	{"pyi", TXT_LANG_PYTHON},
	{"ps1", TXT_LANG_POWERSHELL},
	{"psm1", TXT_LANG_POWERSHELL},
	{"psd1", TXT_LANG_POWERSHELL},
	{"go", TXT_LANG_GO},
	{"json", TXT_LANG_JSON},
	{"jsonc", TXT_LANG_JSON},
	{"json5", TXT_LANG_JSON},
	{"cmake", TXT_LANG_CMAKE},
	{"toml", TXT_LANG_TOML},
	{"yml", TXT_LANG_YAML},
	{"yaml", TXT_LANG_YAML},
	{"xml", TXT_LANG_XML},
	{"svg", TXT_LANG_XML},
	{"xaml", TXT_LANG_XML},
	{"xsd", TXT_LANG_XML},
	{"xsl", TXT_LANG_XML},
	{"csproj", TXT_LANG_XML},
	{"vcxproj", TXT_LANG_XML},
	{"props", TXT_LANG_XML},
	{"targets", TXT_LANG_XML},
	{"filters", TXT_LANG_XML},
	{"slnx", TXT_LANG_XML},
	{"manifest", TXT_LANG_XML},
	{"plist", TXT_LANG_XML},
	{"nuspec", TXT_LANG_XML},
	{"html", TXT_LANG_HTML},
	{"htm", TXT_LANG_HTML},
	{"xhtml", TXT_LANG_HTML},
	{"vue", TXT_LANG_HTML},
	{"css", TXT_LANG_CSS},
	{"scss", TXT_LANG_CSS},
	{"less", TXT_LANG_CSS},
	{"sh", TXT_LANG_SHELL},
	{"bash", TXT_LANG_SHELL},
	{"zsh", TXT_LANG_SHELL},
	{"ksh", TXT_LANG_SHELL},
	{"sql", TXT_LANG_SQL},
};

static bool lex_same_name(const dd_string name, const char* text)
{
	if (name.len != strlen(text))
	{
		return false;
	}
	for (size_t i = 0; i < name.len; ++i)
	{
		const uint8_t c = name.p[i];
		if ((c >= 'A' && c <= 'Z' ? c | 0x20 : c) != text[i])
		{
			return false;
		}
	}
	return true;
}

txt_language txt_language_from_extension(dd_string ext)
{
	if (ext.len != 0 && ext.p[0] == '.')
	{
		ext = ld_string_sub(ext, 1, ext.len - 1);
	}
	for (size_t i = 0; i < sizeof lex_extensions / sizeof lex_extensions[0]; ++i)
	{
		if (lex_same_name(ext, lex_extensions[i].name))
		{
			return lex_extensions[i].language;
		}
	}
	return TXT_LANG_PLAIN;
}

txt_language txt_language_from_path(const dd_string path)
{
	size_t name = path.len;
	while (name > 0 && path.p[name - 1] != '/' && path.p[name - 1] != '\\')
	{
		--name;
	}
	const dd_string file = ld_string_sub(path, name, path.len - name);
	if (lex_same_name(file, "cmakelists.txt"))
	{
		return TXT_LANG_CMAKE;
	}
	size_t dot = file.len;
	while (dot > 0 && file.p[dot - 1] != '.')
	{
		--dot;
	}
	if (dot == 0)
	{
		return TXT_LANG_PLAIN;
	}
	// A template is in the language of what it makes: version.h.in, config.json.in.
	const dd_string ext = ld_string_sub(file, dot, file.len - dot);
	if (lex_same_name(ext, "in"))
	{
		const txt_language made = txt_language_from_path(ld_string_sub(file, 0, dot - 1));
		return made != TXT_LANG_PLAIN ? made : TXT_LANG_CPP;
	}
	return txt_language_from_extension(ext);
}

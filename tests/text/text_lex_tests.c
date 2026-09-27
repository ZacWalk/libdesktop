// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the lexers suite. By hand, the tokens of what a simpler reader gets wrong in each language; the comments and
// strings of real source against what Python's tokenize and Pygments find in it; and for every language, over that
// source and over lines of fragments, that a document read whole and one read a line at a time, each line from the state
// the last one left, give the same tokens, all of them inside the text.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

/* The kinds in txt_token_kind's order, one letter each. */
static const char lex_letters[] = "-wnsrRcpHLVKTt";

/* The tokens of source as "w:if p:(", with a "|" where a new line starts. */
static dd_string lex_print(const txt_language language, const char* source)
{
	static uint8_t room[2048];
	const dd_string text = dd_string_cstr(source);
	txt_str_out out = txt_str_out_make(dd_slice_u8_make(room, sizeof room));
	txt_lexer lexer;
	txt_token token;
	uint32_t line = 0;
	txt_lex_init(&lexer, language, 0, text);
	while (txt_lex_next(&lexer, &token))
	{
		if (txt_str_out_text(&out).len != 0)
		{
			txt_str_out_byte(&out, token.line == line ? ' ' : '|');
		}
		line = token.line;
		txt_str_out_byte(&out, (uint8_t)lex_letters[token.kind]);
		txt_str_out_byte(&out, ':');
		txt_str_out_add(&out, txt_token_text(text, &token));
	}
	return txt_str_out_text(&out);
}

static void tokens_are_told_apart(dd_test* t)
{
	static const struct
	{
		txt_language language;
		const char* text;
		const char* tokens;
	} cases[] = {
		/* A comment's opening star does not close it, and only some languages nest them. */
		{TXT_LANG_C, "/*/ a */b", "c:/*/ a */ w:b"},
		{TXT_LANG_C, "/* /* */ b", "c:/* /* */ w:b"},
		{TXT_LANG_RUST, "/* /* */ b */ c", "c:/* /* */ b */ w:c"},
		{TXT_LANG_SQL, "a--b\nc", "w:a c:--b|w:c"},
		/* A backslash at a line's end joins the next to it. */
		{TXT_LANG_C, "// a\\\nb\nc", "c:// a\\|c:b|w:c"},
		{TXT_LANG_C, "\"a\\\nb\" c", "s:\"a\\|s:b\" w:c"},
		/* A string that is not closed ends with its line. */
		{TXT_LANG_C, "\"a\nb", "s:\"a|w:b"},
		{TXT_LANG_C, "'\\'' 'a'", "r:'\\'' r:'a'"},
		{TXT_LANG_C, "0x1Fu .5e-3 a>>=b", "n:0x1Fu n:.5e-3 w:a p:>>= w:b"},
		{TXT_LANG_C, "#error it's\nx", "p:# w:error t:it's|w:x"},
		{TXT_LANG_C, "#include <a/*b.h>", "p:# w:include s:<a/*b.h>"},
		{TXT_LANG_CPP, "1'000 R\"x(a\n)\" )x\" b", "n:1'000 s:R\"x(a|s:)\" )x\" w:b"},
		{TXT_LANG_CPP, "a<b<c>> d", "w:a p:< w:b p:< w:c p:> p:> w:d"},
		{TXT_LANG_CSHARP, "@\"a\\\" b", "s:@\"a\\\" w:b"},
		{TXT_LANG_CSHARP, "@\"a\"\"\nb\" c", "s:@\"a\"\"|s:b\" w:c"},
		{TXT_LANG_CSHARP, "$\"{f(\"a\")}\" b", "s:$\" H:{ w:f p:( s:\"a\" p:) H:} s:\" w:b"},
		{TXT_LANG_CSHARP, "$\"\"\"\n{a} \"b\"\n\"\"\"; c", "s:$\"\"\"|H:{ w:a H:} s: \"b\"|s:\"\"\" p:; w:c"},
		{TXT_LANG_CSHARP, "#region it's\nx", "p:# w:region t:it's|w:x"},
		{TXT_LANG_RUST, "r#\"a\"b\"# c", "s:r#\"a\"b\"# w:c"},
		{TXT_LANG_RUST, "&'a 'b' 0..10", "p:& L:'a r:'b' n:0 p:.. n:10"},
		{TXT_LANG_PYTHON, "'''a\nb'''c", "s:'''a|s:b''' w:c"},
		{TXT_LANG_PYTHON, "f'{a[\"b\"]}' c", "s:f' H:{ w:a p:[ s:\"b\" p:] H:} s:' w:c"},
		/* A slash begins a regular expression where a value goes, and divides after one. */
		{TXT_LANG_TYPESCRIPT, "a=/[/\"]`/g;b", "w:a p:= R:/[/\"]`/g p:; w:b"},
		{TXT_LANG_TYPESCRIPT, "(a)/b/c", "p:( w:a p:) p:/ w:b p:/ w:c"},
		{TXT_LANG_TYPESCRIPT, "`a${`b${c}`}\n\n`d", "s:`a H:${ s:`b H:${ w:c H:} s:` H:}|s:` w:d"},
		{TXT_LANG_JAVASCRIPT, "<a b=\"c\">it's{d}</a>;e",
	     "T:<a K:b p:= s:\"c\" T:> t:it's H:{ w:d H:} T:</a T:> p:; w:e"},
		{TXT_LANG_GO, "`a\nb`c", "s:`a|s:b` w:c"},
		{TXT_LANG_POWERSHELL, "<# a\n#> @'\n'b\n'@ c", "c:<# a|c:#> s:@'|s:'b|s:'@ w:c"},
		{TXT_LANG_POWERSHELL, "\"a`\"$b\" c", "s:\"a`\" V:$b s:\" w:c"},
		{TXT_LANG_SHELL, "cat <<'E' b\n$x\nE\nc", "w:cat p:<< s:'E' w:b|s:$x|L:E|w:c"},
		{TXT_LANG_SHELL, "a#b #c", "w:a p:# w:b c:#c"},
		{TXT_LANG_JSON, "{\"a\": \"b\"}", "p:{ K:\"a\" p:: s:\"b\" p:}"},
		{TXT_LANG_YAML, "a: |\n  b: c\nd: e", "K:a p:: p:||s:  b: c|K:d p:: t:e"},
		{TXT_LANG_CMAKE, "a([=[\n)]=] b)#[[c\n]]d", "w:a p:( s:[=[|s:)]=] w:b p:) c:#[[c|c:]] w:d"},
		{TXT_LANG_TOML, "a = \"\"\"b\n\"\"\" # c", "K:a p:= s:\"\"\"b|s:\"\"\" c:# c"},
		{TXT_LANG_HTML, "<script>a='<b>'</script>c", "T:<script T:> w:a p:= s:'<b>' T:</script T:> t:c"},
		{TXT_LANG_XML, "<!-- <a\n--><b>c</b>", "c:<!-- <a|c:--> T:<b T:> t:c T:</b T:>"},
		{TXT_LANG_CSS, "a{b:c}", "w:a p:{ K:b p:: w:c p:}"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		(void)DD_EXPECT_STR(t, cases[i].tokens, lex_print(cases[i].language, cases[i].text));
	}
}

/* Where one failed search of a line spares the next, a token that does close is still found. */
static void a_failed_search_hides_no_later_token(dd_test* t)
{
	static const struct
	{
		txt_language language;
		const char* text;
		const char* tokens;
	} cases[] = {
		{TXT_LANG_JAVASCRIPT, "(/[a,/b]/", "p:( R:/[a,/b]/"},
		{TXT_LANG_JAVASCRIPT, "(/[a,/[b]c", "p:( p:/ p:[ w:a p:, p:/ p:[ w:b p:] w:c"},
		{TXT_LANG_JAVASCRIPT, "(/[a\n(/b/", "p:( p:/ p:[ w:a|p:( R:/b/"},
		{TXT_LANG_HTML, "<script>(/[a</script><script>(/[b]/</script>",
	     "T:<script T:> p:( p:/ p:[ w:a T:</script T:> T:<script T:> p:( R:/[b]/ T:</script T:>"},
		{TXT_LANG_CSHARP, "$ $$a @$\"b\"", "p:$ p:$ p:$ w:a s:@$\"b\""},
		{TXT_LANG_POWERSHELL, "${a} ${b ${c", "V:${a} p:$ p:{ w:b p:$ p:{ w:c"},
		{TXT_LANG_POWERSHELL, "${a\n${b}", "p:$ p:{ w:a|V:${b}"},
		{TXT_LANG_SHELL, "((1<<2)) <<E\na\nE\nb", "p:( p:( n:1 p:<< n:2 p:) p:) p:<< w:E|s:a|L:E|w:b"},
		{TXT_LANG_SHELL, "a <<E; ((1<<2))\nE\nb", "w:a p:<< w:E p:; p:( p:( n:1 p:<< n:2 p:) p:)|L:E|w:b"},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		(void)DD_EXPECT_STR(t, cases[i].tokens, lex_print(cases[i].language, cases[i].text));
	}
}

/* Every byte of a file but blanks and, in C and C++, the lines of directives: 'c' in a comment, 's' in a string, a
   character literal or a regular expression, '.' in anything else; hashed with FNV-1a. */
static uint64_t lex_hash_mask(const txt_language language, const dd_string text)
{
	static uint8_t mask[1 << 17];
	if (text.len > sizeof mask)
	{
		return 0;
	}
	memset(mask, '.', text.len);
	txt_lexer lexer;
	txt_token token;
	txt_lex_init(&lexer, language, 0, text);
	while (txt_lex_next(&lexer, &token))
	{
		const bool quoted = token.kind == TXT_TOKEN_STRING || token.kind == TXT_TOKEN_CHARACTER ||
		                    token.kind == TXT_TOKEN_REGEX;
		memset(mask + token.offset, token.kind == TXT_TOKEN_COMMENT ? 'c' : quoted ? 's' : '.', token.length);
	}
	uint64_t hash = UINT64_C(0xcbf29ce484222325);
	bool blank = true;
	bool directive = false;
	for (size_t i = 0; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c == '\n')
		{
			blank = true;
			directive = false;
		}
		if (c <= ' ')
		{
			continue;
		}
		directive = directive || (blank && c == '#' && (language == TXT_LANG_C || language == TXT_LANG_CPP));
		blank = false;
		if (!directive)
		{
			hash = (hash ^ mask[i]) * UINT64_C(0x100000001b3);
		}
	}
	return hash;
}

/* The hashes are of the masks Pygments 2 makes and, for Python, the standard library's tokenize; none came from this
   lexer. Where they give no answer: a literal's prefix and the colon of an f-string's format go with the literal, and a
   template's "${" and "}" with the code. */
static void comments_and_strings_are_where_other_lexers_find_them(dd_test* t)
{
	static const struct
	{
		const char* name;
		txt_language language;
		uint64_t hash;
	} files[] = {
		{"txt_buffer.c.txt", TXT_LANG_C, UINT64_C(0xc24e66f7cac3b21b)},
		{"syntax.cpp.txt", TXT_LANG_CPP, UINT64_C(0x2c6c9d30c3149109)},
		{"text_buffer.h.txt", TXT_LANG_CPP, UINT64_C(0x0a80633933fca9df)},
		{"sample.rs.txt", TXT_LANG_RUST, UINT64_C(0xac9c036fa32fb0a5)},
		{"sample.ts.txt", TXT_LANG_TYPESCRIPT, UINT64_C(0xcd6908a8329b325b)},
		{"mcp_client.py.txt", TXT_LANG_PYTHON, UINT64_C(0x47c662bee3b8ecf8)},
	};
	for (size_t i = 0; i < sizeof files / sizeof files[0]; ++i)
	{
		char path[128];
		(void)snprintf(path, sizeof path, "golden/text_syntax/%s", files[i].name);
		const dd_view_u8 bytes = dd_test_fixture(t, path);
		if (!DD_EXPECT_EQ_U64(t, files[i].hash, lex_hash_mask(files[i].language, dd_string_make(bytes.p, bytes.len))))
		{
			dd_test_note(t, files[i].name);
		}
	}
}

/* The first token out of place, or that its line read alone gives differently, counted from 1; 0 for none. */
static size_t lex_difference(const txt_language language, const dd_string text)
{
	txt_lexer whole;
	txt_token token;
	size_t count = 0;
	size_t end = 0;
	uint64_t state = 0;
	uint32_t line = 0;
	txt_lex_init(&whole, language, 0, text);
	for (size_t start = 0; start <= text.len;)
	{
		const uint8_t* feed = start < text.len ? memchr(text.p + start, '\n', text.len - start) : NULL;
		const size_t stop = feed != NULL ? (size_t)(feed - text.p) : text.len;
		const size_t cut = stop > start && text.p[stop - 1] == '\r' ? stop - 1 : stop;
		txt_lexer alone;
		txt_token expected;
		txt_lex_init(&alone, language, state, ld_string_sub(text, start, cut - start));
		while (txt_lex_next(&alone, &token))
		{
			++count;
			if (!txt_lex_next(&whole, &expected) || token.length == 0 || start + token.offset < end ||
			    start + token.offset + token.length > cut || expected.offset != start + token.offset ||
			    expected.length != token.length || expected.kind != token.kind || expected.line != line ||
			    expected.column != token.column || expected.escape != token.escape ||
			    expected.first_on_line != token.first_on_line || expected.in_directive != token.in_directive ||
			    expected.continued != token.continued)
			{
				return count;
			}
			end = start + token.offset + token.length;
		}
		state = txt_lex_state(&alone);
		++line;
		start = stop + 1;
	}
	return txt_lex_next(&whole, &token) || txt_lex_state(&whole) != state ? count + 1 : 0;
}

/* What opens, closes and escapes in one language or another. */
static const char* const lex_fragments[] = {
	"\"",       "'",       "`",         "\"\"\"", "'''",     "/",        "/*",   "*/",  "//", "#",
	"--",       "\\",      "${",        "}",      "{",       "(",        ")",    "[",   "]",  "[[",
	"]]",       "<",       ">",         "</",     "<!--",    "-->",      "$\"",  "@\"", "@'", "'@",
	"R\"(",     ")\"",     "r#\"",      "\"#",    "f\"",     "<<E",      "E",    "<#",  "#>", "$$\"\"\"",
	"|",        ":",       ": ",        "- ",     "$(",      "=",        ";",    "\n",  "\n", "\r\n",
	"\n  ",     " ",       "a",         "0.",     "0x1p",    "#if ",     "$a",   "&",   "?",  "#define a",
	"<script>", "<style>", "</script>", "url(",   "return ", "\xC3\xA9", "\xFF", "b=",
};

static void a_line_reads_alone_as_it_does_in_its_document(dd_test* t)
{
	static uint8_t room[4096];
	uint64_t seed = UINT64_C(0x9e3779b97f4a7c15);
	for (uint32_t language = 0; language < (uint32_t)TXT_LANG_COUNT; ++language)
	{
		for (uint32_t round = 0; round < 400; ++round)
		{
			txt_str_out out = txt_str_out_make(dd_slice_u8_make(room, sizeof room));
			for (uint32_t i = 0; i < 60; ++i)
			{
				seed ^= seed << 13;
				seed ^= seed >> 7;
				seed ^= seed << 17;
				txt_str_out_add(&out,
				                dd_string_cstr(lex_fragments[seed % (sizeof lex_fragments / sizeof lex_fragments[0])]));
			}
			if (!DD_EXPECT_EQ_U64(t, 0, lex_difference((txt_language)language, txt_str_out_text(&out))))
			{
				char note[64];
				(void)snprintf(note, sizeof note, "language %u, round %u", (unsigned)language, (unsigned)round);
				dd_test_note(t, note);
				return;
			}
		}
	}
	/* Each file in every language, most of them the wrong one. */
	static const char* const files[] = {
		"dd.ps1.txt",    "mcp_client.py.txt", "sample.cs.txt",     "sample.rs.txt",
		"sample.ts.txt", "syntax.cpp.txt",    "text_buffer.h.txt", "txt_buffer.c.txt",
	};
	for (size_t i = 0; i < sizeof files / sizeof files[0]; ++i)
	{
		char path[128];
		(void)snprintf(path, sizeof path, "golden/text_syntax/%s", files[i]);
		const dd_view_u8 bytes = dd_test_fixture(t, path);
		(void)DD_EXPECT(t, bytes.len != 0);
		for (uint32_t language = 0; language < (uint32_t)TXT_LANG_COUNT; ++language)
		{
			(void)DD_EXPECT_EQ_U64(t, 0, lex_difference((txt_language)language, dd_string_make(bytes.p, bytes.len)));
		}
	}
}

static void a_path_names_its_language(dd_test* t)
{
	(void)DD_EXPECT_EQ_U64(t, TXT_LANG_CMAKE, txt_language_from_path(dd_string_cstr("C:\\a.js\\CMakeLists.txt")));
	(void)DD_EXPECT_EQ_U64(t, TXT_LANG_C, txt_language_from_path(dd_string_cstr("src/a.b/x.c")));
	(void)DD_EXPECT_EQ_U64(t, TXT_LANG_PLAIN, txt_language_from_path(dd_string_cstr("a.c/notes")));
}

static const dd_test_case lex_cases[] = {
	{"tokens_are_told_apart", tokens_are_told_apart},
	{"a_failed_search_hides_no_later_token", a_failed_search_hides_no_later_token},
	{"comments_and_strings_are_where_other_lexers_find_them", comments_and_strings_are_where_other_lexers_find_them},
	{"a_line_reads_alone_as_it_does_in_its_document", a_line_reads_alone_as_it_does_in_its_document},
	{"a_path_names_its_language", a_path_names_its_language},
};

const dd_test_suite txt_lex_suite = {"text.lex", lex_cases, sizeof lex_cases / sizeof lex_cases[0]};

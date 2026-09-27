// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the highlighters suite. The code languages by hand, over the lexers that text.lex checks; and plain text and
// Markdown against an earlier implementation, every line of real source - the repository's files, frozen under
// golden/text_syntax/ - and of generated lines whose constructs carry across lines, the runs and cookie of each line
// hashed per text in golden/text_syntax.txt, with the language of each extension.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

static dd_string syntax_cstr(const char* text)
{
	return dd_string_cstr(text);
}

/* One line highlighted from cookie 0, with its runs, the room for them and the cookie it leaves. */
typedef struct syntax_line
{
	txt_block runs[256];
	size_t count;
	uint64_t cookie;
} syntax_line;

static const syntax_line* syntax_highlight(const txt_language lang, const uint64_t cookie, const char* text)
{
	static syntax_line line;
	line.count = 0;
	line.cookie = txt_highlight_line(lang, cookie, syntax_cstr(text), (txt_block_slice){line.runs, 64}, &line.count);
	return &line;
}

/* The style covering byte at, given the runs the highlighter wrote. */
static txt_style syntax_style(const syntax_line* line, const size_t at)
{
	txt_style result = TXT_STYLE_NORMAL_TEXT;
	for (size_t i = 0; i < line->count && i < sizeof line->runs / sizeof line->runs[0]; ++i)
	{
		if (line->runs[i].pos <= at)
		{
			result = line->runs[i].style;
		}
	}
	return result;
}

/* The style of the first occurrence of word in text; plain when the word is not there. */
static txt_style syntax_style_of(const char* text, const char* word, const txt_language lang)
{
	static syntax_line line;
	line.count = 0;
	(void)txt_highlight_line(lang, 0, syntax_cstr(text), (txt_block_slice){line.runs, 256}, &line.count);
	const char* found = strstr(text, word);
	return found == NULL ? TXT_STYLE_NORMAL_TEXT : syntax_style(&line, (size_t)(found - text));
}

static void languages_are_named_from_extensions(dd_test* t)
{
	static const struct
	{
		const char* ext;
		txt_language lang;
	} cases[] = {
		{"cpp", TXT_LANG_CPP},         {".cpp", TXT_LANG_CPP},          {".H", TXT_LANG_CPP},
		{"rs", TXT_LANG_RUST},         {"cs", TXT_LANG_CSHARP},         {".tsx", TXT_LANG_JAVASCRIPT},
		{"js", TXT_LANG_JAVASCRIPT},   {"py", TXT_LANG_PYTHON},         {"ps1", TXT_LANG_POWERSHELL},
		{"psd1", TXT_LANG_POWERSHELL}, {"txt", TXT_LANG_PLAIN},         {"", TXT_LANG_PLAIN},
		{".", TXT_LANG_PLAIN},         {"PY", TXT_LANG_PYTHON},         {".Ps1", TXT_LANG_POWERSHELL},
		{"RS", TXT_LANG_RUST},         {"CPP2", TXT_LANG_PLAIN},        {"md", TXT_LANG_MARKDOWN},
		{".md", TXT_LANG_MARKDOWN},    {"markdown", TXT_LANG_MARKDOWN}, {".MARKDOWN", TXT_LANG_MARKDOWN},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		if (!DD_EXPECT_EQ_U64(t, cases[i].lang, txt_language_from_extension(syntax_cstr(cases[i].ext))))
		{
			dd_test_note(t, cases[i].ext);
		}
	}
}

static void cpp_is_highlighted(dd_test* t)
{
	const syntax_line* line = syntax_highlight(TXT_LANG_CPP, 0, "int value = 1;");
	DD_EXPECT(t, line->count > 0);
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_KEYWORD, syntax_style(line, 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_IDENTIFIER, syntax_style(line, 4));

	line = syntax_highlight(TXT_LANG_CPP, 0, "x; // trailing");
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_COMMENT, syntax_style(line, 4));
	DD_EXPECT_EQ_U64(t, 0, line->cookie);

	const uint64_t open = syntax_highlight(TXT_LANG_CPP, 0, "/* start")->cookie;
	DD_EXPECT(t, open != 0);
	line = syntax_highlight(TXT_LANG_CPP, open, "still inside");
	const uint64_t still_open = line->cookie;
	DD_EXPECT(t, still_open != 0);
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_COMMENT, syntax_style(line, 0));
	DD_EXPECT_EQ_U64(t, 0, syntax_highlight(TXT_LANG_CPP, still_open, "done */ x;")->cookie);

	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_PREPROCESSOR,
	                 syntax_style(syntax_highlight(TXT_LANG_CPP, 0, "#include <vector>"), 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_STRING, syntax_style(syntax_highlight(TXT_LANG_CPP, 0, "s = \"text\";"), 5));
	DD_EXPECT_EQ_U64(t, 0, syntax_highlight(TXT_LANG_CPP, 0, "")->count);
}

/* Names are told apart as VS Code tells them: a call is a function, a name before :: or in a declaration's type place
   a type, an ALL_CAPS name a constant and the rest names; control flow is set apart from other keywords, an escape from
   its string, and an #include's path is a string. */
static void cpp_names_are_told_apart(dd_test* t)
{
	static const struct
	{
		const char* text;
		const char* word;
		txt_style style;
	} cases[] = {
		{"std::vector<int> items = make_items(MAX_ITEMS); return items.size();", "std", TXT_STYLE_CODE_TYPE},
		{"std::vector<int> items = make_items(MAX_ITEMS); return items.size();", "vector", TXT_STYLE_CODE_TYPE},
		{"std::vector<int> items = make_items(MAX_ITEMS); return items.size();", "items", TXT_STYLE_CODE_IDENTIFIER},
		{"std::vector<int> items = make_items(MAX_ITEMS); return items.size();", "make_items", TXT_STYLE_CODE_FUNCTION},
		{"std::vector<int> items = make_items(MAX_ITEMS); return items.size();", "MAX_ITEMS", TXT_STYLE_CODE_CONSTANT},
		{"std::vector<int> items = make_items(MAX_ITEMS); return items.size();", "return", TXT_STYLE_CODE_CONTROL},
		{"std::vector<int> items = make_items(MAX_ITEMS); return items.size();", "size", TXT_STYLE_CODE_FUNCTION},
		{"std::vector<int> items = make_items(MAX_ITEMS); return items.size();", "int", TXT_STYLE_CODE_KEYWORD},
		{"class app_state final : public base", "app_state", TXT_STYLE_CODE_TYPE},
		{"void open(const index_item_ptr& item, uint32_t count)", "index_item_ptr", TXT_STYLE_CODE_TYPE},
		{"void open(const index_item_ptr& item, uint32_t count)", "uint32_t", TXT_STYLE_CODE_TYPE},
		{"void open(const index_item_ptr& item, uint32_t count)", "item,", TXT_STYLE_CODE_IDENTIFIER},
		{"std::string text = std::string(view);", "string", TXT_STYLE_CODE_TYPE},
		{"std::string text = std::string(view);", "string(", TXT_STYLE_CODE_TYPE},
		{"auto t = core::file_path{name};", "file_path", TXT_STYLE_CODE_TYPE},
		{"#include <vector>", "<vector>", TXT_STYLE_CODE_STRING},
		{"#include \"app.h\"", "include", TXT_STYLE_CODE_PREPROCESSOR},
		{"#define LIMIT 10", "LIMIT", TXT_STYLE_CODE_CONSTANT},
		{"#define LIMIT 10", "10", TXT_STYLE_CODE_NUMBER},
		{"#if defined(DEBUG_BUILD)", "defined", TXT_STYLE_CODE_KEYWORD},
		{"auto s = \"a\\nb\";", "\\n", TXT_STYLE_CODE_ESCAPE},
		{"auto s = \"a\\nb\";", "b\"", TXT_STYLE_CODE_STRING},
		{"auto n = 1'000'000;", "000'000", TXT_STYLE_CODE_NUMBER},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		if (!DD_EXPECT_EQ_U64(t, cases[i].style, syntax_style_of(cases[i].text, cases[i].word, TXT_LANG_CPP)))
		{
			dd_test_note(t, cases[i].word);
		}
	}
}

/* A word means what its place in its language makes it: the same name is a keyword in one line and only a name in the
   next. */
static void words_are_read_in_their_place(dd_test* t)
{
	static const struct
	{
		txt_language lang;
		const char* text;
		const char* word;
		txt_style style;
	} cases[] = {
		{TXT_LANG_C, "int class;", "class", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_C, "int class(void);", "class", TXT_STYLE_CODE_FUNCTION},
		{TXT_LANG_CPP, "class a;", "class", TXT_STYLE_CODE_KEYWORD},
		{TXT_LANG_C, "_Static_assert(1, a);", "_Static_assert", TXT_STYLE_CODE_KEYWORD},
		{TXT_LANG_PYTHON, "match x:", "match", TXT_STYLE_CODE_CONTROL},
		{TXT_LANG_PYTHON, "match = 1", "match", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_TYPESCRIPT, "x = {if: 1}", "if", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_TYPESCRIPT, "a = b.return;", "return", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_TYPESCRIPT, "return a;", "return", TXT_STYLE_CODE_CONTROL},
		{TXT_LANG_TYPESCRIPT, "a = /\"b/; c()", "c()", TXT_STYLE_CODE_FUNCTION},
		{TXT_LANG_CSHARP, "f($\"{a} b\");", "a}", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_CSHARP, "f($\"{a} b\");", "b\"", TXT_STYLE_CODE_STRING},
		{TXT_LANG_CSHARP, "a.OfType<T>()", "OfType", TXT_STYLE_CODE_FUNCTION},
		{TXT_LANG_CSHARP, "a<b; c<d<e>>() f<g>()", "c<", TXT_STYLE_CODE_FUNCTION},
		{TXT_LANG_CSHARP, "a<b; c<d<e>>() f<g>()", "f<", TXT_STYLE_CODE_FUNCTION},
		{TXT_LANG_CSHARP, "a<b<c>(); d<e(f)", "b<", TXT_STYLE_CODE_FUNCTION},
		{TXT_LANG_CSHARP, "a<b<c>(); d<e(f)", "d<", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_GO, "for i := range xs {", "range", TXT_STYLE_CODE_CONTROL},
		{TXT_LANG_GO, "func a() {", "a()", TXT_STYLE_CODE_FUNCTION},
		{TXT_LANG_JSON, "{\"a\": \"b\", \"c\": null}", "\"a\"", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_JSON, "{\"a\": \"b\", \"c\": null}", "\"b\"", TXT_STYLE_CODE_STRING},
		{TXT_LANG_JSON, "{\"a\": \"b\", \"c\": null}", "null", TXT_STYLE_CODE_KEYWORD},
		{TXT_LANG_CMAKE, "endif()", "endif", TXT_STYLE_CODE_CONTROL},
		{TXT_LANG_CMAKE, "add_library(a STATIC)", "add_library", TXT_STYLE_CODE_FUNCTION},
		{TXT_LANG_TOML, "a = true", "a", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_TOML, "a = true", "true", TXT_STYLE_CODE_KEYWORD},
		{TXT_LANG_YAML, "a: b # c", "a", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_YAML, "a: b # c", "# c", TXT_STYLE_CODE_COMMENT},
		{TXT_LANG_XML, "<a b=\"c\">if</a>", "<a", TXT_STYLE_CODE_KEYWORD},
		{TXT_LANG_XML, "<a b=\"c\">if</a>", "if", TXT_STYLE_NORMAL_TEXT},
		{TXT_LANG_HTML, "<script>if (a) {}</script>", "if", TXT_STYLE_CODE_CONTROL},
		{TXT_LANG_CSS, "a { color: red }", "color", TXT_STYLE_CODE_IDENTIFIER},
		{TXT_LANG_SHELL, "if a; then echo if; fi", "if a", TXT_STYLE_CODE_CONTROL},
		{TXT_LANG_SHELL, "if a; then echo if; fi", "if;", TXT_STYLE_NORMAL_TEXT},
		{TXT_LANG_SQL, "select A from b", "select", TXT_STYLE_CODE_KEYWORD},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		if (!DD_EXPECT_EQ_U64(t, cases[i].style, syntax_style_of(cases[i].text, cases[i].word, cases[i].lang)))
		{
			dd_test_note(t, cases[i].text);
		}
	}
}

/* What a line leaves open colours the next, and what closes it there ends it. */
static void a_construct_carries_to_the_next_line(dd_test* t)
{
	static const struct
	{
		txt_language lang;
		const char* first;
		const char* second; /* in the construct up to its closing ']', code after it */
		txt_style style;
	} cases[] = {
		{TXT_LANG_PYTHON, "a = \"\"\"b", "if ]\"\"\"; if", TXT_STYLE_CODE_STRING},
		{TXT_LANG_CPP, "a = R\"x(b", "if ])x\"; if", TXT_STYLE_CODE_STRING},
		{TXT_LANG_CSHARP, "a = @\"b", "if ]\"; if", TXT_STYLE_CODE_STRING},
		{TXT_LANG_CSHARP, "a = \"\"\"", "if ]\"\"\"; if", TXT_STYLE_CODE_STRING},
		{TXT_LANG_RUST, "a = r#\"b", "if ]\"#; if", TXT_STYLE_CODE_STRING},
		{TXT_LANG_RUST, "/* /* */", "if ]*/ if", TXT_STYLE_CODE_COMMENT},
		{TXT_LANG_TYPESCRIPT, "a = `b", "if ]`; if", TXT_STYLE_CODE_STRING},
		{TXT_LANG_C, "/*/", "if ]*/ if", TXT_STYLE_CODE_COMMENT},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const uint64_t open = syntax_highlight(cases[i].lang, 0, cases[i].first)->cookie;
		const uint64_t blank = syntax_highlight(cases[i].lang, open, "")->cookie;
		const syntax_line* line = syntax_highlight(cases[i].lang, blank, cases[i].second);
		bool same = DD_EXPECT_EQ_U64(t, cases[i].style, syntax_style(line, 0));
		same = DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_CONTROL, syntax_style(line, strlen(cases[i].second) - 2)) && same;
		if (!same)
		{
			dd_test_note(t, cases[i].first);
		}
	}
}

static void languages_are_told_apart(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_COMMENT, syntax_style(syntax_highlight(TXT_LANG_PYTHON, 0, "# a comment"), 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_PREPROCESSOR, syntax_style(syntax_highlight(TXT_LANG_CPP, 0, "#define X 1"), 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_KEYWORD, syntax_style(syntax_highlight(TXT_LANG_RUST, 0, "fn main() {}"), 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_IDENTIFIER, syntax_style(syntax_highlight(TXT_LANG_PYTHON, 0, "fn main()"), 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_CONTROL,
	                 syntax_style(syntax_highlight(TXT_LANG_POWERSHELL, 0, "FOREACH ($x in $y)"), 0));
}

static void markdown_headings_and_bullets_are_highlighted(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, TXT_STYLE_MD_HEADING1, syntax_style(syntax_highlight(TXT_LANG_MARKDOWN, 0, "# Title"), 2));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_MD_HEADING2, syntax_style(syntax_highlight(TXT_LANG_MARKDOWN, 0, "## Title"), 3));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_MD_HEADING3, syntax_style(syntax_highlight(TXT_LANG_MARKDOWN, 0, "### Title"), 4));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_MD_BULLET, syntax_style(syntax_highlight(TXT_LANG_MARKDOWN, 0, "- an item"), 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_NORMAL_TEXT,
	                 syntax_style(syntax_highlight(TXT_LANG_MARKDOWN, 0, "ordinary text"), 0));
	DD_EXPECT_EQ_U64(t, 0, syntax_highlight(TXT_LANG_MARKDOWN, 0, "")->count);
}

/* A fenced block carries in the cookie: its lines are code, not inline Markdown, until the fence that closes it. */
static void a_markdown_fence_continues_across_lines(dd_test* t)
{
	const uint64_t open = syntax_highlight(TXT_LANG_MARKDOWN, 0, "  ```c")->cookie;
	DD_EXPECT(t, open != 0);
	DD_EXPECT_EQ_U64(t, TXT_STYLE_MD_CODE, syntax_style(syntax_highlight(TXT_LANG_MARKDOWN, 0, "```c"), 0));
	const syntax_line* body = syntax_highlight(TXT_LANG_MARKDOWN, open, "**not bold** [x](y)");
	DD_EXPECT_EQ_U64(t, open, body->cookie);
	DD_EXPECT_EQ_U64(t, 1, body->count);
	DD_EXPECT_EQ_U64(t, TXT_STYLE_MD_CODE, syntax_style(body, 3));
	DD_EXPECT_EQ_U64(t, open, syntax_highlight(TXT_LANG_MARKDOWN, open, "")->cookie);
	const syntax_line* close = syntax_highlight(TXT_LANG_MARKDOWN, open, "```");
	DD_EXPECT_EQ_U64(t, 0, close->cookie);
	DD_EXPECT_EQ_U64(t, TXT_STYLE_MD_CODE, syntax_style(close, 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_MD_BOLD, syntax_style(syntax_highlight(TXT_LANG_MARKDOWN, 0, "**bold**"), 3));
}

static void plain_text_is_left_unstyled(dd_test* t)
{
	const syntax_line* line = syntax_highlight(TXT_LANG_PLAIN, 0, "int class return #include");
	DD_EXPECT_EQ_U64(t, TXT_STYLE_NORMAL_TEXT, syntax_style(line, 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_NORMAL_TEXT, syntax_style(line, 10));
	DD_EXPECT_EQ_U64(t, 0, syntax_highlight(TXT_LANG_PLAIN, 0, "anything")->cookie);
}

/* A line that would make more runs than the room holds stops at the room and writes nothing past it; guard words either
   side catch an overrun. An empty room asks for the cookie alone. */
static void runs_stop_at_the_room(dd_test* t)
{
	static struct
	{
		uint64_t front;
		txt_block blocks[64];
		uint64_t back;
	} g;
	g.front = UINT64_C(0xFEEDFACEFEEDFACE);
	g.back = UINT64_C(0xFEEDFACEFEEDFACE);
	static uint8_t pathological[500 * 7];
	for (size_t i = 0; i < 500; ++i)
	{
		memcpy(pathological + i * 7, "int x; ", 7);
	}
	const dd_string text = dd_string_make(pathological, sizeof pathological);
	size_t count = 0;
	const uint64_t cookie = txt_highlight_line(TXT_LANG_CPP, 0, text, (txt_block_slice){g.blocks, 64}, &count);
	DD_EXPECT_EQ_U64(t, UINT64_C(0xFEEDFACEFEEDFACE), g.front);
	DD_EXPECT_EQ_U64(t, UINT64_C(0xFEEDFACEFEEDFACE), g.back);
	DD_EXPECT(t, count <= 64);
	bool ordered = true;
	for (size_t i = 1; i < count; ++i)
	{
		ordered = ordered && g.blocks[i].pos >= g.blocks[i - 1].pos;
	}
	DD_EXPECT(t, ordered);
	size_t none = 7;
	DD_EXPECT_EQ_U64(t, cookie, txt_highlight_line(TXT_LANG_CPP, 0, text, (txt_block_slice){NULL, 0}, &none));
	DD_EXPECT_EQ_U64(t, 0, none);
}

static void ascii_case_is_ignored_in_names(dd_test* t)
{
	const syntax_line* line = syntax_highlight(TXT_LANG_POWERSHELL, 0, "Function f { elseIF }");
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_KEYWORD, syntax_style(line, 0));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_CODE_CONTROL, syntax_style(line, 13));
	DD_EXPECT_EQ_U64(t, TXT_STYLE_NORMAL_TEXT, syntax_style(syntax_highlight(TXT_LANG_POWERSHELL, 0, "functions"), 0));
}

static void block_comments_templates_plain_and_md_edge_cases(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, 0, syntax_highlight(TXT_LANG_CPP, 0, "/**/")->cookie);
	DD_EXPECT_EQ_U64(t, 0, syntax_highlight(TXT_LANG_POWERSHELL, 0, "<##>")->cookie);

	/* Unclosed markdown inline delimiters stay linear. */
	static uint8_t brackets[4096];
	memset(brackets, '[', sizeof brackets);
	txt_block blocks[16];
	size_t count = 0;
	(void)txt_highlight_line(TXT_LANG_MARKDOWN, 0, dd_string_make(brackets, sizeof brackets),
	                         (txt_block_slice){blocks, 16}, &count);
	DD_EXPECT_EQ_U64(t, 0, count);
}

/* ---- The golden file ---------------------------------------------------------------------------------------- */

static uint64_t syntax_fnv1a(uint64_t h, const dd_string s)
{
	for (size_t i = 0; i < s.len; ++i)
	{
		h ^= s.p[i];
		h *= UINT64_C(0x100000001b3);
	}
	return h;
}

/* A text highlighted line by line, the cookie carried down as a view carries it, each line cut at LF less a CR before
   it, into a room of room runs, or txt_blocks_for_line's when room is 0. The hash runs over each line's
   "<cookie in>><cookie out>:<count>:<pos>:<style>,...\n", the numbers in decimal. */
static uint64_t syntax_hash_text(const txt_language lang, const dd_string text, const size_t room, bool* fits)
{
	static txt_block runs[1 << 16];
	static uint8_t line_text[1 << 20];
	uint64_t hash = UINT64_C(0xcbf29ce484222325);
	uint64_t cookie = 0;
	size_t start = 0;
	for (;;)
	{
		size_t end = start;
		while (end < text.len && text.p[end] != '\n')
		{
			++end;
		}
		size_t len = end - start;
		if (len != 0 && text.p[start + len - 1] == '\r')
		{
			--len;
		}
		const dd_string line = dd_string_make(text.p + start, len);
		const size_t want = room != 0 ? room : txt_blocks_for_line(line.len);
		if (want > sizeof runs / sizeof runs[0])
		{
			*fits = false;
			return 0;
		}
		size_t count = 0;
		const uint64_t next = txt_highlight_line(lang, cookie, line, (txt_block_slice){runs, want}, &count);
		txt_str_out out = txt_str_out_make(dd_slice_u8_make(line_text, sizeof line_text));
		char number[64];
		(void)snprintf(number, sizeof number, "%" PRIu64 ">%" PRIu64 ":%zu:", cookie, next, count);
		txt_str_out_add(&out, syntax_cstr(number));
		for (size_t i = 0; i < count; ++i)
		{
			(void)snprintf(number, sizeof number, "%zu:%d,", runs[i].pos, (int)runs[i].style);
			txt_str_out_add(&out, syntax_cstr(number));
		}
		txt_str_out_byte(&out, '\n');
		*fits = *fits && txt_str_out_fits(&out);
		hash = syntax_fnv1a(hash, txt_str_out_text(&out));
		cookie = next;
		if (end >= text.len)
		{
			break;
		}
		start = end + 1;
	}
	return hash;
}

/* The tokens the generated lines are made of, and the generator the goldens were made with, so a text is the same
   text. */
static const char* const syntax_tokens[] = {
	"int",      "class",   "return", "if",       "for",     "fn",        "let",      "def",
	"function", "FOREACH", "elseif", "#include", "#define", "//",        "/*",       "*/",
	"\"",       "'",       "\\n",    "@\"",      "$x",      "::",        "->",       "=>",
	"0x1F",     "1'000",   "3.5e2",  "Foo",      "bar_baz", "MAX_ITEMS", "(",        ")",
	"{",        "}",       "<",      ">",        ";",       ",",         "#",        "<!--",
	"-->",      "`",       "```",    "- ",       "* ",      "# ",        "> ",       "1. ",
	"[",        "](",      "**",     "_",        " ",       "\t",        "\xC3\xA9", "\xE2\x82\xAC",
	"[x]",      "<b>",     "use",    "std",
};

typedef struct syntax_rng
{
	uint64_t state;
} syntax_rng;

static size_t syntax_below(syntax_rng* r, const size_t n)
{
	r->state ^= r->state << 13;
	r->state ^= r->state >> 7;
	r->state ^= r->state << 17;
	const uint32_t next = (uint32_t)(r->state >> 16);
	return n == 0 ? 0 : next % n;
}

/* Forty generated lines of seed, each ended by LF. */
static dd_string syntax_generated(const uint64_t seed)
{
	static uint8_t text[1 << 16];
	syntax_rng r = {seed * UINT64_C(0x9e3779b97f4a7c15) + 1};
	txt_str_out out = txt_str_out_make(dd_slice_u8_make(text, sizeof text));
	for (size_t line = 0; line < 40; ++line)
	{
		const size_t count = syntax_below(&r, 9);
		for (size_t i = 0; i < count; ++i)
		{
			const size_t pick = syntax_below(&r, sizeof syntax_tokens / sizeof syntax_tokens[0]);
			txt_str_out_add(&out, syntax_cstr(syntax_tokens[pick]));
			if (syntax_below(&r, 3) != 0)
			{
				txt_str_out_byte(&out, ' ');
			}
		}
		txt_str_out_byte(&out, '\n');
	}
	return txt_str_out_text(&out);
}

/* One record: whether the library's answer is the golden one. */
static bool syntax_check(dd_test* t, const dd_string tag, dd_string* record, bool* ok)
{
	static uint8_t ext[64];
	if (txt_golden_is(tag, "ext"))
	{
		size_t len = 0;
		*ok = txt_golden_hex(txt_golden_field(record), dd_slice_u8_make(ext, sizeof ext), &len);
		const dd_string ext_str = dd_string_make(ext, len);
		uint64_t expected = txt_golden_u64(txt_golden_field(record));
		/* The languages it had no name for. */
		static const struct
		{
			const char* ext;
			txt_language lang;
		} later[] = {
			{"md", TXT_LANG_MARKDOWN},   {"markdown", TXT_LANG_MARKDOWN}, {"c", TXT_LANG_C},
			{"js", TXT_LANG_JAVASCRIPT}, {"jsx", TXT_LANG_JAVASCRIPT},    {"tsx", TXT_LANG_JAVASCRIPT},
		};
		for (size_t i = 0; i < sizeof later / sizeof later[0]; ++i)
		{
			expected = dd_string_eq(ext_str, syntax_cstr(later[i].ext)) ? (uint64_t)later[i].lang : expected;
		}
		return (uint64_t)txt_language_from_extension(ext_str) == expected;
	}
	bool fits = true;
	uint64_t hash = 0;
	uint64_t lang = 0;
	if (txt_golden_is(tag, "file"))
	{
		const dd_string name = txt_golden_field(record);
		lang = txt_golden_u64(txt_golden_field(record));
		const size_t room = (size_t)txt_golden_u64(txt_golden_field(record));
		char path[128];
		(void)snprintf(path, sizeof path, "golden/text_syntax/%.*s", (int)name.len, (const char*)name.p);
		const dd_view_u8 bytes = dd_test_fixture(t, path);
		*ok = bytes.len != 0 && lang <= TXT_LANG_MARKDOWN;
		hash = *ok ? syntax_hash_text((txt_language)lang, dd_string_make(bytes.p, bytes.len), room, &fits) : 0;
	}
	else if (txt_golden_is(tag, "generated"))
	{
		const uint64_t seed = txt_golden_u64(txt_golden_field(record));
		lang = txt_golden_u64(txt_golden_field(record));
		*ok = lang <= TXT_LANG_MARKDOWN;
		hash = *ok ? syntax_hash_text((txt_language)lang, syntax_generated(seed), 0, &fits) : 0;
	}
	else
	{
		*ok = false;
		return false;
	}
	return fits && hash == txt_golden_x64(txt_golden_field(record));
}

/* Each record of golden/text_syntax.txt is one answer of an earlier implementation's highlighters:
     file <name under golden/text_syntax/> <language> <room, 0 for each line's own> <hash>
     generated <seed> <language> <hash>
     ext <extension hex> <language>
   languages numbered as txt_language numbers them, plain text and Markdown only but for ext, hashes as
   syntax_hash_text makes them, 16 hex digits. */
static void sources_and_generated_lines_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_syntax.txt", &g))
	{
		return;
	}
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string line = record;
		const dd_string tag = txt_golden_field(&record);
		bool ok = true;
		const bool same = syntax_check(t, tag, &record, &ok);
		if (!ok || !same)
		{
			char what[300];
			(void)snprintf(what, sizeof what, "%s: %.*s", ok ? "differs" : "malformed",
			               (int)(line.len < 240 ? line.len : 240), (const char*)line.p);
			txt_diff_note(&diff, what);
		}
	}
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

static const dd_test_case syntax_cases[] = {
	{"languages_are_named_from_extensions", languages_are_named_from_extensions},
	{"cpp_is_highlighted", cpp_is_highlighted},
	{"cpp_names_are_told_apart", cpp_names_are_told_apart},
	{"words_are_read_in_their_place", words_are_read_in_their_place},
	{"a_construct_carries_to_the_next_line", a_construct_carries_to_the_next_line},
	{"languages_are_told_apart", languages_are_told_apart},
	{"markdown_headings_and_bullets_are_highlighted", markdown_headings_and_bullets_are_highlighted},
	{"a_markdown_fence_continues_across_lines", a_markdown_fence_continues_across_lines},
	{"plain_text_is_left_unstyled", plain_text_is_left_unstyled},
	{"runs_stop_at_the_room", runs_stop_at_the_room},
	{"ascii_case_is_ignored_in_names", ascii_case_is_ignored_in_names},
	{"block_comments_templates_plain_and_md_edge_cases", block_comments_templates_plain_and_md_edge_cases},
	{"sources_and_generated_lines_match_the_golden_file", sources_and_generated_lines_match_the_golden_file},
};

const dd_test_suite txt_syntax_suite = {"text.syntax", syntax_cases, sizeof syntax_cases / sizeof syntax_cases[0]};

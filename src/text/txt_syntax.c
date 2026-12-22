// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the syntax highlighters, one scanner per language, and the Markdown line highlighter.

#include "libdesktop/text/syntax.h"
#include "txt_internal.h"

#include <string.h>

// The scanners classify ASCII alone, with no locale: a byte of 0x80 or more is a word byte, as it is in UTF-8. Keyword
// sets are sorted by byte, so membership is a binary search; the PowerShell sets are lower case and compare with ASCII
// case folded.

typedef enum syn_lang
{
	SYN_CPP,
	SYN_RUST,
	SYN_CSHARP,
	SYN_TYPESCRIPT,
	SYN_PYTHON,
	SYN_PS1,
} syn_lang;

typedef enum syn_word_kind
{
	SYN_WORD_NONE,
	SYN_WORD_KEYWORD,
	SYN_WORD_CONTROL,
} syn_word_kind;

typedef struct syn_rules
{
	syn_lang lang;
	dd_string line_comment;
	dd_string block_open; /* empty when the language has no block comment */
	dd_string block_close;
	uint8_t escape;
	bool hash_preprocessor; /* '#' at the first non-space starts a directive */
	bool dash_in_identifiers;
	bool line_continuation; /* a trailing backslash carries the state to the next line */
} syn_rules;

// What the scanner keeps of the tokens before a word on its line, to say what the word is.
typedef struct syn_context
{
	dd_string previous_word; /* the word just before, when nothing came between them but space */
	dd_string qualifier;     /* the word before the "::" just before */
	bool after_scope;        /* "::" just before */
	bool after_member;       /* "." or "->" just before */
	bool after_bracket;      /* "[" just before */
} syn_context;

typedef struct syn_set
{
	const dd_string* words;
	size_t count;
} syn_set;

static const uint32_t syn_cookie_comment = 0x0001u;
static const uint32_t syn_cookie_preprocessor = 0x0002u;
static const uint32_t syn_cookie_ext_comment = 0x0004u;
static const uint32_t syn_cookie_string = 0x0008u;
static const uint32_t syn_cookie_char = 0x0010u;
static const uint32_t syn_cookie_template = 0x0020u;
/* Markdown's only state: the line is inside a fenced block. */
static const uint32_t syn_cookie_md_fence = 0x0001u;

static const dd_string syn_cpp_control_words[] = {
	DD_STR("__except"), DD_STR("__finally"), DD_STR("__leave"),  DD_STR("__try"),     DD_STR("break"),
	DD_STR("case"),     DD_STR("catch"),     DD_STR("co_await"), DD_STR("co_return"), DD_STR("co_yield"),
	DD_STR("continue"), DD_STR("default"),   DD_STR("do"),       DD_STR("else"),      DD_STR("for"),
	DD_STR("goto"),     DD_STR("if"),        DD_STR("return"),   DD_STR("switch"),    DD_STR("throw"),
	DD_STR("try"),      DD_STR("while"),
};

static const dd_string syn_cpp_keyword_words[] = {
	DD_STR("__asm"),
	DD_STR("__based"),
	DD_STR("__cdecl"),
	DD_STR("__declspec"),
	DD_STR("__fastcall"),
	DD_STR("__forceinline"),
	DD_STR("__inline"),
	DD_STR("__int16"),
	DD_STR("__int32"),
	DD_STR("__int64"),
	DD_STR("__int8"),
	DD_STR("__multiple_inheritance"),
	DD_STR("__restrict"),
	DD_STR("__single_inheritance"),
	DD_STR("__stdcall"),
	DD_STR("__uuidof"),
	DD_STR("__virtual_inheritance"),
	DD_STR("alignas"),
	DD_STR("alignof"),
	DD_STR("and"),
	DD_STR("and_eq"),
	DD_STR("asm"),
	DD_STR("auto"),
	DD_STR("bitand"),
	DD_STR("bitor"),
	DD_STR("bool"),
	DD_STR("char"),
	DD_STR("char16_t"),
	DD_STR("char32_t"),
	DD_STR("char8_t"),
	DD_STR("class"),
	DD_STR("compl"),
	DD_STR("concept"),
	DD_STR("const"),
	DD_STR("const_cast"),
	DD_STR("consteval"),
	DD_STR("constexpr"),
	DD_STR("constinit"),
	DD_STR("decltype"),
	DD_STR("delete"),
	DD_STR("dllexport"),
	DD_STR("dllimport"),
	DD_STR("double"),
	DD_STR("dynamic_cast"),
	DD_STR("enum"),
	DD_STR("explicit"),
	DD_STR("export"),
	DD_STR("extern"),
	DD_STR("false"),
	DD_STR("final"),
	DD_STR("float"),
	DD_STR("friend"),
	DD_STR("inline"),
	DD_STR("int"),
	DD_STR("interface"),
	DD_STR("long"),
	DD_STR("mutable"),
	DD_STR("naked"),
	DD_STR("namespace"),
	DD_STR("new"),
	DD_STR("noexcept"),
	DD_STR("not"),
	DD_STR("not_eq"),
	DD_STR("nullptr"),
	DD_STR("operator"),
	DD_STR("or"),
	DD_STR("or_eq"),
	DD_STR("override"),
	DD_STR("private"),
	DD_STR("protected"),
	DD_STR("public"),
	DD_STR("register"),
	DD_STR("reinterpret_cast"),
	DD_STR("requires"),
	DD_STR("short"),
	DD_STR("signed"),
	DD_STR("sizeof"),
	DD_STR("static"),
	DD_STR("static_assert"),
	DD_STR("static_cast"),
	DD_STR("struct"),
	DD_STR("template"),
	DD_STR("this"),
	DD_STR("thread_local"),
	DD_STR("true"),
	DD_STR("typedef"),
	DD_STR("typeid"),
	DD_STR("typename"),
	DD_STR("union"),
	DD_STR("unsigned"),
	DD_STR("using"),
	DD_STR("uuid"),
	DD_STR("virtual"),
	DD_STR("void"),
	DD_STR("volatile"),
	DD_STR("wchar_t"),
	DD_STR("xor"),
	DD_STR("xor_eq"),
};

static const dd_string syn_rust_control_words[] = {
	DD_STR("await"), DD_STR("break"), DD_STR("continue"), DD_STR("else"),   DD_STR("for"),   DD_STR("if"),
	DD_STR("in"),    DD_STR("loop"),  DD_STR("match"),    DD_STR("return"), DD_STR("while"), DD_STR("yield"),
};

static const dd_string syn_rust_keyword_words[] = {
	DD_STR("Self"),  DD_STR("abstract"), DD_STR("as"),     DD_STR("async"),    DD_STR("become"), DD_STR("box"),
	DD_STR("const"), DD_STR("crate"),    DD_STR("do"),     DD_STR("dyn"),      DD_STR("enum"),   DD_STR("extern"),
	DD_STR("false"), DD_STR("final"),    DD_STR("fn"),     DD_STR("impl"),     DD_STR("let"),    DD_STR("macro"),
	DD_STR("mod"),   DD_STR("move"),     DD_STR("mut"),    DD_STR("override"), DD_STR("priv"),   DD_STR("pub"),
	DD_STR("ref"),   DD_STR("self"),     DD_STR("static"), DD_STR("struct"),   DD_STR("super"),  DD_STR("trait"),
	DD_STR("true"),  DD_STR("try"),      DD_STR("type"),   DD_STR("typeof"),   DD_STR("unsafe"), DD_STR("unsized"),
	DD_STR("use"),   DD_STR("virtual"),  DD_STR("where"),
};

static const dd_string syn_csharp_control_words[] = {
	DD_STR("await"),   DD_STR("break"), DD_STR("case"),  DD_STR("catch"),   DD_STR("continue"),
	DD_STR("default"), DD_STR("do"),    DD_STR("else"),  DD_STR("finally"), DD_STR("for"),
	DD_STR("foreach"), DD_STR("goto"),  DD_STR("if"),    DD_STR("return"),  DD_STR("switch"),
	DD_STR("throw"),   DD_STR("try"),   DD_STR("using"), DD_STR("while"),   DD_STR("yield"),
};

static const dd_string syn_csharp_keyword_words[] = {
	DD_STR("abstract"), DD_STR("as"),       DD_STR("async"),     DD_STR("base"),      DD_STR("bool"),
	DD_STR("byte"),     DD_STR("char"),     DD_STR("checked"),   DD_STR("class"),     DD_STR("const"),
	DD_STR("decimal"),  DD_STR("delegate"), DD_STR("double"),    DD_STR("enum"),      DD_STR("event"),
	DD_STR("explicit"), DD_STR("extern"),   DD_STR("false"),     DD_STR("file"),      DD_STR("fixed"),
	DD_STR("float"),    DD_STR("get"),      DD_STR("global"),    DD_STR("implicit"),  DD_STR("in"),
	DD_STR("init"),     DD_STR("int"),      DD_STR("interface"), DD_STR("internal"),  DD_STR("is"),
	DD_STR("lock"),     DD_STR("long"),     DD_STR("nameof"),    DD_STR("namespace"), DD_STR("new"),
	DD_STR("nint"),     DD_STR("not"),      DD_STR("nuint"),     DD_STR("null"),      DD_STR("object"),
	DD_STR("operator"), DD_STR("or"),       DD_STR("out"),       DD_STR("override"),  DD_STR("params"),
	DD_STR("partial"),  DD_STR("private"),  DD_STR("protected"), DD_STR("public"),    DD_STR("readonly"),
	DD_STR("record"),   DD_STR("ref"),      DD_STR("required"),  DD_STR("sbyte"),     DD_STR("scoped"),
	DD_STR("sealed"),   DD_STR("set"),      DD_STR("short"),     DD_STR("sizeof"),    DD_STR("stackalloc"),
	DD_STR("static"),   DD_STR("string"),   DD_STR("struct"),    DD_STR("this"),      DD_STR("true"),
	DD_STR("typeof"),   DD_STR("uint"),     DD_STR("ulong"),     DD_STR("unchecked"), DD_STR("unsafe"),
	DD_STR("ushort"),   DD_STR("var"),      DD_STR("virtual"),   DD_STR("void"),      DD_STR("volatile"),
	DD_STR("when"),     DD_STR("where"),    DD_STR("with"),
};

static const dd_string syn_ts_control_words[] = {
	DD_STR("as"),      DD_STR("await"), DD_STR("break"),  DD_STR("case"),   DD_STR("catch"),   DD_STR("continue"),
	DD_STR("default"), DD_STR("do"),    DD_STR("else"),   DD_STR("export"), DD_STR("finally"), DD_STR("for"),
	DD_STR("from"),    DD_STR("if"),    DD_STR("import"), DD_STR("return"), DD_STR("switch"),  DD_STR("throw"),
	DD_STR("try"),     DD_STR("while"), DD_STR("with"),   DD_STR("yield"),
};

static const dd_string syn_ts_keyword_words[] = {
	DD_STR("abstract"),   DD_STR("any"),     DD_STR("async"),       DD_STR("bigint"),     DD_STR("boolean"),
	DD_STR("class"),      DD_STR("const"),   DD_STR("constructor"), DD_STR("declare"),    DD_STR("delete"),
	DD_STR("enum"),       DD_STR("extends"), DD_STR("false"),       DD_STR("function"),   DD_STR("get"),
	DD_STR("implements"), DD_STR("in"),      DD_STR("infer"),       DD_STR("instanceof"), DD_STR("interface"),
	DD_STR("is"),         DD_STR("keyof"),   DD_STR("let"),         DD_STR("module"),     DD_STR("namespace"),
	DD_STR("never"),      DD_STR("new"),     DD_STR("null"),        DD_STR("number"),     DD_STR("object"),
	DD_STR("override"),   DD_STR("private"), DD_STR("protected"),   DD_STR("public"),     DD_STR("readonly"),
	DD_STR("satisfies"),  DD_STR("set"),     DD_STR("static"),      DD_STR("string"),     DD_STR("super"),
	DD_STR("symbol"),     DD_STR("this"),    DD_STR("true"),        DD_STR("type"),       DD_STR("typeof"),
	DD_STR("undefined"),  DD_STR("unique"),  DD_STR("unknown"),     DD_STR("var"),        DD_STR("void"),
};

static const dd_string syn_py_control_words[] = {
	DD_STR("as"),   DD_STR("await"),  DD_STR("break"),   DD_STR("continue"), DD_STR("elif"),
	DD_STR("else"), DD_STR("except"), DD_STR("finally"), DD_STR("for"),      DD_STR("from"),
	DD_STR("if"),   DD_STR("import"), DD_STR("pass"),    DD_STR("raise"),    DD_STR("return"),
	DD_STR("try"),  DD_STR("while"),  DD_STR("with"),    DD_STR("yield"),
};

static const dd_string syn_py_keyword_words[] = {
	DD_STR("False"),  DD_STR("None"),     DD_STR("True"), DD_STR("and"),    DD_STR("assert"), DD_STR("async"),
	DD_STR("class"),  DD_STR("def"),      DD_STR("del"),  DD_STR("global"), DD_STR("in"),     DD_STR("is"),
	DD_STR("lambda"), DD_STR("nonlocal"), DD_STR("not"),  DD_STR("or"),
};

static const dd_string syn_ps_control_words[] = {
	DD_STR("break"),  DD_STR("catch"),   DD_STR("continue"), DD_STR("do"),      DD_STR("else"),  DD_STR("elseif"),
	DD_STR("exit"),   DD_STR("finally"), DD_STR("for"),      DD_STR("foreach"), DD_STR("if"),    DD_STR("return"),
	DD_STR("switch"), DD_STR("throw"),   DD_STR("trap"),     DD_STR("try"),     DD_STR("until"), DD_STR("while"),
};

static const dd_string syn_ps_keyword_words[] = {
	DD_STR("begin"),   DD_STR("class"),    DD_STR("data"),         DD_STR("define"),   DD_STR("dynamicparam"),
	DD_STR("end"),     DD_STR("enum"),     DD_STR("filter"),       DD_STR("from"),     DD_STR("function"),
	DD_STR("hidden"),  DD_STR("in"),       DD_STR("inlinescript"), DD_STR("parallel"), DD_STR("param"),
	DD_STR("process"), DD_STR("sequence"), DD_STR("using"),        DD_STR("var"),      DD_STR("workflow"),
};

static const dd_string syn_std_type_words[] = {
	DD_STR("allocator"),
	DD_STR("any"),
	DD_STR("array"),
	DD_STR("atomic"),
	DD_STR("basic_string"),
	DD_STR("bitset"),
	DD_STR("byte"),
	DD_STR("deque"),
	DD_STR("duration"),
	DD_STR("error_code"),
	DD_STR("exception"),
	DD_STR("fstream"),
	DD_STR("function"),
	DD_STR("ifstream"),
	DD_STR("initializer_list"),
	DD_STR("invalid_argument"),
	DD_STR("istream"),
	DD_STR("istringstream"),
	DD_STR("list"),
	DD_STR("logic_error"),
	DD_STR("map"),
	DD_STR("multimap"),
	DD_STR("multiset"),
	DD_STR("mutex"),
	DD_STR("ofstream"),
	DD_STR("optional"),
	DD_STR("ostream"),
	DD_STR("ostringstream"),
	DD_STR("out_of_range"),
	DD_STR("pair"),
	DD_STR("path"),
	DD_STR("priority_queue"),
	DD_STR("queue"),
	DD_STR("recursive_mutex"),
	DD_STR("reference_wrapper"),
	DD_STR("regex"),
	DD_STR("runtime_error"),
	DD_STR("set"),
	DD_STR("shared_mutex"),
	DD_STR("shared_ptr"),
	DD_STR("span"),
	DD_STR("stack"),
	DD_STR("string"),
	DD_STR("string_view"),
	DD_STR("stringstream"),
	DD_STR("thread"),
	DD_STR("time_point"),
	DD_STR("tuple"),
	DD_STR("u16string"),
	DD_STR("u32string"),
	DD_STR("u8string"),
	DD_STR("unique_ptr"),
	DD_STR("unordered_map"),
	DD_STR("unordered_set"),
	DD_STR("variant"),
	DD_STR("vector"),
	DD_STR("weak_ptr"),
	DD_STR("wstring"),
	DD_STR("wstring_view"),
};

static const syn_set syn_cpp_control = {syn_cpp_control_words,
                                        sizeof syn_cpp_control_words / sizeof syn_cpp_control_words[0]};
static const syn_set syn_cpp_keywords = {syn_cpp_keyword_words,
                                         sizeof syn_cpp_keyword_words / sizeof syn_cpp_keyword_words[0]};
static const syn_set syn_rust_control = {syn_rust_control_words,
                                         sizeof syn_rust_control_words / sizeof syn_rust_control_words[0]};
static const syn_set syn_rust_keywords = {syn_rust_keyword_words,
                                          sizeof syn_rust_keyword_words / sizeof syn_rust_keyword_words[0]};
static const syn_set syn_csharp_control = {syn_csharp_control_words,
                                           sizeof syn_csharp_control_words / sizeof syn_csharp_control_words[0]};
static const syn_set syn_csharp_keywords = {syn_csharp_keyword_words,
                                            sizeof syn_csharp_keyword_words / sizeof syn_csharp_keyword_words[0]};
static const syn_set syn_ts_control = {syn_ts_control_words,
                                       sizeof syn_ts_control_words / sizeof syn_ts_control_words[0]};
static const syn_set syn_ts_keywords = {syn_ts_keyword_words,
                                        sizeof syn_ts_keyword_words / sizeof syn_ts_keyword_words[0]};
static const syn_set syn_py_control = {syn_py_control_words,
                                       sizeof syn_py_control_words / sizeof syn_py_control_words[0]};
static const syn_set syn_py_keywords = {syn_py_keyword_words,
                                        sizeof syn_py_keyword_words / sizeof syn_py_keyword_words[0]};
static const syn_set syn_ps_control = {syn_ps_control_words,
                                       sizeof syn_ps_control_words / sizeof syn_ps_control_words[0]};
static const syn_set syn_ps_keywords = {syn_ps_keyword_words,
                                        sizeof syn_ps_keyword_words / sizeof syn_ps_keyword_words[0]};
static const syn_set syn_std_types = {syn_std_type_words, sizeof syn_std_type_words / sizeof syn_std_type_words[0]};

static const syn_rules syn_cpp_rules = {SYN_CPP, DD_STR("//"), DD_STR("/*"), DD_STR("*/"), '\\', true, false, true};
static const syn_rules syn_rust_rules = {SYN_RUST, DD_STR("//"), DD_STR("/*"), DD_STR("*/"), '\\', false, false, false};
static const syn_rules syn_csharp_rules = {SYN_CSHARP, DD_STR("//"), DD_STR("/*"), DD_STR("*/"),
                                           '\\',       true,         false,        false};
static const syn_rules syn_ts_rules = {SYN_TYPESCRIPT, DD_STR("//"), DD_STR("/*"), DD_STR("*/"),
                                       '\\',           false,        false,        false};
static const syn_rules syn_python_rules = {SYN_PYTHON, DD_STR("#"), DD_STR(""), DD_STR(""), '\\', false, false, false};
static const syn_rules syn_ps1_rules = {SYN_PS1, DD_STR("#"), DD_STR("<#"), DD_STR("#>"), '`', false, true, false};

static uint8_t syn_lower(const uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + ('a' - 'A')) : c;
}

static bool syn_is_alnum(const uint8_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool syn_is_space(const uint8_t c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static bool syn_is_digit(const uint8_t c)
{
	return c >= '0' && c <= '9';
}

static bool syn_is_word_start(const uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

// Whether text equals a literal of at least one byte.
static bool syn_is(const dd_string text, const char* literal)
{
	const size_t n = strlen(literal);
	return text.len == n && memcmp(text.p, literal, n) == 0;
}

static bool syn_ends_with(const dd_string text, const char* literal)
{
	const size_t n = strlen(literal);
	return text.len >= n && memcmp(text.p + (text.len - n), literal, n) == 0;
}

static int32_t syn_compare(const dd_string a, const dd_string b, const bool fold)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	for (size_t i = 0; i < n; ++i)
	{
		const uint8_t x = fold ? syn_lower(a.p[i]) : a.p[i];
		const uint8_t y = fold ? syn_lower(b.p[i]) : b.p[i];
		if (x != y)
		{
			return x < y ? -1 : 1;
		}
	}
	return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

static bool syn_in_set(const syn_set* set, const dd_string word, const bool fold)
{
	size_t lo = 0;
	size_t hi = set->count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const int32_t order = syn_compare(set->words[mid], word, fold);
		if (order == 0)
		{
			return true;
		}
		if (order < 0)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return false;
}

static syn_context syn_fresh_context(void)
{
	const syn_context context = {{NULL, 0}, {NULL, 0}, false, false, false};
	return context;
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

static syn_word_kind syn_keyword_kind(const syn_lang lang, const dd_string text)
{
	if (text.len > 30)
	{
		return SYN_WORD_NONE;
	}

	const syn_set* control = &syn_cpp_control;
	const syn_set* keywords = &syn_cpp_keywords;
	bool fold = false;
	switch (lang)
	{
	case SYN_RUST:
		control = &syn_rust_control;
		keywords = &syn_rust_keywords;
		break;
	case SYN_CSHARP:
		control = &syn_csharp_control;
		keywords = &syn_csharp_keywords;
		break;
	case SYN_TYPESCRIPT:
		control = &syn_ts_control;
		keywords = &syn_ts_keywords;
		break;
	case SYN_PYTHON:
		control = &syn_py_control;
		keywords = &syn_py_keywords;
		break;
	case SYN_PS1:
		control = &syn_ps_control;
		keywords = &syn_ps_keywords;
		fold = true;
		break;
	case SYN_CPP: break;
	}
	if (syn_in_set(control, text, fold))
	{
		return SYN_WORD_CONTROL;
	}
	return syn_in_set(keywords, text, fold) ? SYN_WORD_KEYWORD : SYN_WORD_NONE;
}

static bool syn_introduces_type(const syn_lang lang, const dd_string word)
{
	switch (lang)
	{
	case SYN_CPP:
		return syn_is(word, "class") || syn_is(word, "struct") || syn_is(word, "union") || syn_is(word, "enum") ||
		       syn_is(word, "namespace") || syn_is(word, "typename") || syn_is(word, "concept") ||
		       syn_is(word, "new") || syn_is(word, "using");
	case SYN_RUST:
		return syn_is(word, "struct") || syn_is(word, "enum") || syn_is(word, "trait") || syn_is(word, "impl") ||
		       syn_is(word, "type") || syn_is(word, "mod") || syn_is(word, "union");
	case SYN_CSHARP:
		return syn_is(word, "class") || syn_is(word, "struct") || syn_is(word, "record") || syn_is(word, "interface") ||
		       syn_is(word, "enum") || syn_is(word, "delegate") || syn_is(word, "namespace") || syn_is(word, "new") ||
		       syn_is(word, "is") || syn_is(word, "as");
	case SYN_TYPESCRIPT:
		return syn_is(word, "class") || syn_is(word, "interface") || syn_is(word, "type") || syn_is(word, "enum") ||
		       syn_is(word, "namespace") || syn_is(word, "extends") || syn_is(word, "implements") ||
		       syn_is(word, "new");
	case SYN_PYTHON: return syn_is(word, "class");
	case SYN_PS1: return false;
	}
	return false;
}

static bool syn_is_std_type(const dd_string word)
{
	return syn_in_set(&syn_std_types, word, false);
}

static bool syn_is_constant_name(const dd_string word)
{
	size_t letters = 0;
	for (size_t i = 0; i < word.len; ++i)
	{
		const uint8_t c = word.p[i];
		if (c >= 'a' && c <= 'z')
		{
			return false;
		}
		if (c >= 'A' && c <= 'Z')
		{
			++letters;
		}
	}
	return letters > 0 && word.len > 1;
}

static bool syn_is_camel_case(const dd_string word)
{
	if (word.len <= 1 || word.p[0] < 'A' || word.p[0] > 'Z')
	{
		return false;
	}
	for (size_t i = 0; i < word.len; ++i)
	{
		if (word.p[i] >= 'a' && word.p[i] <= 'z')
		{
			return true;
		}
	}
	return false;
}

// The end of the number starting at i: digits, a radix prefix, a fraction, an exponent and its sign, a suffix, and
// C++'s digit separators.
static size_t syn_number_end(const dd_string line, const size_t i, const bool separators)
{
	const size_t len = line.len;
	const bool hex = line.p[i] == '0' && i + 1 < len && (line.p[i + 1] == 'x' || line.p[i + 1] == 'X');
	size_t j = i;
	while (j < len)
	{
		const uint8_t c = line.p[j];
		if (syn_is_alnum(c) || c == '.' || c == '_')
		{
			++j;
			continue;
		}
		if (j > i)
		{
			const uint8_t before = line.p[j - 1];
			if ((c == '+' || c == '-') && !hex && (before == 'e' || before == 'E' || before == 'p' || before == 'P'))
			{
				++j;
				continue;
			}
		}
		if (separators && c == '\'' && j > i && j + 1 < len && syn_is_alnum(line.p[j + 1]))
		{
			++j;
			continue;
		}
		break;
	}
	return j;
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

// A two-character token is matched on its second character, so its start is one back.
static bool syn_token_at(const dd_string line, const size_t i, const dd_string token, size_t* start)
{
	if (token.len == 0)
	{
		return false;
	}

	if (token.len == 1)
	{
		if (line.p[i] != token.p[0])
		{
			return false;
		}
		*start = i;
		return true;
	}

	if (i == 0 || line.p[i] != token.p[1] || line.p[i - 1] != token.p[0])
	{
		return false;
	}
	*start = i - 1;
	return true;
}

// What a word that is no keyword is, from the words and punctuation round it on its line: a call is a function, a name
// before "::" or after class a type, one in a declaration's place a type, an ALL_CAPS name a constant, and any other a
// name.
static txt_style syn_classify_word(const syn_rules* rules, const dd_string line, const size_t start, const size_t end,
                                   const syn_context* context)
{
	const dd_string word = {line.p + start, end - start};
	const syn_lang lang = rules->lang;
	const size_t len = line.len;
	size_t next = end;
	while (next < len && (line.p[next] == ' ' || line.p[next] == '\t'))
	{
		++next;
	}
	const uint8_t next_char = next < len ? line.p[next] : 0;

	if (lang == SYN_PS1)
	{
		if (word.p[0] == '$')
		{
			return TXT_STYLE_CODE_IDENTIFIER;
		}
		if (context->after_bracket)
		{
			return TXT_STYLE_CODE_TYPE;
		}
		// Verb-Noun is a command, whatever it is spelled with.
		if (memchr(word.p, '-', word.len) != NULL)
		{
			return TXT_STYLE_CODE_FUNCTION;
		}
		return next_char == '(' && next == end ? TXT_STYLE_CODE_FUNCTION : TXT_STYLE_NORMAL_TEXT;
	}

	if (syn_introduces_type(lang, context->previous_word))
	{
		return TXT_STYLE_CODE_TYPE;
	}
	if ((lang == SYN_PYTHON && syn_is(context->previous_word, "def")) ||
	    (lang == SYN_RUST && syn_is(context->previous_word, "fn")) ||
	    (lang == SYN_TYPESCRIPT && syn_is(context->previous_word, "function")))
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	if (syn_is_constant_name(word))
	{
		return TXT_STYLE_CODE_CONSTANT;
	}
	// std::string(...) is still the type, constructed.
	if (lang == SYN_CPP && context->after_scope && syn_is(context->qualifier, "std") && syn_is_std_type(word))
	{
		return TXT_STYLE_CODE_TYPE;
	}
	if (next_char == '(')
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	// A Rust macro is called with a bang.
	if (lang == SYN_RUST && next_char == '!' && next == end && next + 1 < len &&
	    (line.p[next + 1] == '(' || line.p[next + 1] == '[' || line.p[next + 1] == '{'))
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	if (lang == SYN_PYTHON && start > 0 && line.p[start - 1] == '@')
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	if (next_char == ':' && next + 1 < len && line.p[next + 1] == ':')
	{
		return TXT_STYLE_CODE_TYPE;
	}

	if (lang == SYN_CPP || lang == SYN_RUST || lang == SYN_CSHARP || lang == SYN_TYPESCRIPT)
	{
		if (next_char == '<' && next == end)
		{
			return TXT_STYLE_CODE_TYPE;
		}
		if (lang == SYN_CPP)
		{
			if (word.len > 2 && syn_ends_with(word, "_t"))
			{
				return TXT_STYLE_CODE_TYPE;
			}
			if (context->after_scope && next_char == '{' && next == end)
			{
				return TXT_STYLE_CODE_TYPE;
			}
			if (!context->after_member)
			{
				// A type's place in a declaration: before a name, or before the * or & of one - "T* p", "T& r".
				size_t at = next;
				if (at == end)
				{
					while (at < len && (line.p[at] == '*' || line.p[at] == '&'))
					{
						++at;
					}
				}
				while (at < len && (line.p[at] == ' ' || line.p[at] == '\t'))
				{
					++at;
				}
				if ((at > next || next > end) && at < len && syn_is_word_start(line.p[at]))
				{
					size_t word_end = at;
					while (word_end < len && (syn_is_word_start(line.p[word_end]) || syn_is_digit(line.p[word_end])))
					{
						++word_end;
					}
					const dd_string next_word = {line.p + at, word_end - at};
					if (syn_keyword_kind(lang, next_word) == SYN_WORD_NONE)
					{
						return TXT_STYLE_CODE_TYPE;
					}
				}
			}
		}
	}

	if (syn_is_camel_case(word))
	{
		return TXT_STYLE_CODE_TYPE;
	}
	return TXT_STYLE_CODE_IDENTIFIER;
}

static uint32_t syn_highlight_code(const syn_rules* rules, uint32_t cookie, const dd_string line,
                                   const txt_block_slice runs, size_t* count)
{
	*count = 0;
	if (line.len == 0)
	{
		return cookie & syn_cookie_ext_comment;
	}

	const size_t len = line.len;
	const bool collect = runs.len != 0;

	// Only a carried block comment can precede the '#' of a directive.
	bool first_char = (cookie & ~syn_cookie_ext_comment) == 0;
	// The directive this line holds - "#include" - and whether its name, the next word, is still to come.
	dd_string directive = {NULL, 0};
	bool directive_name_due = false;
	// A pragma, an error or a warning says nothing that is code, so its words keep the directive's colour.
	bool raw_directive = false;
	syn_context context = syn_fresh_context();

	// A line that starts inside a construct starts in its colour.
	if (cookie & (syn_cookie_comment | syn_cookie_ext_comment))
	{
		syn_add(runs, count, 0, TXT_STYLE_CODE_COMMENT);
	}
	else if (cookie & (syn_cookie_char | syn_cookie_string | syn_cookie_template))
	{
		syn_add(runs, count, 0, TXT_STYLE_CODE_STRING);
	}
	else
	{
		syn_add(runs, count, 0, TXT_STYLE_NORMAL_TEXT);
	}

	size_t i = 0;
	while (i < len)
	{
		const uint8_t c = line.p[i];

		if (cookie & syn_cookie_comment)
		{
			break;
		}

		if (cookie & (syn_cookie_string | syn_cookie_char | syn_cookie_template))
		{
			const uint8_t quote = (cookie & syn_cookie_template) ? '`' : ((cookie & syn_cookie_string) ? '"' : '\'');
			if (c == rules->escape && i + 1 < len)
			{
				syn_add(runs, count, i, TXT_STYLE_CODE_ESCAPE);
				// Past the escaped character, all of it where it is more than a byte.
				i += 2;
				while (i < len && (line.p[i] & 0xC0) == 0x80)
				{
					++i;
				}
				if (i < len)
				{
					syn_add(runs, count, i, TXT_STYLE_CODE_STRING);
				}
				continue;
			}
			if (c == quote)
			{
				cookie &= ~(syn_cookie_string | syn_cookie_char | syn_cookie_template);
				syn_add(runs, count, i + 1, TXT_STYLE_NORMAL_TEXT);
			}
			++i;
			continue;
		}

		size_t token_start = 0;

		if (cookie & syn_cookie_ext_comment)
		{
			if (syn_token_at(line, i, rules->block_close, &token_start))
			{
				cookie &= ~syn_cookie_ext_comment;
				syn_add(runs, count, i + 1, TXT_STYLE_NORMAL_TEXT);
			}
			++i;
			continue;
		}

		// A block comment comes before a line comment, or PowerShell's '<#' reads as a '#' comment.
		if (syn_token_at(line, i, rules->block_open, &token_start))
		{
			syn_add(runs, count, token_start, TXT_STYLE_CODE_COMMENT);
			cookie |= syn_cookie_ext_comment;
			++i;
			continue;
		}

		if (syn_token_at(line, i, rules->line_comment, &token_start))
		{
			syn_add(runs, count, token_start, TXT_STYLE_CODE_COMMENT);
			cookie |= syn_cookie_comment;
			break;
		}

		if (rules->hash_preprocessor && first_char)
		{
			if (c == '#')
			{
				// The directive's own word, "#include", is the directive's colour; what follows is code.
				size_t j = i + 1;
				while (j < len && (line.p[j] == ' ' || line.p[j] == '\t'))
				{
					++j;
				}
				size_t word_end = j;
				while (word_end < len && syn_is_alnum(line.p[word_end]))
				{
					++word_end;
				}
				directive = (dd_string){line.p + j, word_end - j};
				directive_name_due = syn_is(directive, "define") || syn_is(directive, "undef") ||
				                     syn_is(directive, "ifdef") || syn_is(directive, "ifndef");
				syn_add(runs, count, i, TXT_STYLE_CODE_PREPROCESSOR);
				cookie |= syn_cookie_preprocessor;
				first_char = false;
				raw_directive = syn_is(directive, "pragma") || syn_is(directive, "error") ||
				                syn_is(directive, "warning") || syn_is(directive, "line") ||
				                syn_is(directive, "region") || syn_is(directive, "endregion");
				if (!raw_directive)
				{
					syn_add(runs, count, word_end, TXT_STYLE_NORMAL_TEXT);
				}
				i = word_end;
				continue;
			}
			if (!syn_is_space(c))
			{
				first_char = false;
			}
		}

		if (rules->lang == SYN_TYPESCRIPT && c == '`')
		{
			syn_add(runs, count, i, TXT_STYLE_CODE_STRING);
			cookie |= syn_cookie_template;
			context = syn_fresh_context();
			++i;
			continue;
		}

		if (c == '"' || (c == '\'' && !(rules->lang == SYN_RUST && i + 2 < len && syn_is_word_start(line.p[i + 1]) &&
		                                line.p[i + 2] != '\'')))
		{
			syn_add(runs, count, i, TXT_STYLE_CODE_STRING);
			cookie |= c == '"' ? syn_cookie_string : syn_cookie_char;
			context = syn_fresh_context();
			++i;
			continue;
		}

		if (raw_directive)
		{
			++i;
			continue;
		}

		// The path of an #include in angle brackets reads as the string it is.
		if (c == '<' &&
		    (syn_is(directive, "include") || syn_is(directive, "include_next") || syn_is(directive, "import")))
		{
			size_t close = i + 1;
			while (close < len && line.p[close] != '>')
			{
				++close;
			}
			syn_add(runs, count, i, TXT_STYLE_CODE_STRING);
			i = close + 1 < len ? close + 1 : len;
			syn_add(runs, count, i, TXT_STYLE_NORMAL_TEXT);
			continue;
		}

		// A number, or a word.
		const bool starts_number = syn_is_digit(c) || (c == '.' && i + 1 < len && syn_is_digit(line.p[i + 1]));
		const bool starts_word = syn_is_word_start(c) || (rules->lang == SYN_PS1 && c == '$') ||
		                         (rules->lang == SYN_RUST && c == '\'');
		if (starts_number)
		{
			const size_t end = syn_number_end(line, i, rules->lang == SYN_CPP);
			if (collect)
			{
				syn_add(runs, count, i, TXT_STYLE_CODE_NUMBER);
				syn_add(runs, count, end, TXT_STYLE_NORMAL_TEXT);
			}
			context = syn_fresh_context();
			i = end;
			continue;
		}

		if (starts_word)
		{
			size_t end = i + 1;
			while (end < len && (syn_is_word_start(line.p[end]) || syn_is_digit(line.p[end]) ||
			                     (rules->dash_in_identifiers && line.p[end] == '-' && end + 1 < len &&
			                      syn_is_word_start(line.p[end + 1]))))
			{
				++end;
			}
			const dd_string word = {line.p + i, end - i};

			if (collect)
			{
				txt_style style = TXT_STYLE_NORMAL_TEXT;
				if (c == '\'')
				{
					// A Rust lifetime.
					style = TXT_STYLE_CODE_KEYWORD;
				}
				else
				{
					const syn_word_kind kind = syn_keyword_kind(rules->lang, word);
					if (kind != SYN_WORD_NONE)
					{
						style = kind == SYN_WORD_CONTROL ? TXT_STYLE_CODE_CONTROL : TXT_STYLE_CODE_KEYWORD;
					}
					else if (directive_name_due)
					{
						style = TXT_STYLE_CODE_CONSTANT;
					}
					else if (directive.len != 0 && syn_is(word, "defined"))
					{
						style = TXT_STYLE_CODE_KEYWORD;
					}
					else
					{
						style = syn_classify_word(rules, line, i, end, &context);
					}
				}
				syn_add(runs, count, i, style);
				syn_add(runs, count, end, TXT_STYLE_NORMAL_TEXT);
			}

			directive_name_due = false;
			context = syn_fresh_context();
			context.previous_word = word;
			i = end;
			continue;
		}

		// Space keeps what came before it: "class  name", ":: name".
		if (syn_is_space(c))
		{
			++i;
			continue;
		}

		// Punctuation, which says what the next word is.
		const dd_string qualifier = context.previous_word;
		context = syn_fresh_context();
		if (c == ':' && i + 1 < len && line.p[i + 1] == ':')
		{
			context.after_scope = true;
			context.qualifier = qualifier;
			i += 2;
			continue;
		}
		if (c == '.' || (c == '-' && i + 1 < len && line.p[i + 1] == '>'))
		{
			context.after_member = true;
			i += c == '.' ? 1 : 2;
			continue;
		}
		context.after_bracket = c == '[';
		++i;
	}

	if (!rules->line_continuation || line.p[len - 1] != '\\')
	{
		cookie &= (syn_cookie_ext_comment | syn_cookie_template);
	}

	return cookie;
}

static uint32_t syn_highlight_plain(const dd_string line, const txt_block_slice runs, size_t* count)
{
	*count = 0;
	if (runs.len == 0)
	{
		return 0;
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
	return 0;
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

static uint32_t syn_highlight_markdown(const uint32_t cookie, const dd_string line, const txt_block_slice runs,
                                       size_t* count)
{
	*count = 0;
	const bool fence = txt_md_line_is_fence(line);
	if (fence || (cookie & syn_cookie_md_fence) != 0)
	{
		if (line.len != 0)
		{
			syn_add(runs, count, 0, TXT_STYLE_MD_CODE);
		}
		return fence ? (cookie ^ syn_cookie_md_fence) & syn_cookie_md_fence : syn_cookie_md_fence;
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

static bool syn_has_extension(const dd_string ext, const char* const* names, const size_t n)
{
	for (size_t k = 0; k < n; ++k)
	{
		const size_t len = strlen(names[k]);
		if (ext.len != len)
		{
			continue;
		}
		bool same = true;
		for (size_t i = 0; i < len && same; ++i)
		{
			same = syn_lower(ext.p[i]) == syn_lower((uint8_t)names[k][i]);
		}
		if (same)
		{
			return true;
		}
	}
	return false;
}

uint32_t txt_highlight_line(const txt_language lang, const uint32_t cookie, const dd_string line,
                            const txt_block_slice runs, size_t* count)
{
	LD_CHECK(count != NULL);
	switch (lang)
	{
	case TXT_LANG_MARKDOWN: return syn_highlight_markdown(cookie, line, runs, count);
	case TXT_LANG_CPP: return syn_highlight_code(&syn_cpp_rules, cookie, line, runs, count);
	case TXT_LANG_RUST: return syn_highlight_code(&syn_rust_rules, cookie, line, runs, count);
	case TXT_LANG_CSHARP: return syn_highlight_code(&syn_csharp_rules, cookie, line, runs, count);
	case TXT_LANG_TYPESCRIPT: return syn_highlight_code(&syn_ts_rules, cookie, line, runs, count);
	case TXT_LANG_PYTHON: return syn_highlight_code(&syn_python_rules, cookie, line, runs, count);
	case TXT_LANG_POWERSHELL: return syn_highlight_code(&syn_ps1_rules, cookie, line, runs, count);
	case TXT_LANG_PLAIN: break;
	}
	return syn_highlight_plain(line, runs, count);
}

txt_language txt_language_from_extension(dd_string ext)
{
	if (ext.len != 0 && ext.p[0] == '.')
	{
		ext.p += 1;
		ext.len -= 1;
	}

	static const char* const md_extensions[] = {"md", "markdown"};
	static const char* const cpp_extensions[] = {"c", "cpp", "cxx", "cc", "h", "hh", "hpp", "hxx", "inl", "ixx", "in"};
	static const char* const rust_extensions[] = {"rs"};
	static const char* const csharp_extensions[] = {"cs"};
	static const char* const ts_extensions[] = {"ts", "tsx", "js", "jsx", "mjs", "cjs"};
	static const char* const python_extensions[] = {"py", "pyw"};
	static const char* const ps1_extensions[] = {"ps1", "psm1", "psd1"};

	if (syn_has_extension(ext, md_extensions, sizeof md_extensions / sizeof md_extensions[0]))
	{
		return TXT_LANG_MARKDOWN;
	}

	if (syn_has_extension(ext, cpp_extensions, sizeof cpp_extensions / sizeof cpp_extensions[0]))
	{
		return TXT_LANG_CPP;
	}
	if (syn_has_extension(ext, rust_extensions, sizeof rust_extensions / sizeof rust_extensions[0]))
	{
		return TXT_LANG_RUST;
	}
	if (syn_has_extension(ext, csharp_extensions, sizeof csharp_extensions / sizeof csharp_extensions[0]))
	{
		return TXT_LANG_CSHARP;
	}
	if (syn_has_extension(ext, ts_extensions, sizeof ts_extensions / sizeof ts_extensions[0]))
	{
		return TXT_LANG_TYPESCRIPT;
	}
	if (syn_has_extension(ext, python_extensions, sizeof python_extensions / sizeof python_extensions[0]))
	{
		return TXT_LANG_PYTHON;
	}
	if (syn_has_extension(ext, ps1_extensions, sizeof ps1_extensions / sizeof ps1_extensions[0]))
	{
		return TXT_LANG_POWERSHELL;
	}
	return TXT_LANG_PLAIN;
}

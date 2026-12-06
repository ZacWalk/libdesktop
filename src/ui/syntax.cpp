// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// syntax.cpp — syntax highlighters for the text views.
//
// Each highlighter turns one line into styled runs and returns the cookie the next
// line starts from, so a construct spanning lines — a block comment, a fenced code
// block — continues correctly. They name a text_style rather than a colour, so a
// theme can repalette without touching a scanner.
//
// Choosing a highlighter for a document is the application's business, not this
// layer's: language_from_extension is offered as a convenience, but nothing here
// looks at a path.

#include "libdesktop/ui/syntax.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <span>
#include <string_view>
#include <unordered_set>

namespace ui::syntax
{
	// The scanners were written against this spelling; text_style is the type.
	using style = ui::text_style;

	// Every keyword and extension below is ASCII, and the words the scanners collect are made of the
	// bytes isalnum accepts, so folding ASCII letters is the whole of the case-insensitivity they need.
	// These stand in for libdesktop-core's Unicode-folding comparators, which this library cannot reach;
	// the two differ only for a non-ASCII letter that folds onto an ASCII one, such as the Kelvin sign.
	static constexpr unsigned char ascii_lower(const char c)
	{
		const auto u = static_cast<unsigned char>(c);
		return u >= 'A' && u <= 'Z' ? static_cast<unsigned char>(u - 'A' + 'a') : u;
	}

	struct ascii_ihash
	{
		size_t operator()(const std::string_view s) const
		{
			// 32-bit FNV-1a, which a 32-bit size_t also holds.
			uint32_t h = 2166136261u;
			for (const auto c : s) h = (h ^ ascii_lower(c)) * 16777619u;
			return h;
		}
	};

	struct ascii_ieq
	{
		bool operator()(const std::string_view l, const std::string_view r) const
		{
			if (l.size() != r.size()) return false;
			for (size_t i = 0; i < l.size(); ++i)
				if (ascii_lower(l[i]) != ascii_lower(r[i])) return false;
			return true;
		}
	};

	struct ascii_iless
	{
		bool operator()(const std::string_view l, const std::string_view r) const
		{
			const auto n = l.size() < r.size() ? l.size() : r.size();
			for (size_t i = 0; i < n; ++i)
			{
				const auto a = ascii_lower(l[i]);
				const auto b = ascii_lower(r[i]);
				if (a != b) return a < b;
			}
			return l.size() < r.size();
		}
	};

	static bool is_alnum32(const char c)
	{
		return isalnum(static_cast<unsigned char>(c)) != 0;
	}
	static bool is_space32(const char c)
	{
		return isspace(static_cast<unsigned char>(c)) != 0;
	}
	static bool is_digit32(const char c)
	{
		return isdigit(static_cast<unsigned char>(c)) != 0;
	}

	enum class syntax_lang
	{
		cpp,
		rust,
		csharp,
		typescript,
		python,
		ps1
	};

	enum class word_kind
	{
		none,
		keyword,
		// What decides where the code goes next - if, for, return - which VS Code's palette sets apart
		control,
	};

	static word_kind keyword_kind(const syntax_lang lang, const std::string_view text)
	{
		if (text.size() > 30) return word_kind::none;
		if (lang == syntax_lang::rust)
		{
			static const std::unordered_set<std::string_view> control = {"break",  "continue", "else",  "for",
			                                                             "if",     "in",       "loop",  "match",
			                                                             "return", "while",    "yield", "await"};
			static const std::unordered_set<std::string_view> keywords =
				{"as",   "const", "crate",  "enum",     "extern", "false",  "fn",      "impl",     "let",    "mod",
			     "move", "mut",   "pub",    "ref",      "self",   "Self",   "static",  "struct",   "super",  "trait",
			     "true", "type",  "unsafe", "use",      "where",  "async",  "dyn",     "abstract", "become", "box",
			     "do",   "final", "macro",  "override", "priv",   "typeof", "unsized", "virtual",  "try"};
			if (control.contains(text)) return word_kind::control;
			return keywords.contains(text) ? word_kind::keyword : word_kind::none;
		}
		if (lang == syntax_lang::csharp)
		{
			static const std::unordered_set<std::string_view> control = {
				"await", "break", "case",   "catch",  "continue", "default", "do",   "else",  "finally",
				"for",   "foreach", "goto", "if",     "return",   "switch",  "throw", "try",  "while",
				"yield", "using"};
			static const std::unordered_set<std::string_view> keywords = {
				"abstract", "as",       "async",     "base",      "bool",      "byte",     "char",      "checked",
				"class",    "const",    "decimal",   "delegate",  "double",    "enum",     "event",     "explicit",
				"extern",   "false",    "file",      "fixed",     "float",     "get",      "global",    "implicit",
				"in",       "init",     "int",       "interface", "internal",  "is",       "lock",      "long",
				"nameof",   "namespace","new",       "nint",      "not",       "nuint",    "null",      "object",
				"operator", "or",       "out",       "override",  "params",    "partial",  "private",   "protected",
				"public",   "readonly", "record",    "ref",       "required",  "sbyte",    "scoped",    "sealed",
				"set",      "short",    "sizeof",    "stackalloc","static",    "string",   "struct",    "this",
				"true",     "typeof",   "uint",      "ulong",     "unchecked", "unsafe",   "ushort",    "var",
				"virtual",  "void",     "volatile",  "when",      "where",     "with"};
			if (control.contains(text)) return word_kind::control;
			return keywords.contains(text) ? word_kind::keyword : word_kind::none;
		}
		if (lang == syntax_lang::typescript)
		{
			static const std::unordered_set<std::string_view> control = {
				"as",     "await",  "break",  "case",    "catch",   "continue", "default", "do",
				"else",   "export", "finally","for",     "from",    "if",       "import",  "return",
				"switch", "throw",  "try",    "while",   "with",    "yield"};
			static const std::unordered_set<std::string_view> keywords = {
				"abstract", "any",       "async",    "bigint",    "boolean",   "class",     "const",     "constructor",
				"declare",  "delete",    "enum",     "extends",   "false",     "function",  "get",       "implements",
				"in",       "infer",     "instanceof","interface","is",        "keyof",     "let",       "module",
				"namespace","never",     "new",      "null",      "number",    "object",    "override",  "private",
				"protected","public",    "readonly", "satisfies", "set",       "static",    "string",    "super",
				"symbol",   "this",      "true",     "type",      "typeof",    "undefined", "unique",    "unknown",
				"var",      "void"};
			if (control.contains(text)) return word_kind::control;
			return keywords.contains(text) ? word_kind::keyword : word_kind::none;
		}
		if (lang == syntax_lang::python)
		{
			static const std::unordered_set<std::string_view> control = {"break",  "continue", "elif",   "else",
			                                                             "except", "finally",  "for",    "if",
			                                                             "pass",   "raise",    "return", "try",
			                                                             "while",  "with",     "yield",  "import",
			                                                             "from",   "as",       "await"};
			static const std::unordered_set<std::string_view> keywords = {"False",  "None",     "True",  "and",
			                                                              "assert", "async",    "class", "def",
			                                                              "del",    "global",   "in",    "is",
			                                                              "lambda", "nonlocal", "not",   "or"};
			if (control.contains(text)) return word_kind::control;
			return keywords.contains(text) ? word_kind::keyword : word_kind::none;
		}
		if (lang == syntax_lang::ps1)
		{
			static const std::unordered_set<std::string_view, ascii_ihash, ascii_ieq> control =
				{"break",   "catch", "continue", "do",     "else",  "elseif", "exit", "finally", "for",
			     "foreach", "if",    "return",   "switch", "throw", "trap",   "try",  "until",   "while"};
			static const std::unordered_set<std::string_view, ascii_ihash, ascii_ieq> keywords =
				{"begin",  "class",   "data",     "define", "dynamicparam", "end",          "enum",
			     "filter", "from",    "function", "hidden", "in",           "inlinescript", "parallel",
			     "param",  "process", "sequence", "using",  "var",          "workflow"};
			if (control.contains(text)) return word_kind::control;
			return keywords.contains(text) ? word_kind::keyword : word_kind::none;
		}

		static const std::unordered_set<std::string_view> control = {"break",     "case",     "catch",    "co_await",
		                                                             "co_return", "co_yield", "continue", "default",
		                                                             "do",        "else",     "for",      "goto",
		                                                             "if",        "return",   "switch",   "throw",
		                                                             "try",       "while",    "__except", "__finally",
		                                                             "__leave",   "__try"};
		static const std::unordered_set<std::string_view> keywords = {
			"__asm",
			"__based",
			"__cdecl",
			"__declspec",
			"__fastcall",
			"__forceinline",
			"__inline",
			"__int16",
			"__int32",
			"__int64",
			"__int8",
			"__multiple_inheritance",
			"__restrict",
			"__single_inheritance",
			"__stdcall",
			"__uuidof",
			"__virtual_inheritance",
			"alignas",
			"alignof",
			"and",
			"and_eq",
			"asm",
			"auto",
			"bitand",
			"bitor",
			"bool",
			"char",
			"char16_t",
			"char32_t",
			"char8_t",
			"class",
			"compl",
			"concept",
			"const",
			"const_cast",
			"consteval",
			"constexpr",
			"constinit",
			"decltype",
			"delete",
			"dllexport",
			"dllimport",
			"double",
			"dynamic_cast",
			"enum",
			"explicit",
			"export",
			"extern",
			"false",
			"final",
			"float",
			"friend",
			"inline",
			"int",
			"interface",
			"long",
			"mutable",
			"naked",
			"namespace",
			"new",
			"noexcept",
			"not",
			"not_eq",
			"nullptr",
			"operator",
			"or",
			"or_eq",
			"override",
			"private",
			"protected",
			"public",
			"register",
			"reinterpret_cast",
			"requires",
			"short",
			"signed",
			"sizeof",
			"static",
			"static_assert",
			"static_cast",
			"struct",
			"template",
			"this",
			"thread_local",
			"true",
			"typedef",
			"typeid",
			"typename",
			"union",
			"unsigned",
			"using",
			"uuid",
			"virtual",
			"void",
			"volatile",
			"wchar_t",
			"xor",
			"xor_eq",
		};

		if (control.contains(text)) return word_kind::control;
		return keywords.contains(text) ? word_kind::keyword : word_kind::none;
	}

	// The standard library's own types, named after std::, where nothing else on the line says they are types:
	// std::string(...) and the like
	static bool is_std_type(const std::string_view text)
	{
		static const std::unordered_set<std::string_view> types = {"allocator",
		                                                           "any",
		                                                           "array",
		                                                           "atomic",
		                                                           "basic_string",
		                                                           "bitset",
		                                                           "byte",
		                                                           "deque",
		                                                           "duration",
		                                                           "error_code",
		                                                           "exception",
		                                                           "fstream",
		                                                           "function",
		                                                           "ifstream",
		                                                           "initializer_list",
		                                                           "invalid_argument",
		                                                           "istream",
		                                                           "istringstream",
		                                                           "list",
		                                                           "logic_error",
		                                                           "map",
		                                                           "multimap",
		                                                           "multiset",
		                                                           "mutex",
		                                                           "ofstream",
		                                                           "optional",
		                                                           "ostream",
		                                                           "ostringstream",
		                                                           "out_of_range",
		                                                           "pair",
		                                                           "path",
		                                                           "priority_queue",
		                                                           "queue",
		                                                           "recursive_mutex",
		                                                           "reference_wrapper",
		                                                           "regex",
		                                                           "runtime_error",
		                                                           "set",
		                                                           "shared_mutex",
		                                                           "shared_ptr",
		                                                           "span",
		                                                           "stack",
		                                                           "string",
		                                                           "string_view",
		                                                           "stringstream",
		                                                           "thread",
		                                                           "time_point",
		                                                           "tuple",
		                                                           "u16string",
		                                                           "u32string",
		                                                           "u8string",
		                                                           "unique_ptr",
		                                                           "unordered_map",
		                                                           "unordered_set",
		                                                           "variant",
		                                                           "vector",
		                                                           "weak_ptr",
		                                                           "wstring",
		                                                           "wstring_view"};
		return types.contains(text);
	}

	static bool is_number(const std::string_view text)
	{
		const auto len = static_cast<int>(text.size());
		if (len == 0) return false;

		if (len > 2 && text[0] == '0' && text[1] == 'x')
		{
			for (auto i = 2; i < len; i++)
			{
				if (is_digit32(text[i]) || (text[i] >= 'A' && text[i] <= 'F') || (text[i] >= 'a' && text[i] <= 'f'))
					continue;
				return false;
			}
			return true;
		}
		if (!is_digit32(text[0])) return false;

		int pos = 1;
		while (pos < len && is_digit32(text[pos])) pos++;

		if (pos < len && text[pos] == '.')
		{
			pos++;
			if (pos >= len || !is_digit32(text[pos])) return false;
			while (pos < len && is_digit32(text[pos])) pos++;
		}

		if (pos < len && (text[pos] == 'e' || text[pos] == 'E'))
		{
			pos++;
			if (pos < len && (text[pos] == '+' || text[pos] == '-')) pos++;
			if (pos >= len || !is_digit32(text[pos])) return false;
			while (pos < len && is_digit32(text[pos])) pos++;
		}

		return pos == len;
	}

	static constexpr int COOKIE_COMMENT = 0x0001;
	static constexpr int COOKIE_PREPROCESSOR = 0x0002;
	static constexpr int COOKIE_EXT_COMMENT = 0x0004;
	static constexpr int COOKIE_STRING = 0x0008;
	static constexpr int COOKIE_CHAR = 0x0010;
	static constexpr int COOKIE_TEMPLATE = 0x0020;

	// Highlighter contract: every highlight_* function resets nActualItems to 0 and then fills buf.
	static void add_block(const std::span<text_block> buf, int& nActualItems, const int pos, const style colorindex)
	{
		// The bound is the caller's buffer, not a constant this file happens to pick.
		// An empty span asks for the cookie only, which is what the parse-ahead pass
		// over off-screen lines wants.
		if (nActualItems >= static_cast<int>(buf.size())) return;

		if (nActualItems == 0 || buf[nActualItems - 1].pos <= pos)
		{
			buf[nActualItems].pos = pos;
			buf[nActualItems].style = colorindex;
			nActualItems++;
		}
	}

	// Everything that distinguishes one C-like language from another in the scanner below
	struct syntax_rules
	{
		syntax_lang lang;
		std::string_view line_comment;
		std::string_view block_open; // empty when the language has no block comment
		std::string_view block_close;
		char escape;
		bool hash_preprocessor; // '#' at the first non-space starts a directive
		bool dash_in_identifiers;
		bool line_continuation; // a trailing backslash carries the state to the next line
	};

	static constexpr syntax_rules cpp_rules{syntax_lang::cpp, "//", "/*", "*/", '\\', true, false, true};
	static constexpr syntax_rules rust_rules{syntax_lang::rust, "//", "/*", "*/", '\\', false, false, false};
	static constexpr syntax_rules csharp_rules{syntax_lang::csharp, "//", "/*", "*/", '\\', true, false, false};
	static constexpr syntax_rules ts_rules{syntax_lang::typescript, "//", "/*", "*/", '\\', false, false, false};
	static constexpr syntax_rules python_rules{syntax_lang::python, "#", {}, {}, '\\', false, false, false};
	static constexpr syntax_rules ps1_rules{syntax_lang::ps1, "#", "<#", "#>", '`', false, true, false};

	// A two-character token is matched on its second character, so the block starts one back
	static bool token_at(const std::string_view line, const int i, const std::string_view token, int& start)
	{
		if (token.empty()) return false;

		if (token.size() == 1)
		{
			if (line[i] != token[0]) return false;
			start = i;
			return true;
		}

		if (i == 0 || line[i] != token[1] || line[i - 1] != token[0]) return false;
		start = i - 1;
		return true;
	}

	static bool is_word_start(const char c)
	{
		const auto u = static_cast<unsigned char>(c);
		return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || u == '_' || u >= 0x80;
	}

	// The end of the number starting at i: digits, a radix prefix, a fraction, an exponent and its sign, a suffix,
	// and C++'s digit separators
	static int number_end(const std::string_view line, const int i, const bool separators)
	{
		const auto len = static_cast<int>(line.size());
		const auto hex = line[i] == '0' && i + 1 < len && (line[i + 1] == 'x' || line[i + 1] == 'X');
		auto j = i;
		while (j < len)
		{
			const auto c = line[j];
			if (is_alnum32(c) || c == '.' || c == '_')
			{
				++j;
				continue;
			}
			const auto before = line[j - 1];
			if ((c == '+' || c == '-') && j > i && !hex &&
			    (before == 'e' || before == 'E' || before == 'p' || before == 'P'))
			{
				++j;
				continue;
			}
			if (separators && c == '\'' && j > i && j + 1 < len && is_alnum32(line[j + 1]))
			{
				++j;
				continue;
			}
			break;
		}
		return j;
	}

	static bool is_constant_name(const std::string_view word)
	{
		auto letters = 0;
		for (const auto c : word)
		{
			if (c >= 'a' && c <= 'z') return false;
			if (c >= 'A' && c <= 'Z') ++letters;
		}
		return letters > 0 && word.size() > 1;
	}

	static bool is_camel_case(const std::string_view word)
	{
		return word.size() > 1 && word[0] >= 'A' && word[0] <= 'Z' &&
		       std::ranges::any_of(word, [](const char c) { return c >= 'a' && c <= 'z'; });
	}

	// What the scanner keeps of the tokens before a word on its line, to say what the word is
	struct word_context
	{
		std::string_view previous_word; // the word just before, when nothing came between them but space
		std::string_view qualifier;     // the word before the "::" just before
		bool after_scope = false;       // "::" just before
		bool after_member = false;      // "." or "->" just before
		bool after_bracket = false;     // "[" just before
	};

	static bool introduces_type(const syntax_lang lang, const std::string_view word)
	{
		switch (lang)
		{
		case syntax_lang::cpp:
			return word == "class" || word == "struct" || word == "union" || word == "enum" || word == "namespace" ||
			       word == "typename" || word == "concept" || word == "new" || word == "using";
		case syntax_lang::rust:
			return word == "struct" || word == "enum" || word == "trait" || word == "impl" || word == "type" ||
			       word == "mod" || word == "union";
		case syntax_lang::csharp:
			return word == "class" || word == "struct" || word == "record" || word == "interface" || word == "enum" ||
			       word == "delegate" || word == "namespace" || word == "new" || word == "is" || word == "as";
		case syntax_lang::typescript:
			return word == "class" || word == "interface" || word == "type" || word == "enum" || word == "namespace" ||
			       word == "extends" || word == "implements" || word == "new";
		case syntax_lang::python: return word == "class";
		case syntax_lang::ps1: return false;
		}
		return false;
	}

	// What a word that is no keyword is, from the words and punctuation round it on its line: a call is a function, a
	// name before "::" or after class a type, one in a declaration's place a type, an ALL_CAPS name a constant, and
	// any other a name
	static style classify_word(const syntax_rules& rules, const std::string_view line, const int start, const int end,
	                           const word_context& context)
	{
		const auto word = line.substr(start, end - start);
		const auto lang = rules.lang;
		const auto len = static_cast<int>(line.size());
		auto next = end;
		while (next < len && (line[next] == ' ' || line[next] == '\t')) ++next;
		const auto next_char = next < len ? line[next] : '\0';

		if (lang == syntax_lang::ps1)
		{
			if (word.front() == '$') return style::code_identifier;
			if (context.after_bracket) return style::code_type;
			// Verb-Noun is a command, whatever it is spelled with
			if (word.contains('-')) return style::code_function;
			return next_char == '(' && next == end ? style::code_function : style::normal_text;
		}

		if (introduces_type(lang, context.previous_word)) return style::code_type;
		if ((lang == syntax_lang::python && context.previous_word == "def") ||
		    (lang == syntax_lang::rust && context.previous_word == "fn") ||
		    (lang == syntax_lang::typescript && context.previous_word == "function"))
			return style::code_function;
		if (is_constant_name(word)) return style::code_constant;
		// std::string(...) is still the type, constructed
		if (lang == syntax_lang::cpp && context.after_scope && context.qualifier == "std" && is_std_type(word))
			return style::code_type;
		if (next_char == '(') return style::code_function;
		// A Rust macro is called with a bang
		if (lang == syntax_lang::rust && next_char == '!' && next == end && next + 1 < len &&
		    (line[next + 1] == '(' || line[next + 1] == '[' || line[next + 1] == '{'))
			return style::code_function;
		if (lang == syntax_lang::python && start > 0 && line[start - 1] == '@') return style::code_function;
		if (next_char == ':' && next + 1 < len && line[next + 1] == ':') return style::code_type;

		if (lang == syntax_lang::cpp || lang == syntax_lang::rust || lang == syntax_lang::csharp ||
		    lang == syntax_lang::typescript)
		{
			if (next_char == '<' && next == end) return style::code_type;
			if (lang == syntax_lang::cpp)
			{
				if (word.size() > 2 && word.ends_with("_t")) return style::code_type;
				if (context.after_scope && next_char == '{' && next == end) return style::code_type;
				if (!context.after_member)
				{
					// A type's place in a declaration: before a name, or before the * or & of one - "T* p", "T& r"
					auto at = next;
					if (at == end)
						while (at < len && (line[at] == '*' || line[at] == '&')) ++at;
					while (at < len && (line[at] == ' ' || line[at] == '\t')) ++at;
					if ((at > next || next > end) && at < len && is_word_start(line[at]))
					{
						auto word_end = at;
						while (word_end < len && (is_word_start(line[word_end]) || is_digit32(line[word_end])))
							++word_end;
						if (keyword_kind(lang, line.substr(at, word_end - at)) == word_kind::none)
							return style::code_type;
					}
				}
			}
		}

		if (is_camel_case(word)) return style::code_type;
		return style::code_identifier;
	}

	static uint32_t highlight_code(const syntax_rules& rules, uint32_t dwCookie, const std::string_view line_view,
	                               const std::span<text_block> buf, int& nActualItems)
	{
		nActualItems = 0;

		if (line_view.empty()) return dwCookie & COOKIE_EXT_COMMENT;

		const auto len = static_cast<int>(line_view.size());
		const auto collect = !buf.empty();

		// Only a carried block comment can precede the '#' of a directive
		auto first_char = (dwCookie & ~COOKIE_EXT_COMMENT) == 0;
		// The directive this line holds - "#include" - and whether its name, the next word, is still to come
		std::string_view directive;
		auto directive_name_due = false;
		// A pragma, an error or a warning says nothing that is code, so its words keep the directive's colour
		auto raw_directive = false;
		word_context context;

		const auto add = [&](const int pos, const style s)
		{
			add_block(buf, nActualItems, pos, s);
		};

		// A line that starts inside a construct starts in its colour
		if (dwCookie & (COOKIE_COMMENT | COOKIE_EXT_COMMENT)) add(0, style::code_comment);
		else if (dwCookie & (COOKIE_CHAR | COOKIE_STRING | COOKIE_TEMPLATE)) add(0, style::code_string);
		else add(0, style::normal_text);

		auto i = 0;
		while (i < len)
		{
			const auto c = line_view[i];

			if (dwCookie & COOKIE_COMMENT) break;

			if (dwCookie & (COOKIE_STRING | COOKIE_CHAR | COOKIE_TEMPLATE))
			{
				const auto quote = (dwCookie & COOKIE_TEMPLATE) ? '`' : ((dwCookie & COOKIE_STRING) ? '"' : '\'');
				if (c == rules.escape && i + 1 < len)
				{
					add(i, style::code_escape);
					// Past the escaped character, all of it where it is more than a byte
					i += 2;
					while (i < len && (static_cast<unsigned char>(line_view[i]) & 0xC0) == 0x80) ++i;
					if (i < len) add(i, style::code_string);
					continue;
				}
				if (c == quote)
				{
					dwCookie &= ~(COOKIE_STRING | COOKIE_CHAR | COOKIE_TEMPLATE);
					add(i + 1, style::normal_text);
				}
				++i;
				continue;
			}

			auto token_start = 0;

			if (dwCookie & COOKIE_EXT_COMMENT)
			{
				if (token_at(line_view, i, rules.block_close, token_start))
				{
					dwCookie &= ~COOKIE_EXT_COMMENT;
					add(i + 1, style::normal_text);
				}
				++i;
				continue;
			}

			// Block comment before line comment, or PowerShell's '<#' reads as a '#' comment
			if (token_at(line_view, i, rules.block_open, token_start))
			{
				add(token_start, style::code_comment);
				dwCookie |= COOKIE_EXT_COMMENT;
				++i;
				continue;
			}

			if (token_at(line_view, i, rules.line_comment, token_start))
			{
				add(token_start, style::code_comment);
				dwCookie |= COOKIE_COMMENT;
				break;
			}

			if (rules.hash_preprocessor && first_char)
			{
				if (c == '#')
				{
					// The directive's own word, "#include", is the directive's colour; what follows is code
					auto j = i + 1;
					while (j < len && (line_view[j] == ' ' || line_view[j] == '\t')) ++j;
					auto word_end = j;
					while (word_end < len && is_alnum32(line_view[word_end])) ++word_end;
					directive = line_view.substr(j, word_end - j);
					directive_name_due = directive == "define" || directive == "undef" || directive == "ifdef" ||
					                     directive == "ifndef";
					add(i, style::code_preprocessor);
					dwCookie |= COOKIE_PREPROCESSOR;
					first_char = false;
					raw_directive = directive == "pragma" || directive == "error" || directive == "warning" ||
					                directive == "line" || directive == "region" || directive == "endregion";
					if (!raw_directive) add(word_end, style::normal_text);
					i = word_end;
					continue;
				}
				if (!is_space32(c)) first_char = false;
			}

			if (rules.lang == syntax_lang::typescript && c == '`')
			{
				add(i, style::code_string);
				dwCookie |= COOKIE_TEMPLATE;
				context = {};
				++i;
				continue;
			}

			if (c == '"' || (c == '\'' && !(rules.lang == syntax_lang::rust && i + 2 < len &&
			                                is_word_start(line_view[i + 1]) && line_view[i + 2] != '\'')))
			{
				add(i, style::code_string);
				dwCookie |= c == '"' ? COOKIE_STRING : COOKIE_CHAR;
				context = {};
				++i;
				continue;
			}

			if (raw_directive)
			{
				++i;
				continue;
			}

			// The path of an #include in angle brackets reads as the string it is
			if (c == '<' && (directive == "include" || directive == "include_next" || directive == "import"))
			{
				auto close = i + 1;
				while (close < len && line_view[close] != '>') ++close;
				add(i, style::code_string);
				i = std::min(close + 1, len);
				add(i, style::normal_text);
				continue;
			}

			// A number, or a word
			const auto starts_number = is_digit32(c) || (c == '.' && i + 1 < len && is_digit32(line_view[i + 1]));
			const auto starts_word = is_word_start(c) || (rules.lang == syntax_lang::ps1 && c == '$') ||
			                         (rules.lang == syntax_lang::rust && c == '\'');
			if (starts_number)
			{
				const auto end = number_end(line_view, i, rules.lang == syntax_lang::cpp);
				if (collect)
				{
					add(i, style::code_number);
					add(end, style::normal_text);
				}
				context = {};
				i = end;
				continue;
			}

			if (starts_word)
			{
				auto end = i + 1;
				while (end < len && (is_word_start(line_view[end]) || is_digit32(line_view[end]) ||
				                     (rules.dash_in_identifiers && line_view[end] == '-' && end + 1 < len &&
				                      is_word_start(line_view[end + 1]))))
					++end;
				const auto word = line_view.substr(i, end - i);

				if (collect)
				{
					auto s = style::normal_text;
					if (c == '\'') s = style::code_keyword; // a Rust lifetime
					else if (const auto kind = keyword_kind(rules.lang, word); kind != word_kind::none)
						s = kind == word_kind::control ? style::code_control : style::code_keyword;
					else if (directive_name_due) s = style::code_constant;
					else if (!directive.empty() && word == "defined") s = style::code_keyword;
					else s = classify_word(rules, line_view, i, end, context);
					add(i, s);
					add(end, style::normal_text);
				}

				directive_name_due = false;
				context = {.previous_word = word};
				i = end;
				continue;
			}

			// Space keeps what came before it: "class  name", ":: name"
			if (is_space32(c))
			{
				++i;
				continue;
			}

			// Punctuation, which says what the next word is
			const auto qualifier = context.previous_word;
			context = {};
			if (c == ':' && i + 1 < len && line_view[i + 1] == ':')
			{
				context.after_scope = true;
				context.qualifier = qualifier;
				i += 2;
				continue;
			}
			if (c == '.' || (c == '-' && i + 1 < len && line_view[i + 1] == '>'))
			{
				context.after_member = true;
				i += c == '.' ? 1 : 2;
				continue;
			}
			context.after_bracket = c == '[';
			++i;
		}

		if (!rules.line_continuation || line_view[len - 1] != '\\') dwCookie &= (COOKIE_EXT_COMMENT | COOKIE_TEMPLATE);

		return dwCookie;
	}

	uint32_t highlight_text(uint32_t /*dwCookie*/, const std::string_view line_view, const std::span<text_block> buf,
	                        int& nActualItems)
	{
		nActualItems = 0;

		if (!buf.empty())
		{
			const auto len = static_cast<int>(line_view.size());
			auto block_start = -1;

			for (auto i = 0; i <= len; i++)
			{
				if (i < len && is_alnum32(line_view[i]))
				{
					if (block_start == -1) block_start = i;
				}
				else
				{
					if (block_start >= 0)
					{
						const auto block_len = i - block_start;

						if (is_number(line_view.substr(block_start, block_len)))
						{
							add_block(buf, nActualItems, block_start, style::code_number);
						}
						else
						{
							add_block(buf, nActualItems, block_start, style::normal_text);
						}
					}

					block_start = -1;
				}
			}
		}

		return 0;
	}

	static int find_md_marker(const std::string_view text, const int start, const char ch, const int count)
	{
		const auto len = static_cast<int>(text.size());
		for (int i = start; i <= len - count; i++)
		{
			bool match = true;
			for (int j = 0; j < count; j++)
			{
				if (text[i + j] != ch)
				{
					match = false;
					break;
				}
			}
			if (match) return i;
		}
		return -1;
	}

	static int find_md_char(const std::string_view text, const int start, const char ch)
	{
		const auto len = static_cast<int>(text.size());
		for (int i = start; i < len; i++)
		{
			if (text[i] == ch) return i;
		}
		return -1;
	}

	static void parse_md_inline(const std::string_view text, const int start, const std::span<text_block> buf,
	                            int& nActualItems)
	{
		const auto len = static_cast<int>(text.size());
		int pos = start;

		while (pos < len)
		{
			// Bold: **text** or __text__
			if (pos + 1 < len &&
			    ((text[pos] == L'*' && text[pos + 1] == L'*') || (text[pos] == L'_' && text[pos + 1] == L'_')))
			{
				const auto end = find_md_marker(text, pos + 2, text[pos], 2);
				if (end >= 0)
				{
					add_block(buf, nActualItems, pos, style::md_marker);
					add_block(buf, nActualItems, pos + 2, style::md_bold);
					add_block(buf, nActualItems, end, style::md_marker);
					if (end + 2 < len) add_block(buf, nActualItems, end + 2, style::normal_text);
					pos = end + 2;
					continue;
				}
			}

			// Italic: *text* or _text_
			if (text[pos] == L'*' || text[pos] == L'_')
			{
				const auto end = find_md_marker(text, pos + 1, text[pos], 1);
				if (end >= 0)
				{
					add_block(buf, nActualItems, pos, style::md_marker);
					add_block(buf, nActualItems, pos + 1, style::md_italic);
					add_block(buf, nActualItems, end, style::md_marker);
					if (end + 1 < len) add_block(buf, nActualItems, end + 1, style::normal_text);
					pos = end + 1;
					continue;
				}
			}

			// Link: [text](url)
			if (text[pos] == L'[')
			{
				const auto close_bracket = find_md_char(text, pos + 1, L']');
				if (close_bracket >= 0 && close_bracket + 1 < len && text[close_bracket + 1] == L'(')
				{
					const auto close_paren = find_md_char(text, close_bracket + 2, L')');
					if (close_paren >= 0)
					{
						add_block(buf, nActualItems, pos, style::md_marker);
						add_block(buf, nActualItems, pos + 1, style::md_link_text);
						add_block(buf, nActualItems, close_bracket, style::md_marker);
						add_block(buf, nActualItems, close_bracket + 2, style::md_link_url);
						add_block(buf, nActualItems, close_paren, style::md_marker);
						if (close_paren + 1 < len) add_block(buf, nActualItems, close_paren + 1, style::normal_text);
						pos = close_paren + 1;
						continue;
					}
				}
			}

			pos++;
		}
	}

	uint32_t highlight_markdown(uint32_t /*dwCookie*/, const std::string_view line_view,
	                            const std::span<text_block> buf, int& nActualItems)
	{
		nActualItems = 0;
		if (line_view.empty()) return 0;

		const auto len = static_cast<int>(line_view.size());

		// Heading: # ## ###
		if (line_view[0] == u8'#')
		{
			int level = 0;
			int pos = 0;
			while (pos < len && line_view[pos] == u8'#' && level < 3)
			{
				level++;
				pos++;
			}
			if (pos < len && line_view[pos] == u8' ')
			{
				add_block(buf, nActualItems, 0, style::md_marker);
				const auto heading_style = static_cast<style>(static_cast<int>(style::md_heading1) + level - 1);
				add_block(buf, nActualItems, pos + 1, heading_style);
				return 0;
			}
		}

		// Unordered list: - or *
		if (len >= 2 && (line_view[0] == u8'-' || line_view[0] == u8'*') && line_view[1] == u8' ')
		{
			add_block(buf, nActualItems, 0, style::md_bullet);
			add_block(buf, nActualItems, 2, style::normal_text);
			parse_md_inline(line_view, 2, buf, nActualItems);
			return 0;
		}

		// Ordered list: digits followed by ". "
		if (len >= 3 && line_view[0] >= u8'0' && line_view[0] <= u8'9')
		{
			int p = 0;
			while (p < len && line_view[p] >= u8'0' && line_view[p] <= u8'9') p++;
			if (p < len - 1 && line_view[p] == u8'.' && line_view[p + 1] == u8' ')
			{
				add_block(buf, nActualItems, 0, style::md_bullet);
				add_block(buf, nActualItems, p + 2, style::normal_text);
				parse_md_inline(line_view, p + 2, buf, nActualItems);
				return 0;
			}
		}

		// Normal line with inline formatting
		parse_md_inline(line_view, 0, buf, nActualItems);
		return 0;
	}

	static bool is_ps1_extension(const std::string_view ext)
	{
		static const std::set<std::string_view, ascii_iless> extensions = {"ps1", "psm1", "psd1"};
		return extensions.contains(ext);
	}

	static bool is_python_extension(const std::string_view ext)
	{
		static const std::set<std::string_view, ascii_iless> extensions = {"py", "pyw"};
		return extensions.contains(ext);
	}

	static bool is_rust_extension(const std::string_view ext)
	{
		static const std::set<std::string_view, ascii_iless> extensions = {"rs"};
		return extensions.contains(ext);
	}

	static bool is_csharp_extension(const std::string_view ext)
	{
		static const std::set<std::string_view, ascii_iless> extensions = {"cs"};
		return extensions.contains(ext);
	}

	static bool is_ts_extension(const std::string_view ext)
	{
		static const std::set<std::string_view, ascii_iless> extensions = {"ts", "tsx", "js", "jsx", "mjs", "cjs"};
		return extensions.contains(ext);
	}

	static bool is_cpp_extension(const std::string_view ext)
	{
		static const std::set<std::string_view, ascii_iless> extensions = {"c",   "cpp", "cxx", "cc",  "h", "hh",
		                                                                   "hpp", "hxx", "inl", "ixx", "in"};

		return extensions.contains(ext);
	}

	language language_from_extension(std::string_view ext)
	{
		if (!ext.empty() && ext.starts_with('.')) ext = ext.substr(1);
		if (is_cpp_extension(ext)) return language::cpp;
		if (is_rust_extension(ext)) return language::rust;
		if (is_csharp_extension(ext)) return language::csharp;
		if (is_ts_extension(ext)) return language::typescript;
		if (is_python_extension(ext)) return language::python;
		if (is_ps1_extension(ext)) return language::powershell;
		return language::plain;
	}

	highlight_fn for_language(const language lang)
	{
		// The rules are constexpr statics, so capturing a reference is safe.
		const auto code = [](const syntax_rules& rules)
		{
			return [&rules](const uint32_t cookie, const std::string_view line, const std::span<text_block> buf,
			                int& count)
			{
				return highlight_code(rules, cookie, line, buf, count);
			};
		};

		switch (lang)
		{
		case language::cpp: return code(cpp_rules);
		case language::rust: return code(rust_rules);
		case language::csharp: return code(csharp_rules);
		case language::typescript: return code(ts_rules);
		case language::python: return code(python_rules);
		case language::powershell: return code(ps1_rules);
		case language::markdown: return highlight_markdown;
		case language::plain: break;
		}
		return highlight_text;
	}
}

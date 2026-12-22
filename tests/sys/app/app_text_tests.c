// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: text and the rules of the system's text - UTF-8 and UTF-16 both ways, the charset labels and the code pages they
// name, the code pages converted here, percent-encoding, the user's digit grouping, the embedded resources, what a started
// program needs (finding it, quoting an argument, the environment), and the splitting of a program's output into lines;
// and each result in the caller's arena, with each of the arena's chunks refused.

// setenv is declared only for a program that asks for POSIX, before any system header.
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "app_tests.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
#endif

static dd_string s_(const char* text)
{
	return dd_string_cstr(text);
}

static bool units_are(dd_view_u16 units, const uint16_t* expected, size_t n)
{
	return units.len == n && (n == 0 || memcmp(units.p, expected, n * sizeof(uint16_t)) == 0);
}

// ---- Encodings ---------------------------------------------------------------------------------------------------------

static void encoding_utf16_round_trip(dd_test* t)
{
	// A, e with an acute accent, a CJK ideograph, and a film camera above U+FFFF, which is a surrogate pair.
	static const char text[] = "A\xC3\xA9\xE6\x9D\xB1\xF0\x9F\x8E\xAC";
	static const uint16_t expected[] = {0x41, 0xE9, 0x6771, 0xD83C, 0xDFAC};
	dd_arena arena;
	dd_view_u16 units = {NULL, 0};
	dd_string back = {NULL, 0};
	dd_arena_init_growable(&arena, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_utf8_to_utf16(s_(text), &arena, &units)))
	{
		DD_EXPECT(t, units_are(units, expected, 5));
		DD_EXPECT_OK(t, sys_utf16_to_utf8(units, &arena, &back));
		DD_EXPECT_STR(t, text, back);
	}
	dd_arena_free(&arena);
}

static void encoding_replacement_character(dd_test* t)
{
	static const uint16_t lone[] = {0x61, 0xD800, 0x62, 0xDC00};
	static const uint16_t expected[] = {0x61, 0xFFFD, 0x62};
	dd_arena arena;
	dd_view_u16 units = {NULL, 0};
	dd_string text = {NULL, 0};
	dd_arena_init_growable(&arena, t->alloc, 0);
	// A malformed UTF-8 byte is U+FFFD; so is a lone surrogate, lead or trail.
	DD_EXPECT_OK(t, sys_utf8_to_utf16(s_("a\xFF"
	                                     "b"),
	                                  &arena, &units));
	DD_EXPECT(t, units_are(units, expected, 3));
	DD_EXPECT_OK(t, sys_utf16_to_utf8((dd_view_u16){lone, 4}, &arena, &text));
	DD_EXPECT_STR(t,
	              "a\xEF\xBF\xBD"
	              "b\xEF\xBF\xBD",
	              text);
	dd_arena_free(&arena);
}

static void encoding_charset_labels(dd_test* t)
{
	static const struct
	{
		const char* label;
		uint32_t codepage;
	} cases[] = {
		{"utf-8", 65001},
		{"UTF-8", 65001},
		{"Utf8", 65001},
		{"latin1", 28591},
		{"iso-8859-1", 28591},
		{"shift_jis", 932},
		{"windows-1252", 1252},
		{"utf-16le", 1200},
		{"utf-16be", 1201},
		{"no-such-charset", 0},
		{"", 0},
	};
	// The code page the label names, zero when it names none.
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		DD_EXPECT_EQ_U64(t, cases[i].codepage, sys_charset_to_codepage(s_(cases[i].label)));
	}
}

static void encoding_bytes_kept(dd_test* t)
{
	static const char bytes[] = "caf\xE9 \xFF";
	static const uint32_t codepages[] = {0, 65001};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	// No code page, and UTF-8, keep the bytes unchanged.
	for (size_t i = 0; i < 2; ++i)
	{
		dd_string text = {NULL, 0};
		DD_EXPECT_OK(t, sys_transcode_to_utf8(st_bytes(bytes), codepages[i], &arena, &text));
		DD_EXPECT_STR(t, bytes, text);
	}
	dd_arena_free(&arena);
}

static void encoding_utf16_either_order(dd_test* t)
{
	static const uint8_t little[] = {0x41, 0x00, 0xE9, 0x00};
	static const uint8_t big[] = {0x00, 0x41, 0x00, 0xE9};
	static const uint8_t odd[] = {0x41, 0x00, 0x42};
	dd_arena arena;
	dd_string text = {NULL, 0};
	dd_arena_init_growable(&arena, t->alloc, 0);
	// UTF-16 decodes in either byte order; an odd last byte is left out, and only the whole unit is read.
	DD_EXPECT_OK(t, sys_transcode_to_utf8(dd_view_u8_make(little, sizeof little), 1200, &arena, &text));
	DD_EXPECT_STR(t, "A\xC3\xA9", text);
	DD_EXPECT_OK(t, sys_transcode_to_utf8(dd_view_u8_make(big, sizeof big), 1201, &arena, &text));
	DD_EXPECT_STR(t, "A\xC3\xA9", text);
	DD_EXPECT_OK(t, sys_transcode_to_utf8(dd_view_u8_make(odd, sizeof odd), 1200, &arena, &text));
	DD_EXPECT_STR(t, "A", text);
	dd_arena_free(&arena);
}

static void encoding_latin1_here(dd_test* t)
{
	dd_arena arena;
	dd_string text = {NULL, 0};
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT_OK(t, sys_transcode_to_utf8(st_bytes("caf\xE9"), 28591, &arena, &text));
	DD_EXPECT_STR(t, "caf\xC3\xA9", text);
	dd_arena_free(&arena);
}

// Windows converts a code page with the system; elsewhere there is no converter for it, and the bytes are left as they are.
static void encoding_system_code_page(dd_test* t)
{
	const bool windows = sys_environment_facts_now().family == SYS_FAMILY_WINDOWS;
	dd_arena arena;
	dd_string text = {NULL, 0};
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT_OK(t, sys_transcode_to_utf8(st_bytes("caf\xE9"), 1252, &arena, &text));
	DD_EXPECT_STR(t, windows ? "caf\xC3\xA9" : "caf\xE9", text);
	dd_arena_free(&arena);
}

static void encoding_url_encode(dd_test* t)
{
	dd_arena arena;
	dd_string encoded = {NULL, 0};
	dd_arena_init_growable(&arena, t->alloc, 0);
	// A space and a slash are encoded, a tilde is not; unreserved characters are unchanged; UTF-8 is encoded byte by
	// byte, in uppercase hex; an empty part encodes to nothing.
	DD_EXPECT_OK(t, sys_url_encode(s_("a b/c~"), &arena, &encoded));
	DD_EXPECT_STR(t, "a%20b%2Fc~", encoded);
	DD_EXPECT_OK(t, sys_url_encode(s_("AZaz09-._~"), &arena, &encoded));
	DD_EXPECT_STR(t, "AZaz09-._~", encoded);
	DD_EXPECT_OK(t, sys_url_encode(s_("\xC3\xA9 100%"), &arena, &encoded));
	DD_EXPECT_STR(t, "%C3%A9%20100%25", encoded);
	DD_EXPECT_OK(t, sys_url_encode(s_(""), &arena, &encoded));
	DD_EXPECT_STR(t, "", encoded);
	dd_arena_free(&arena);
}

static void encoding_normalize_nfc(dd_test* t)
{
	dd_arena arena;
	dd_string composed = {NULL, 0};
	dd_string precomposed = {NULL, 0};
	dd_arena_init_growable(&arena, t->alloc, 0);
	// A Hangul syllable written as its conjoining jamo (U+1100 U+1161, and with a trailing U+11A8) composes into the one
	// syllable (U+AC00, U+AC01) on every system; the precomposed text stays as it is, and so does ASCII.
	DD_EXPECT_OK(t, sys_normalize_nfc(s_("\xE1\x84\x80\xE1\x85\xA1"), &arena, &composed));
	DD_EXPECT_OK(t, sys_normalize_nfc(s_("\xEA\xB0\x80"), &arena, &precomposed));
	DD_EXPECT_STR(t, "\xEA\xB0\x80", composed);
	DD_EXPECT_STR(t, "\xEA\xB0\x80", precomposed);
	DD_EXPECT_OK(t, sys_normalize_nfc(s_("\xE1\x84\x80\xE1\x85\xA1\xE1\x86\xA8 tag"), &arena, &composed));
	DD_EXPECT_STR(t, "\xEA\xB0\x81 tag", composed);
	DD_EXPECT_OK(t, sys_normalize_nfc(s_("plain ascii"), &arena, &composed));
	DD_EXPECT_STR(t, "plain ascii", composed);
	DD_EXPECT_OK(t, sys_normalize_nfc(s_(""), &arena, &composed));
	DD_EXPECT_STR(t, "", composed);
	dd_arena_free(&arena);
}

// ---- Locale ------------------------------------------------------------------------------------------------------------

static void locale_group_digits(dd_test* t)
{
	static const struct
	{
		const char* decimal;
		const char* thousands;
		const char* grouping;
		const char* number;
		const char* expected;
	} cases[] = {
		{".", ",", "3;0", "1234567.25", "1,234,567.25"},
		{".", ",", "3;0", "-1234567", "-1,234,567"},
		{".", ",", "3;0", "+1234", "+1,234"},
		{".", ",", "3;0", "123", "123"},
		{".", ",", "3;0", "1000", "1,000"},
		{".", ",", "3", "1234567", "1234,567"},
		{".", ",", "3;2", "1234567", "12,34,567"},
		{".", ",", "3;0", "12345678", "12,345,678"},
		{".", ",", "0", "1234567", "1234567"},
		{".", "", "3;0", "1234567", "1234567"},
		{",", ".", "3;0", "1234.5", "1.234,5"},
	};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		sys_locale_numbers format;
		dd_string out = {NULL, 0};
		format.decimal = s_(cases[i].decimal);
		format.thousands = s_(cases[i].thousands);
		format.grouping = s_(cases[i].grouping);
		DD_EXPECT_OK(t, sys_locale_group_digits(s_(cases[i].number), &format, &arena, &out));
		DD_EXPECT_STR(t, cases[i].expected, out);
	}
	dd_arena_free(&arena);
}

static bool is_letter(uint8_t c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static void locale_name(dd_test* t)
{
	uint8_t storage[32];
	dd_string name = {NULL, 0};
	bool language;
	if (!DD_EXPECT_OK(t, sys_locale_name(dd_slice_u8_make(storage, sizeof storage), &name)))
	{
		return;
	}
	// A language, optionally with a country, or nothing.
	language = name.len >= 2 && is_letter(name.p[0]) && is_letter(name.p[1]);
	DD_EXPECT(t, name.len == 0 || (name.len == 2 && language) ||
	                 (name.len == 5 && language && name.p[2] == '_' && is_letter(name.p[3]) && is_letter(name.p[4])));
}

static void locale_decimal_separator(dd_test* t)
{
	dd_arena arena;
	sys_locale_numbers format;
	memset(&format, 0, sizeof format);
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT_OK(t, sys_locale_number_format(&arena, &format));
	DD_EXPECT(t, format.decimal.len != 0);
	dd_arena_free(&arena);
}

// ---- Resources ---------------------------------------------------------------------------------------------------------

static void resources_limit(dd_test* t)
{
	static const uint8_t alpha_bytes[] = {1, 2, 3};
	static const char beta_text[] = "hello";
	static const uint8_t one = 7;
	// The registry keeps the views, so the names live as long as the process.
	static char names[SYS_RESOURCES_MAX + 1][16];
	static sys_resource fill[SYS_RESOURCES_MAX + 1];
	sys_resource items[2];
	dd_view_u8 bytes;
	items[0].name = s_("sample.alpha");
	items[0].bytes = dd_view_u8_make(alpha_bytes, sizeof alpha_bytes);
	items[1].name = s_("sample.beta");
	items[1].bytes = dd_view_u8_make((const uint8_t*)beta_text, sizeof beta_text - 1);
	DD_EXPECT_OK(t, sys_resources_register((sys_resource_list){items, 2}));
	// A resource's bytes and text are read by name; an unknown name is empty.
	bytes = sys_resource_bytes(s_("sample.alpha"));
	DD_EXPECT_BYTES(t, dd_view_u8_make(alpha_bytes, sizeof alpha_bytes), bytes);
	DD_EXPECT_STR(t, "hello", sys_resource_text(s_("sample.beta")));
	DD_EXPECT(t, sys_resource_bytes(s_("sample.absent")).len == 0 && sys_resource_text(s_("sample.absent")).len == 0);
	for (size_t i = 0; i <= SYS_RESOURCES_MAX; ++i)
	{
		const int n = snprintf(names[i], sizeof names[i], "fill.%u", (unsigned int)i);
		fill[i].name = dd_string_make((const uint8_t*)names[i], n > 0 ? (size_t)n : 0);
		fill[i].bytes = dd_view_u8_make(&one, 1);
	}
	// A registry that cannot hold them all refuses the call; those before the limit stay registered, the first one past
	// it is not, and the ones registered earlier are still there.
	DD_EXPECT_STATUS(t, DD_LIMIT, sys_resources_register((sys_resource_list){fill, SYS_RESOURCES_MAX + 1}));
	DD_EXPECT_EQ_U64(t, 1, sys_resource_bytes(s_("fill.253")).len);
	DD_EXPECT_EQ_U64(t, 0, sys_resource_bytes(s_("fill.254")).len);
	DD_EXPECT_EQ_U64(t, sizeof alpha_bytes, sys_resource_bytes(s_("sample.alpha")).len);
}

// ---- Programs ----------------------------------------------------------------------------------------------------------

static void program_find_executable(dd_test* t)
{
	uint8_t storage[4096];
	uint8_t own_storage[4096];
	st_path p;
	dd_string path = {NULL, 0};
	dd_string own = {NULL, 0};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	// A name no folder of the search path holds, and a path to nothing, are not found.
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_find_executable(s_("no-such-program-libdesktop-sys-app"), &arena,
	                                     dd_slice_u8_make(storage, sizeof storage), &path));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_find_executable(st_path_in(t, &p, "no-such-program.exe"), &arena,
	                                     dd_slice_u8_make(storage, sizeof storage), &path));
	// A path that exists - the test program's own - is found, as the path it was given.
	if (DD_EXPECT_OK(t, sys_executable_path(dd_slice_u8_make(own_storage, sizeof own_storage), &own, NULL)))
	{
		DD_EXPECT_OK(t, sys_find_executable(own, &arena, dd_slice_u8_make(storage, sizeof storage), &path));
		DD_EXPECT(t, dd_string_eq(own, path));
	}
	dd_arena_free(&arena);
}

static bool set_search_path(dd_arena* arena, dd_string value)
{
	dd_string terminated = {NULL, 0};
	uint8_t* p = (uint8_t*)dd_arena_alloc_uninit(arena, value.len + 1, 1);
	if (p == NULL)
	{
		return false;
	}
	memcpy(p, value.p, value.len);
	p[value.len] = 0;
	terminated = dd_string_make(p, value.len + 1);
#ifdef _WIN32
	{
		dd_view_u16 wide = {NULL, 0};
		return sys_utf8_to_utf16(terminated, arena, &wide) == DD_OK &&
		       SetEnvironmentVariableW(L"PATH", (const wchar_t*)wide.p) != 0;
	}
#else
	(void)terminated;
	return setenv("PATH", (const char*)p, 1) == 0;
#endif
}

// A search path longer than any fixed buffer still finds a program in its last folder.
static void program_find_on_a_long_path(dd_test* t)
{
	uint8_t own_storage[4096];
	uint8_t storage[4096];
#ifdef _WIN32
	const uint8_t separator = ';';
#else
	const uint8_t separator = ':';
#endif
	dd_string own = {NULL, 0};
	dd_string saved = {NULL, 0};
	dd_string found = {NULL, 0};
	dd_arena arena;
	size_t needed = 0;
	size_t cut;
	if (!DD_EXPECT_OK(t, sys_executable_path(dd_slice_u8_make(own_storage, sizeof own_storage), &own, NULL)))
	{
		return;
	}
	cut = own.len;
	while (cut > 0 && own.p[cut - 1] != '/' && own.p[cut - 1] != '\\')
	{
		--cut;
	}
	dd_arena_init_growable(&arena, t->alloc, 0);
	(void)sys_env_get(s_("PATH"), dd_slice_u8_make(NULL, 0), &saved, &needed, NULL);
	if (needed > 0)
	{
		const dd_slice_u8 keep = dd_arena_bytes(&arena, needed);
		DD_EXPECT(t, keep.p != NULL && sys_env_get(s_("PATH"), keep, &saved, NULL, NULL) == DD_OK);
	}
	{
		// Folders that do not exist, 6000 bytes of them, then the test program's own.
		const size_t filler = 6000;
		uint8_t* long_path = (uint8_t*)dd_arena_alloc_uninit(&arena, filler + cut, 1);
		if (DD_EXPECT(t, long_path != NULL))
		{
			for (size_t i = 0; i < filler; ++i)
			{
				long_path[i] = i % 100 == 99 ? separator : (uint8_t)('a' + i % 26);
			}
			long_path[filler - 1] = separator;
			memcpy(long_path + filler, own.p, cut - 1);
			if (DD_EXPECT(t, set_search_path(&arena, dd_string_make(long_path, filler + cut - 1))))
			{
				DD_EXPECT_OK(t, sys_find_executable(dd_string_make(own.p + cut, own.len - cut), &arena,
				                                    dd_slice_u8_make(storage, sizeof storage), &found));
				DD_EXPECT(t, dd_string_eq(own, found));
			}
		}
	}
	DD_EXPECT(t, set_search_path(&arena, saved));
	dd_arena_free(&arena);
}

static void program_quote_argument(dd_test* t)
{
	static const struct
	{
		const char* argument;
		const char* quoted;
	} cases[] = {
		{"plain", "plain"},           {"", "\"\""},
		{"a b", "\"a b\""},           {"a\"b", "\"a\\\"b\""},
		{"a\\\"b", "\"a\\\\\\\"b\""}, {"C:\\dir\\", "C:\\dir\\"},
		{"a b\\", "\"a b\\\\\""},     {"tab\there", "\"tab\there\""},
	};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	// Each argument as the command line reads it back.
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		dd_string quoted = {NULL, 0};
		DD_EXPECT_OK(t, sys_quote_command_arg(s_(cases[i].argument), &arena, &quoted));
		DD_EXPECT_STR(t, cases[i].quoted, quoted);
	}
	dd_arena_free(&arena);
}

static void program_split_arguments(dd_test* t)
{
	static const char* const arguments[] = {"plain", "", "a b", "a\"b", "a\\\"b", "C:\\dir\\", "a b\\", "tab\there"};
	static const struct
	{
		const char* tail;
		size_t count;
		const char* args[3];
	} cases[] = {
		{"  a\t b  ", 2, {"a", "b"}},
		{"\"a \"\"b\" c", 2, {"a \"b", "c"}},
		{"a\\\\\\\"b \"c\\\\\" d\\e", 3, {"a\\\"b", "c\\", "d\\e"}},
		{"x\"y z\"w", 1, {"xy zw"}},
	};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	// What the quoting writes, the split reads back, an argument at a time.
	for (size_t i = 0; i < sizeof arguments / sizeof arguments[0]; ++i)
	{
		dd_string quoted = {NULL, 0};
		dd_view_string args = {NULL, 0};
		if (DD_EXPECT_OK(t, sys_quote_command_arg(s_(arguments[i]), &arena, &quoted)) &&
		    DD_EXPECT_OK(t, sys_split_command_args(quoted, &arena, &args)) && DD_EXPECT_EQ_U64(t, 1, args.len))
		{
			DD_EXPECT_STR(t, arguments[i], args.p[0]);
		}
	}
	// A tail as a user writes it: separators, doubled quotes, backslashes before a quote and elsewhere.
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		dd_view_string args = {NULL, 0};
		if (DD_EXPECT_OK(t, sys_split_command_args(s_(cases[i].tail), &arena, &args)) &&
		    DD_EXPECT_EQ_U64(t, cases[i].count, args.len))
		{
			for (size_t k = 0; k < args.len; ++k)
			{
				DD_EXPECT_STR(t, cases[i].args[k], args.p[k]);
			}
		}
	}
	dd_view_string none = {NULL, 1};
	DD_EXPECT_OK(t, sys_split_command_args(s_(" \t "), &arena, &none));
	DD_EXPECT_EQ_U64(t, 0, none.len);
	dd_arena_free(&arena);
}

static void program_shell_metacharacters(dd_test* t)
{
	static const char metacharacters[] = ";&|<>()$`\\\"'\n\r";
	// A shell reads each of these characters; plain text, and nothing, have none.
	for (size_t i = 0; i + 1 < sizeof metacharacters; ++i)
	{
		DD_EXPECT(t, sys_has_shell_metacharacter(dd_string_make((const uint8_t*)&metacharacters[i], 1)));
	}
	DD_EXPECT(t, !sys_has_shell_metacharacter(s_("plain-text_123.txt C:/Program Files")));
	DD_EXPECT(t, !sys_has_shell_metacharacter(s_("")));
}

static bool starts_with(dd_string text, const char* prefix)
{
	const size_t n = strlen(prefix);
	return text.len >= n && memcmp(text.p, prefix, n) == 0;
}

static void program_environment_replaces(dd_test* t)
{
	dd_string overrides[1];
	dd_arena arena;
	dd_view_string before = {NULL, 0};
	dd_view_string after = {NULL, 0};
	size_t replaced = 0;
	size_t path_entries = 0;
	overrides[0] = s_("PATH=libdesktop-sys-app-replaced");
	dd_arena_init_growable(&arena, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_environment_with((dd_view_string){NULL, 0}, &arena, &before)) &&
	    DD_EXPECT_OK(t, sys_environment_with((dd_view_string){overrides, 1}, &arena, &after)))
	{
		// An override of a variable that exists replaces it: it is there once, and no other entry of that name is.
		DD_EXPECT_EQ_U64(t, before.len, after.len);
		for (size_t i = 0; i < after.len; ++i)
		{
			replaced += dd_string_eq(after.p[i], overrides[0]) ? 1 : 0;
			path_entries += starts_with(after.p[i], "PATH=") || starts_with(after.p[i], "Path=") ? 1 : 0;
		}
		DD_EXPECT_EQ_U64(t, 1, replaced);
		DD_EXPECT_EQ_U64(t, 1, path_entries);
	}
	dd_arena_free(&arena);
}

static void program_environment_adds(dd_test* t)
{
	dd_string overrides[1];
	dd_arena arena;
	dd_view_string before = {NULL, 0};
	dd_view_string after = {NULL, 0};
	overrides[0] = s_("LIBDESKTOP_SYS_APP_TEST_NEW=value");
	dd_arena_init_growable(&arena, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_environment_with((dd_view_string){NULL, 0}, &arena, &before)) &&
	    DD_EXPECT_OK(t, sys_environment_with((dd_view_string){overrides, 1}, &arena, &after)))
	{
		// A variable the environment does not hold is added at the end, as NAME=VALUE.
		DD_EXPECT_EQ_U64(t, before.len + 1, after.len);
		DD_EXPECT(t, after.len != 0 && dd_string_eq(after.p[after.len - 1], overrides[0]));
	}
	dd_arena_free(&arena);
}

// The entries of an environment that name the variable name, and whether the last of them is entry.
static size_t entries_named(dd_view_string environment, const char* name, dd_string entry, bool* last_is_entry)
{
	size_t found = 0;
	*last_is_entry = false;
	for (size_t i = 0; i < environment.len; ++i)
	{
		const dd_string text = environment.p[i];
		const size_t n = strlen(name);
		if (text.len > n && text.p[n] == '=' && memcmp(text.p, name, n) == 0)
		{
			++found;
			*last_is_entry = dd_string_eq(text, entry);
		}
	}
	return found;
}

static void program_environment_last_override_wins(dd_test* t)
{
	dd_string overrides[4];
	dd_arena arena;
	dd_view_string before = {NULL, 0};
	dd_view_string after = {NULL, 0};
	bool last = false;
	overrides[0] = s_("LIBDESKTOP_SYS_APP_TEST_TWICE=first");
	overrides[1] = s_("PATH=libdesktop-sys-app-first");
	overrides[2] = s_("LIBDESKTOP_SYS_APP_TEST_TWICE=second");
	overrides[3] = s_("PATH=libdesktop-sys-app-second");
	dd_arena_init_growable(&arena, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_environment_with((dd_view_string){NULL, 0}, &arena, &before)) &&
	    DD_EXPECT_OK(t, sys_environment_with((dd_view_string){overrides, 4}, &arena, &after)))
	{
		// Two overrides of one name leave it there once, as the last says, whether the environment held it or not.
		DD_EXPECT_EQ_U64(t, before.len + 1, after.len);
		DD_EXPECT_EQ_U64(t, 1, entries_named(after, "LIBDESKTOP_SYS_APP_TEST_TWICE", overrides[2], &last));
		DD_EXPECT(t, last);
		DD_EXPECT_EQ_U64(t, 1, entries_named(after, "PATH", overrides[3], &last));
		DD_EXPECT(t, last);
	}
	dd_arena_free(&arena);
}

static void program_environment_refuses_malformed(dd_test* t)
{
	dd_string no_equals[1];
	dd_string no_name[2];
	dd_arena arena;
	dd_arena tight;
	uint8_t tiny[64];
	dd_view_string environment = {NULL, 0};
	no_equals[0] = s_("LIBDESKTOP_SYS_APP_TEST_BARE");
	no_name[0] = s_("LIBDESKTOP_SYS_APP_TEST_FINE=1");
	no_name[1] = s_("=value");
	dd_arena_init_growable(&arena, t->alloc, 0);
	// An override that names no variable is refused, and nothing is answered.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_environment_with((dd_view_string){no_equals, 1}, &arena, &environment));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_environment_with((dd_view_string){no_name, 2}, &arena, &environment));
	DD_EXPECT(t, environment.p == NULL && environment.len == 0);
	// A call the arena refuses gives back what it took, so the arena serves the next call.
	dd_arena_init(&tight, dd_slice_u8_make(tiny, sizeof tiny));
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, sys_environment_with((dd_view_string){NULL, 0}, &tight, &environment));
	DD_EXPECT(t, tight.used == 0 && !tight.failed && environment.p == NULL);
	dd_arena_free(&arena);
}

// ---- Lines -------------------------------------------------------------------------------------------------------------

// The lines a splitter emitted, joined with '|' so a case compares them as one text.
typedef struct line_list
{
	uint8_t text[128];
	size_t len;
	size_t count;
} line_list;

static void collect_line(void* ctx, dd_view_u8 line)
{
	line_list* lines = (line_list*)ctx;
	const size_t need = (lines->count != 0 ? (size_t)1 : (size_t)0) + line.len;
	if (lines->len + need <= sizeof lines->text)
	{
		if (lines->count != 0)
		{
			lines->text[lines->len++] = '|';
		}
		if (line.len != 0)
		{
			memcpy(lines->text + lines->len, line.p, line.len);
		}
		lines->len += line.len;
	}
	lines->count += 1;
}

static void feed(sys_line_splitter* splitter, const char* text, line_list* lines)
{
	sys_line_feed(splitter, st_bytes(text), collect_line, lines);
}

static dd_string lines_text(const line_list* lines)
{
	return dd_string_make(lines->text, lines->len);
}

static void lines_split_across_chunks(dd_test* t)
{
	uint8_t storage[16];
	sys_line_splitter splitter;
	line_list lines;
	memset(&lines, 0, sizeof lines);
	sys_line_splitter_init(&splitter, dd_slice_u8_make(storage, sizeof storage));
	feed(&splitter, "on", &lines);
	feed(&splitter, "e\ntwo\r", &lines);
	feed(&splitter, "\n\nthree", &lines);
	sys_line_flush(&splitter, collect_line, &lines);
	// A line ends at a line feed, its carriage return is dropped, and the last line is flushed; none was too long.
	DD_EXPECT_EQ_U64(t, 4, lines.count);
	DD_EXPECT_STR(t, "one|two||three", lines_text(&lines));
	DD_EXPECT_EQ_U64(t, 0, splitter.discarded);
}

static void lines_discard_long(dd_test* t)
{
	uint8_t storage[4];
	sys_line_splitter splitter;
	line_list lines;
	memset(&lines, 0, sizeof lines);
	sys_line_splitter_init(&splitter, dd_slice_u8_make(storage, sizeof storage));
	feed(&splitter, "toolong\nok\n", &lines);
	// A line longer than the storage is discarded whole, and counted.
	DD_EXPECT_EQ_U64(t, 1, lines.count);
	DD_EXPECT_STR(t, "ok", lines_text(&lines));
	DD_EXPECT_EQ_U64(t, 1, splitter.discarded);
}

static void lines_storage_length_before_cr(dd_test* t)
{
	uint8_t storage[4];
	sys_line_splitter splitter;
	line_list lines;
	memset(&lines, 0, sizeof lines);
	sys_line_splitter_init(&splitter, dd_slice_u8_make(storage, sizeof storage));
	feed(&splitter, "abcd\r\nef\n", &lines);
	// A line exactly as long as the storage is kept: its carriage return is not part of it.
	DD_EXPECT_EQ_U64(t, 2, lines.count);
	DD_EXPECT_STR(t, "abcd|ef", lines_text(&lines));
	DD_EXPECT_EQ_U64(t, 0, splitter.discarded);
}

static void lines_flush_last(dd_test* t)
{
	uint8_t storage[16];
	sys_line_splitter splitter;
	line_list lines;
	memset(&lines, 0, sizeof lines);
	sys_line_splitter_init(&splitter, dd_slice_u8_make(storage, sizeof storage));
	feed(&splitter, "tail\r", &lines);
	// A line with no line end is not emitted while it is read; flush emits it, without its carriage return, and a second
	// flush emits nothing.
	DD_EXPECT_EQ_U64(t, 0, lines.count);
	sys_line_flush(&splitter, collect_line, &lines);
	DD_EXPECT_EQ_U64(t, 1, lines.count);
	DD_EXPECT_STR(t, "tail", lines_text(&lines));
	sys_line_flush(&splitter, collect_line, &lines);
	DD_EXPECT_EQ_U64(t, 1, lines.count);
}

// ---- The caller's arena, refused -------------------------------------------------------------------------------------

// Every call that copies its result into the caller's arena, in an arena of small chunks from alloc, so each piece is
// a chunk that can be refused.
static dd_status text_arena_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	static const uint8_t utf16[] = {0x41, 0x00, 0xE9, 0x00};
	dd_string overrides[1];
	dd_arena arena;
	dd_view_u16 units = {NULL, 0};
	dd_string text = {NULL, 0};
	dd_view_string environment = {NULL, 0};
	sys_locale_numbers format;
	dd_status status;
	(void)ctx;
	overrides[0] = s_("LIBDESKTOP_SYS_APP_TEST_REFUSED=value");
	format.decimal = s_(".");
	format.thousands = s_(",");
	format.grouping = s_("3;0");
	dd_arena_init_growable(&arena, alloc, 64);
	status = sys_utf8_to_utf16(s_("A\xC3\xA9\xF0\x9F\x8E\xAC"), &arena, &units);
	if (status == DD_OK)
	{
		status = sys_utf16_to_utf8(units, &arena, &text);
	}
	if (status == DD_OK)
	{
		status = sys_transcode_to_utf8(dd_view_u8_make(utf16, sizeof utf16), 1200, &arena, &text);
	}
	if (status == DD_OK)
	{
		status = sys_transcode_to_utf8(st_bytes("caf\xE9"), 28591, &arena, &text);
	}
	if (status == DD_OK)
	{
		status = sys_url_encode(s_("a b/c~ \xC3\xA9"), &arena, &text);
	}
	if (status == DD_OK)
	{
		status = sys_quote_command_arg(s_("a b\\\"c"), &arena, &text);
	}
	if (status == DD_OK)
	{
		status = sys_locale_group_digits(s_("1234567.25"), &format, &arena, &text);
	}
	if (status == DD_OK)
	{
		status = sys_locale_number_format(&arena, &format);
	}
	if (status == DD_OK)
	{
		status = sys_environment_with((dd_view_string){overrides, 1}, &arena, &environment);
		if (status == DD_OK)
		{
			DD_EXPECT(t, environment.len != 0 && dd_string_eq(environment.p[environment.len - 1], overrides[0]));
		}
	}
	dd_arena_free(&arena);
	return status;
}

static void text_arena_refused(dd_test* t)
{
	dd_test_refuse_each(t, text_arena_once, NULL);
}

static const dd_test_case text_cases[] = {
	{"utf16_round_trip", encoding_utf16_round_trip},
	{"replacement_character", encoding_replacement_character},
	{"charset_labels", encoding_charset_labels},
	{"bytes_kept", encoding_bytes_kept},
	{"utf16_either_order", encoding_utf16_either_order},
	{"latin1_here", encoding_latin1_here},
	{"system_code_page", encoding_system_code_page},
	{"url_encode", encoding_url_encode},
	{"normalize_nfc", encoding_normalize_nfc},
	{"group_digits", locale_group_digits},
	{"locale_name", locale_name},
	{"decimal_separator", locale_decimal_separator},
	{"resources_limit", resources_limit},
	{"find_executable", program_find_executable},
	{"find_on_a_long_path", program_find_on_a_long_path},
	{"quote_argument", program_quote_argument},
	{"split_arguments", program_split_arguments},
	{"shell_metacharacters", program_shell_metacharacters},
	{"environment_replaces", program_environment_replaces},
	{"environment_adds", program_environment_adds},
	{"environment_last_override_wins", program_environment_last_override_wins},
	{"environment_refuses_malformed", program_environment_refuses_malformed},
	{"lines_split_across_chunks", lines_split_across_chunks},
	{"lines_discard_long", lines_discard_long},
	{"lines_storage_length_before_cr", lines_storage_length_before_cr},
	{"lines_flush_last", lines_flush_last},
	{"arena_refused", text_arena_refused},
};

const dd_test_suite app_text_suite = {"text", text_cases, sizeof text_cases / sizeof text_cases[0]};

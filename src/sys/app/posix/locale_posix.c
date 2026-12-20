// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the user's locale as POSIX keeps it (locale.h): the language and country from the environment, and the number
// format from a locale object made from the same environment, current for the calling thread only while its numbers are
// copied out, and freed at once. The process's locale is never changed, so no other thread's formatting moves.

#include "app_posix.h"
#include "libdesktop/sys/locale.h"

#include <limits.h>
#include <locale.h>
#include <stdlib.h>

// The locale the environment names for the user's numbers, in C's own order: LC_ALL, then LC_NUMERIC, then LANG. NULL where
// none is set to anything.
static const char* environment_locale(void)
{
	static const char* const names[] = {"LC_ALL", "LC_NUMERIC", "LANG"};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		const char* value = getenv(names[i]);
		if (value != NULL && value[0] != 0)
		{
			return value;
		}
	}
	return NULL;
}

static bool is_letter(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// Writes the tag for a locale such as "en_US.UTF-8@euro" as "en_US": the language is the two or three letters before any
// '_', '.' or '@', and the country the two letters after '_'. "C" and "POSIX" name no language, so they have no tag.
static dd_status locale_tag(const char* value, dd_slice_u8 storage, dd_string* name)
{
	size_t language = 0;
	while (is_letter(value[language]))
	{
		++language;
	}
	const char after = value[language];
	const bool language_ends = after == 0 || after == '_' || after == '.' || after == '@';
	if (language < 2 || language > 3 || !language_ends)
	{
		*name = (dd_string){NULL, 0};
		return DD_OK;
	}

	ld_string_buf tag = ld_string_buf_make(storage);
	ld_string_buf_add(&tag, ld_string_make((const uint8_t*)value, language));
	if (after == '_' && is_letter(value[language + 1]) && is_letter(value[language + 2]))
	{
		const char end = value[language + 3];
		if (end == 0 || end == '.' || end == '@')
		{
			uint8_t country[2];
			for (size_t i = 0; i < 2; ++i)
			{
				const char c = value[language + 1 + i];
				country[i] = (uint8_t)(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
			}
			ld_string_buf_add(&tag, dd_string_cstr("_"));
			ld_string_buf_add(&tag, ld_string_make(country, 2));
		}
	}
	if (tag.truncated)
	{
		return DD_TOO_SMALL;
	}
	*name = ld_string_buf_text(&tag);
	return DD_OK;
}

// A copy of a C string in arena; empty where the string is null.
static dd_status copy_text(dd_arena* arena, const char* text, dd_string* out)
{
	const size_t len = text != NULL ? strlen(text) : 0;
	uint8_t* copy = dd_arena_alloc_uninit(arena, len != 0 ? len : 1, 1);
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (len != 0)
	{
		memcpy(copy, text, len);
	}
	*out = (dd_string){copy, len};
	return DD_OK;
}

// The C library's grouping as sys writes it: each size from the right, ';' between them, and a 0 last when the last size
// repeats. A grouping that ends with CHAR_MAX groups no more, and an empty one groups nothing, which is "0".
static dd_status grouping_text(const char* grouping, dd_arena* arena, dd_string* out)
{
	uint8_t text[32];
	size_t n = 0;
	size_t i = 0;
	for (; grouping[i] != 0 && grouping[i] != CHAR_MAX && n + 8 < sizeof text; ++i)
	{
		if (i != 0)
		{
			text[n++] = ';';
		}
		uint8_t digits[4];
		size_t count = 0;
		uint32_t size = (uint8_t)grouping[i];
		do
		{
			digits[count++] = (uint8_t)('0' + size % 10);
			size /= 10;
		} while (size != 0);
		while (count != 0)
		{
			text[n++] = digits[--count];
		}
	}

	if (n == 0)
	{
		text[n++] = '0';
	}
	else if (grouping[i] == 0)
	{
		text[n++] = ';';
		text[n++] = '0';
	}
	uint8_t* copy = dd_arena_alloc_uninit(arena, n, 1);
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	memcpy(copy, text, n);
	*out = (dd_string){copy, n};
	return DD_OK;
}

dd_status sys_locale_platform_name(dd_slice_u8 storage, dd_string* name)
{
	const char* value = environment_locale();
	if (value == NULL)
	{
		*name = (dd_string){NULL, 0};
		return DD_OK;
	}
	return locale_tag(value, storage, name);
}

dd_status sys_locale_platform_numbers(dd_arena* arena, sys_locale_numbers* format)
{
	// The object reads the environment and nothing else: a locale the environment names but the system lacks falls back to
	// C, which always exists. It is current for this thread alone while its numbers are copied out, and then freed.
	locale_t numeric = newlocale(LC_NUMERIC_MASK, "", (locale_t)0);
	if (numeric == (locale_t)0)
	{
		numeric = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
	}
	if (numeric == (locale_t)0)
	{
		return DD_UNSUPPORTED;
	}

	const locale_t previous = uselocale(numeric);
	const struct lconv* conv = localeconv();
	dd_status status = copy_text(arena, conv->decimal_point, &format->decimal);
	if (status == DD_OK)
	{
		status = copy_text(arena, conv->thousands_sep, &format->thousands);
	}
	if (status == DD_OK)
	{
		status = grouping_text(conv->grouping, arena, &format->grouping);
	}
	(void)uselocale(previous);
	freelocale(numeric);

	if (status == DD_OK && format->decimal.len == 0)
	{
		format->decimal = dd_string_cstr(".");
	}
	return status;
}

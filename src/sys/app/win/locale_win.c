// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the user's locale as Windows keeps it (locale.h): the language and country, and the number format the user chose,
// read with GetLocaleInfoEx for the user's own locale.

#include "app_win.h"
#include "libdesktop/sys/locale.h"

// One of the user's locale strings, copied into arena as UTF-8. Empty where the system has none.
static dd_status locale_string(LCTYPE type, dd_arena* arena, dd_string* out)
{
	wchar_t wide[128];
	const int n = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, type, wide, (int)(sizeof wide / sizeof wide[0]));
	if (n <= 0)
	{
		*out = (dd_string){NULL, 0};
		return DD_OK;
	}
	uint8_t text[512];
	dd_string utf8 = {NULL, 0};
	if (app_win_text(wide, (size_t)n - 1, (dd_slice_u8){text, sizeof text}, &utf8) != DD_OK)
	{
		return DD_TOO_SMALL;
	}
	uint8_t* copy = dd_arena_alloc_uninit(arena, utf8.len != 0 ? utf8.len : 1, 1);
	if (copy == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (utf8.len != 0)
	{
		memcpy(copy, utf8.p, utf8.len);
	}
	*out = (dd_string){copy, utf8.len};
	return DD_OK;
}

dd_status sys_locale_platform_name(dd_slice_u8 storage, dd_string* name)
{
	wchar_t language[16];
	wchar_t country[16];
	const int lang_n = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SISO639LANGNAME, language, 16);
	if (lang_n <= 1)
	{
		*name = (dd_string){NULL, 0};
		return DD_OK;
	}
	const int country_n = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SISO3166CTRYNAME, country, 16);

	// The tag is the language, then an underscore and the country where the system has one.
	wchar_t tag[40];
	size_t units = (size_t)lang_n - 1;
	memcpy(tag, language, units * sizeof(wchar_t));
	if (country_n >= 3)
	{
		tag[units++] = L'_';
		memcpy(tag + units, country, ((size_t)country_n - 1) * sizeof(wchar_t));
		units += (size_t)country_n - 1;
	}
	return app_win_text(tag, units, storage, name);
}

dd_status sys_locale_platform_numbers(dd_arena* arena, sys_locale_numbers* format)
{
	dd_status status = locale_string(LOCALE_SDECIMAL, arena, &format->decimal);
	if (status == DD_OK)
	{
		status = locale_string(LOCALE_STHOUSAND, arena, &format->thousands);
	}
	if (status == DD_OK)
	{
		status = locale_string(LOCALE_SGROUPING, arena, &format->grouping);
	}
	if (status == DD_OK && format->decimal.len == 0)
	{
		format->decimal = dd_string_cstr(".");
	}
	return status;
}

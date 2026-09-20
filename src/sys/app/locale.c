// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the user's locale for numbers (locale.h). The grouping of digits is the same on every system; what the user's
// separators and language are is read from the system (locale_win.c, locale_posix.c).

#include "app_internal.h"
#include "libdesktop/sys/locale.h"

enum
{
	SYS_LOCALE_MAX_GROUPS = 8
};

typedef struct sys_grouping
{
	uint8_t sizes[SYS_LOCALE_MAX_GROUPS];
	size_t count;
	bool repeat; // the last size repeats for the rest of the digits
} sys_grouping;

// Parses "3", "3;2", "3;0" and "3;2;0": a 0 last repeats the size before it. "0" or nothing groups nothing.
static bool parse_grouping(dd_string text, sys_grouping* g)
{
	size_t count = 0;
	uint32_t value = 0;
	bool have = false;
	g->count = 0;
	g->repeat = false;
	for (size_t i = 0; i <= text.len; ++i)
	{
		if (i == text.len || text.p[i] == ';')
		{
			if (!have || count == SYS_LOCALE_MAX_GROUPS)
			{
				return false;
			}
			g->sizes[count++] = (uint8_t)(value > 255 ? 255 : value);
			value = 0;
			have = false;
			continue;
		}
		if (text.p[i] < '0' || text.p[i] > '9')
		{
			return false;
		}
		value = value * 10 + (uint32_t)(text.p[i] - '0');
		have = true;
	}
	if (count != 0 && g->sizes[count - 1] == 0)
	{
		--count;
		g->repeat = count != 0;
	}
	if (count == 0 || g->sizes[0] == 0)
	{
		return false;
	}
	g->count = count;
	return true;
}

// The size of the group at index i, counted from the right; 0 when the digits are not grouped past it.
static size_t size_at(const sys_grouping* g, size_t i)
{
	if (i < g->count)
	{
		return g->sizes[i];
	}
	return g->repeat ? g->sizes[g->count - 1] : 0;
}

// The number of groups a run of digits makes: one when they are not grouped.
static size_t group_count(const sys_grouping* g, size_t digits)
{
	size_t groups = 0;
	size_t left = digits;
	for (size_t i = 0; left > 0; ++i)
	{
		const size_t s = size_at(g, i);
		++groups;
		if (s == 0 || left <= s)
		{
			break;
		}
		left -= s;
	}
	return groups;
}

dd_status sys_locale_group_digits(dd_string number, const sys_locale_numbers* format, dd_arena* arena, dd_string* out)
{
	// number is an optional sign, the integer digits, and then what follows them: a point and its fraction, or nothing.
	const size_t sign = number.len != 0 && (number.p[0] == '-' || number.p[0] == '+') ? 1 : 0;
	size_t digits_end = sign;
	while (digits_end < number.len && number.p[digits_end] >= '0' && number.p[digits_end] <= '9')
	{
		++digits_end;
	}
	const size_t digits = digits_end - sign;
	const dd_string rest = {number.p + digits_end, number.len - digits_end};
	const bool point = rest.len != 0 && rest.p[0] == '.';

	sys_grouping g = {0};
	const bool grouped = format->thousands.len != 0 && parse_grouping(format->grouping, &g);
	const size_t groups = grouped ? group_count(&g, digits) : 1;
	const size_t int_len = digits + (groups > 1 ? (groups - 1) * format->thousands.len : 0);
	const size_t tail_len = point ? format->decimal.len + rest.len - 1 : rest.len;
	const size_t total = sign + int_len + tail_len;

	uint8_t* text = dd_arena_alloc_uninit(arena, total != 0 ? total : 1, 1);
	if (text == NULL)
	{
		return DD_NO_MEMORY;
	}

	if (sign != 0)
	{
		text[0] = number.p[0];
	}

	// The integer digits are written from the right, a separator before each group but the first.
	size_t dst = sign + int_len;
	size_t src = digits_end;
	size_t left = digits;
	for (size_t i = 0; left > 0; ++i)
	{
		size_t s = grouped ? size_at(&g, i) : 0;
		if (s == 0 || left <= s)
		{
			s = left;
		}
		dst -= s;
		src -= s;
		memcpy(text + dst, number.p + src, s);
		left -= s;
		if (left > 0)
		{
			dst -= format->thousands.len;
			if (format->thousands.len != 0)
			{
				memcpy(text + dst, format->thousands.p, format->thousands.len);
			}
		}
	}

	size_t o = sign + int_len;
	if (point)
	{
		memcpy(text + o, format->decimal.p, format->decimal.len);
		o += format->decimal.len;
		memcpy(text + o, rest.p + 1, rest.len - 1);
		o += rest.len - 1;
	}
	else if (rest.len != 0)
	{
		memcpy(text + o, rest.p, rest.len);
		o += rest.len;
	}
	*out = (dd_string){text, o};
	return DD_OK;
}

dd_status sys_locale_name(dd_slice_u8 storage, dd_string* name)
{
	return sys_locale_platform_name(storage, name);
}

dd_status sys_locale_number_format(dd_arena* arena, sys_locale_numbers* format)
{
	return sys_locale_platform_numbers(arena, format);
}

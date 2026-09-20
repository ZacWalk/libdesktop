// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the user's locale for the numbers an application shows: the language and country the user chose, the decimal
// and thousands separators and the grouping, and digits grouped as the user reads them.

#ifndef LIBDESKTOP_SYS_LOCALE_H
#define LIBDESKTOP_SYS_LOCALE_H

#include "libdesktop/base.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct sys_locale_numbers
{
	dd_string decimal;   // the decimal separator
	dd_string thousands; // the thousands separator; empty where the locale has none
	dd_string
		grouping; // the digits in each group, from the right, separated by ';': "3" or "3;2"; a last 0 repeats the
				  // group before it, and "0" alone groups nothing
} sys_locale_numbers;

// The user's language and country as a tag of two letters, an underscore and two more: "en_US"; "en" where the country is
// unknown; empty where the system does not say. Written into storage.
dd_status sys_locale_name(dd_slice_u8 storage, dd_string* name);
// The user's number format, its strings copied into arena.
dd_status sys_locale_number_format(dd_arena* arena, sys_locale_numbers* format);
// Groups an unsigned integer's decimal digits as format says, a copy in arena. A sign and a decimal point are kept, and the
// digits after the point are not grouped, so 1234567.25 with "," and "3" reads 1,234,567.25.
dd_status sys_locale_group_digits(dd_string number, const sys_locale_numbers* format, dd_arena* arena, dd_string* out);

#ifdef __cplusplus
}
#endif

#endif

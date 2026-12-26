// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: streaming folder listing - read in pieces into the caller's arrays (sys_dir_next) through the backends' one
// step, sys_dir_next_one.

#include "sys_internal.h"

#include <stddef.h>

dd_status sys_dir_next(sys_dir_iter* it, sys_dir_entries out, dd_slice_u8 names, size_t* count, dd_error* error)
{
	size_t used = 0;
	size_t n = 0;
	*count = 0;
	while (n < out.len)
	{
		sys_dir_entry entry;
		bool found = false;
		const dd_status status = sys_dir_next_one(it, ld_slice_u8_sub(names, used, names.len - used), &entry, &found,
		                                          error);
		if (status == DD_TOO_SMALL && n != 0)
		{
			break;
		}
		if (status != DD_OK)
		{
			return status;
		}
		if (!found)
		{
			break;
		}
		out.p[n] = entry;
		++n;
		used += entry.name.len + 1;
	}
	*count = n;
	return DD_OK;
}

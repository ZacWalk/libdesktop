// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys's portable helpers - copying text into a caller's storage, and packing a result through dd_pack with the
// words for a refusal.

#include "sys_internal.h"

#include <string.h>

dd_status sys_put_text(dd_slice_u8 storage, dd_string text, dd_string* out)
{
	if (text.len >= storage.len)
	{
		return DD_TOO_SMALL;
	}
	if (text.len != 0)
	{
		memcpy(storage.p, text.p, text.len);
	}
	storage.p[text.len] = 0;
	*out = dd_string_make(storage.p, text.len);
	return DD_OK;
}

dd_status sys_pack_result(dd_layout_fn* layout, const void* draft, uint32_t magic, uint32_t version, dd_pack* pack,
                          const dd_block** out, dd_error* error)
{
	dd_status status;
	if (pack == NULL || out == NULL)
	{
		return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("a packed result needs a pack and an out"));
	}
	status = dd_pack_make(layout, draft, magic, version, pack, out);
	LD_CHECK(status != DD_INVALID_ARGUMENT);
	if (status == DD_TOO_SMALL)
	{
		return dd_fail(error, status, dd_string_cstr("the result does not fit the buffer given for it"));
	}
	if (status == DD_NO_MEMORY)
	{
		return dd_fail(error, status, dd_string_cstr("the allocator refused the result's memory"));
	}
	if (status == DD_TOO_LARGE)
	{
		return dd_fail(error, status, dd_string_cstr("the result is larger than a block holds"));
	}
	return status;
}

const void* sys_block_root(const dd_block* block, uint32_t magic, uint32_t version, size_t root_size)
{
	if (block == NULL || block->magic != magic || block->version != version || block->size < root_size)
	{
		return NULL;
	}
	return block;
}

dd_status sys_no_scratch(dd_error* error)
{
	return dd_fail(error, DD_INVALID_ARGUMENT, dd_string_cstr("the call needs a scratch arena"));
}

void sys_error_copy(dd_error* to, const dd_error* from)
{
	if (to != NULL)
	{
		*to = *from;
	}
}

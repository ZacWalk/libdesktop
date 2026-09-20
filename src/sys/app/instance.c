// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the single instance's protocol (instance.h), shared by the backends: the names an instance may take, and the
// request a second launch sends - the magic, the number of arguments, then each as a length and its bytes, all big-endian -
// and the one-byte answer. The transports are the backends' (instance_win.c: a named pipe; instance_posix.c: a Unix socket).

#include "app_internal.h"

static const uint8_t SYS_INSTANCE_MAGIC[4] = {'L', 'D', 'Q', '1'};

enum
{
	SYS_INSTANCE_ACCEPTED_BYTE = 'A',
	SYS_INSTANCE_DECLINED_BYTE = 'D'
};

bool sys_instance_name_valid(dd_string name)
{
	if (name.len == 0 || name.len > SYS_INSTANCE_NAME_MAX)
	{
		return false;
	}
	for (size_t i = 0; i < name.len; ++i)
	{
		const uint8_t c = name.p[i];
		const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
		                c == '_' || c == '-';
		if (!ok)
		{
			return false;
		}
	}
	return true;
}

// The request's bytes for args, in arena. DD_LIMIT when there are too many arguments, DD_INVALID_ARGUMENT when they are
// too large or hold a NUL.
dd_status sys_instance_encode(dd_view_string args, dd_arena* arena, dd_view_u8* bytes)
{
	size_t total = sizeof SYS_INSTANCE_MAGIC + 4;
	dd_writer w;
	uint8_t* out;
	if (args.len > SYS_INSTANCE_MAX_ARGS)
	{
		return DD_LIMIT;
	}
	for (size_t i = 0; i < args.len; ++i)
	{
		if (args.p[i].len != 0 && memchr(args.p[i].p, 0, args.p[i].len) != NULL)
		{
			return DD_INVALID_ARGUMENT;
		}
		if (!dd_add_size(total, 4, &total) || !dd_add_size(total, args.p[i].len, &total))
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	if (total > SYS_INSTANCE_MAX_BYTES)
	{
		return DD_INVALID_ARGUMENT;
	}
	out = (uint8_t*)dd_arena_alloc_uninit(arena, total, 1);
	if (out == NULL)
	{
		return DD_NO_MEMORY;
	}
	w = dd_writer_make(dd_slice_u8_make(out, total));
	dd_write_bytes(&w, dd_view_of(SYS_INSTANCE_MAGIC, sizeof SYS_INSTANCE_MAGIC));
	dd_write_u32be(&w, (uint32_t)args.len);
	for (size_t i = 0; i < args.len; ++i)
	{
		dd_write_u32be(&w, (uint32_t)args.p[i].len);
		dd_write_bytes(&w, dd_string_bytes(args.p[i]));
	}
	LD_CHECK(!w.failed && w.pos == total);
	*bytes = dd_view_u8_make(out, total);
	return DD_OK;
}

// Reads a request through io into arena, setting args. DD_MALFORMED for a request that is not one; DD_IO when the
// transport fails.
dd_status sys_instance_read_request(sys_instance_io_fn io, void* ctx, dd_arena* arena, dd_view_string* args)
{
	uint8_t header[sizeof SYS_INSTANCE_MAGIC + 4];
	dd_reader r;
	uint32_t count;
	size_t total = 0;
	dd_string* items;
	if (!io(ctx, dd_slice_of(header, sizeof header)))
	{
		return DD_IO;
	}
	r = dd_reader_make(dd_view_of(header, sizeof header));
	if (!dd_view_u8_eq(dd_read_bytes(&r, sizeof SYS_INSTANCE_MAGIC),
	                   dd_view_of(SYS_INSTANCE_MAGIC, sizeof SYS_INSTANCE_MAGIC)))
	{
		return DD_MALFORMED;
	}
	count = dd_read_u32be(&r);
	if (count > SYS_INSTANCE_MAX_ARGS)
	{
		return DD_MALFORMED;
	}
	items = (dd_string*)dd_arena_array(arena, count != 0 ? count : 1, sizeof(dd_string), 8);
	if (items == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (uint32_t i = 0; i < count; ++i)
	{
		uint8_t length_bytes[4];
		uint32_t length;
		uint8_t* text;
		if (!io(ctx, dd_slice_of(length_bytes, sizeof length_bytes)))
		{
			return DD_IO;
		}
		r = dd_reader_make(dd_view_of(length_bytes, sizeof length_bytes));
		length = dd_read_u32be(&r);
		if (length > SYS_INSTANCE_MAX_BYTES || (size_t)length > SYS_INSTANCE_MAX_BYTES - total)
		{
			return DD_MALFORMED;
		}
		total += length;
		text = (uint8_t*)dd_arena_alloc_uninit(arena, length != 0 ? length : 1, 1);
		if (text == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (length != 0 && !io(ctx, dd_slice_u8_make(text, length)))
		{
			return DD_IO;
		}
		items[i] = dd_string_make(text, length);
	}
	args->p = items;
	args->len = count;
	return DD_OK;
}

uint8_t sys_instance_reply_byte(bool accepted)
{
	return accepted ? (uint8_t)SYS_INSTANCE_ACCEPTED_BYTE : (uint8_t)SYS_INSTANCE_DECLINED_BYTE;
}

sys_instance_reply sys_instance_reply_of(uint8_t byte)
{
	if (byte == SYS_INSTANCE_ACCEPTED_BYTE)
	{
		return SYS_INSTANCE_ACCEPTED;
	}
	if (byte == SYS_INSTANCE_DECLINED_BYTE)
	{
		return SYS_INSTANCE_DECLINED;
	}
	return SYS_INSTANCE_FAILED;
}

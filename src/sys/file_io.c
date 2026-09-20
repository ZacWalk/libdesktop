// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a sys file and a mapping as dd.h's reader and writer, for the libraries an application hands its files to,
// and a file read whole into a buffer of its size. Built over sys's own file calls, so this file makes no system call.

#include "sys_internal.h"

#include <string.h>

static uint64_t sys_file_reader_size(void* ctx)
{
	uint64_t size = 0;
	if (sys_file_size((const sys_file*)ctx, &size, NULL) != DD_OK)
	{
		return 0;
	}
	return size;
}

static dd_status sys_file_reader_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	size_t total = 0;
	while (total < out.len)
	{
		size_t done = 0;
		const dd_status status = sys_file_read_at((const sys_file*)ctx, offset + total,
		                                          ld_slice_u8_sub(out, total, out.len - total), &done, NULL);
		if (status != DD_OK)
		{
			*got = total;
			return DD_IO;
		}
		if (done == 0)
		{
			break;
		}
		total += done;
	}
	*got = total;
	return DD_OK;
}

dd_file_reader sys_file_reader(sys_file* file)
{
	dd_file_reader r;
	r.size = sys_file_reader_size;
	r.read_at = sys_file_reader_read_at;
	r.ctx = file;
	return r;
}

static dd_status sys_file_writer_write_at(void* ctx, uint64_t offset, dd_view_u8 data)
{
	size_t total = 0;
	while (total < data.len)
	{
		size_t done = 0;
		const dd_status status = sys_file_write_at((const sys_file*)ctx, offset + total, ld_view_u8_from(data, total),
		                                           &done, NULL);
		if (status != DD_OK)
		{
			return status;
		}
		if (done == 0)
		{
			return DD_IO;
		}
		total += done;
	}
	return DD_OK;
}

static dd_status sys_file_writer_resize(void* ctx, uint64_t size)
{
	return sys_file_set_size((const sys_file*)ctx, size, NULL);
}

static dd_status sys_file_writer_flush(void* ctx)
{
	return sys_file_flush((const sys_file*)ctx, NULL);
}

dd_file_writer sys_file_writer(sys_file* file)
{
	dd_file_writer w;
	w.write_at = sys_file_writer_write_at;
	w.resize = sys_file_writer_resize;
	w.flush = sys_file_writer_flush;
	w.ctx = file;
	return w;
}

static uint64_t sys_mapping_reader_size(void* ctx)
{
	return (uint64_t)((const sys_mapping*)ctx)->view.len;
}

static dd_status sys_mapping_reader_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	const dd_view_u8 view = ((const sys_mapping*)ctx)->view;
	size_t n = 0;
	if (offset < (uint64_t)view.len)
	{
		const size_t at = (size_t)offset;
		n = view.len - at < out.len ? view.len - at : out.len;
		if (n != 0)
		{
			memcpy(out.p, view.p + at, n);
		}
	}
	*got = n;
	return DD_OK;
}

dd_file_reader sys_mapping_reader(sys_mapping* mapping)
{
	dd_file_reader r;
	r.size = sys_mapping_reader_size;
	r.read_at = sys_mapping_reader_read_at;
	r.ctx = mapping;
	return r;
}

// Reads the open file into out, which holds its whole length: DD_CHANGED when the file ends before that.
static dd_status sys_file_read_open(const sys_file* file, dd_slice_u8 out, dd_error* error)
{
	size_t total = 0;
	while (total < out.len)
	{
		size_t done = 0;
		const dd_status status = sys_file_read_at(file, total, ld_slice_u8_sub(out, total, out.len - total), &done,
		                                          error);
		if (status != DD_OK)
		{
			return status;
		}
		if (done == 0)
		{
			return dd_fail(error, DD_CHANGED, dd_string_cstr("the file grew shorter while it was read"));
		}
		total += done;
	}
	return DD_OK;
}

dd_status sys_file_read_all(dd_string path, dd_slice_u8 out, size_t* size, dd_error* error)
{
	sys_open_mode mode;
	sys_file file = {0};
	uint64_t length = 0;
	dd_status status;
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.attributes = 0;
	mode.sequential = true;
	status = sys_file_open(path, mode, &file, error);
	if (status != DD_OK)
	{
		return status;
	}
	status = sys_file_size(&file, &length, error);
	const size_t bytes = (size_t)length;
	if (status == DD_OK && (uint64_t)bytes != length)
	{
		status = dd_fail(error, DD_TOO_LARGE, dd_string_cstr("the file is larger than memory can hold"));
	}
	if (status == DD_OK)
	{
		*size = bytes;
		if (bytes > out.len)
		{
			status = dd_fail(error, DD_TOO_SMALL, dd_string_cstr("the buffer is smaller than the file"));
		}
	}
	if (status == DD_OK)
	{
		status = sys_file_read_open(&file, ld_slice_u8_sub(out, 0, bytes), error);
	}
	sys_file_close(&file);
	return status;
}

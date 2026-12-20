// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the helpers sys's test programs share (sys_tests.h).

#include "sys_tests.h"

#include <stdio.h>

const sys_open_mode st_create_new = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_CREATE_NEW, SYS_SHARE_ALL, 0, false};
const sys_open_mode st_open_read = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
const sys_open_mode st_open_write = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};

dd_string st_join(dd_test* t, st_path* out, dd_string folder, const char* name)
{
	const size_t name_len = strlen(name);
	if (folder.len == 0 || folder.len + 1 + name_len + 1 > sizeof out->text)
	{
		(void)dd_test_failed_at(t, __FILE__, __LINE__, "a test path does not fit");
		return dd_string_make(NULL, 0);
	}
	memmove(out->text, folder.p, folder.len);
	out->text[folder.len] = '/';
	memcpy(out->text + folder.len + 1, name, name_len);
	out->text[folder.len + 1 + name_len] = 0;
	return dd_string_make(out->text, folder.len + 1 + name_len);
}

dd_string st_path_in(dd_test* t, st_path* out, const char* name)
{
	return sys_test_temp_path(t, name, dd_slice_u8_make(out->text, sizeof out->text));
}

dd_string st_dir(dd_test* t, st_path* out, const char* name)
{
	return sys_test_temp_dir(t, name, dd_slice_u8_make(out->text, sizeof out->text));
}

bool st_write_new(dd_test* t, dd_string path, dd_view_u8 bytes)
{
	sys_file file;
	dd_error error;
	size_t done = 0;
	dd_status status;
	memset(&file, 0, sizeof file);
	memset(&error, 0, sizeof error);
	status = sys_file_open(path, st_create_new, &file, &error);
	if (status == DD_OK && bytes.len != 0)
	{
		status = sys_file_write_at(&file, 0, bytes, &done, &error);
	}
	sys_file_close(&file);
	if (status != DD_OK || done != bytes.len)
	{
		char what[640];
		(void)snprintf(what, sizeof what, "%.*s could not be written: %s", (int)path.len, (const char*)path.p,
		               error.text);
		return dd_test_failed_at(t, __FILE__, __LINE__, what);
	}
	return true;
}

bool st_write_text(dd_test* t, dd_string path, const char* text)
{
	return st_write_new(t, path, st_bytes(text));
}

dd_view_u8 st_read_whole(dd_test* t, dd_string path, dd_slice_u8 buffer)
{
	size_t size = 0;
	dd_error error;
	dd_status status;
	memset(&error, 0, sizeof error);
	status = sys_file_read_all(path, buffer, &size, &error);
	if (status != DD_OK)
	{
		char what[640];
		(void)snprintf(what, sizeof what, "%.*s could not be read: %s", (int)path.len, (const char*)path.p, error.text);
		(void)dd_test_failed_at(t, __FILE__, __LINE__, what);
		return dd_view_u8_make(NULL, 0);
	}
	return dd_view_u8_make(buffer.p, size);
}

bool st_eq(dd_view_u8 bytes, const char* text)
{
	const size_t len = strlen(text);
	return bytes.len == len && (len == 0 || memcmp(bytes.p, text, len) == 0);
}

dd_view_u8 st_bytes(const char* text)
{
	return dd_view_u8_make((const uint8_t*)text, strlen(text));
}

dd_string st_self(dd_test* t, dd_slice_u8 storage)
{
	dd_string self = {NULL, 0};
	dd_error error;
	memset(&error, 0, sizeof error);
	if (sys_executable_path(storage, &self, &error) != DD_OK)
	{
		(void)dd_test_failed_at(t, __FILE__, __LINE__, "the test program's own path is not known");
		return dd_string_make(NULL, 0);
	}
	return self;
}

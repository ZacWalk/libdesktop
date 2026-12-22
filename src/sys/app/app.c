// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the application's identity and its folders, and the file helpers the application services share: reading a
// file into an arena, replacing one through a staged file, and making folders. What each system calls the application's
// data folder is the backends' (win/app_win.c, posix/app_posix.c).

#include "app_internal.h"

enum
{
	SYS_APP_MAX_PATH = 4096
};

dd_string sys_app_folder_of(dd_string path)
{
	size_t i = path.len;
	size_t end;
	while (i != 0 && path.p[i - 1] != '/' && path.p[i - 1] != '\\')
	{
		--i;
	}
	if (i == 0)
	{
		return dd_string_make(NULL, 0);
	}
	// The root of a path is its separator: "/" and "C:\" keep theirs.
	end = i - 1;
	if (end == 0 || (end == 2 && path.p[1] == ':'))
	{
		end = i;
	}
	return dd_string_make(path.p, end);
}

dd_string sys_app_name_of(dd_string path)
{
	size_t i = path.len;
	while (i != 0 && path.p[i - 1] != '/' && path.p[i - 1] != '\\')
	{
		--i;
	}
	return dd_string_make(path.len != 0 ? path.p + i : NULL, path.len - i);
}

bool sys_app_random_u32(uint32_t* value)
{
	uint8_t bytes[4];
	if (sys_random_bytes(dd_slice_of(bytes, sizeof bytes), NULL) != DD_OK)
	{
		return false;
	}
	*value = (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
	return true;
}

// Reads the open file into data, which holds its whole size: DD_IO when it ends sooner.
static dd_status sys_app_read_open(const sys_file* file, dd_slice_u8 data, dd_error* error)
{
	size_t total = 0;
	while (total < data.len)
	{
		size_t done = 0;
		const dd_status status = sys_file_read_at(file, total, ld_slice_u8_sub(data, total, data.len - total), &done,
		                                          error);
		if (status != DD_OK)
		{
			return status;
		}
		if (done == 0)
		{
			return dd_fail(error, DD_IO, dd_string_cstr("the file changed while it was read"));
		}
		total += done;
	}
	return DD_OK;
}

dd_status sys_app_read_file(dd_string path, size_t limit, dd_arena* arena, dd_slice_u8* bytes, dd_error* error)
{
	sys_file file = {0};
	sys_open_mode mode;
	uint64_t size = 0;
	dd_slice_u8 data = {NULL, 0};
	dd_status status;
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.attributes = 0;
	mode.sequential = true;
	*bytes = dd_slice_u8_make(NULL, 0);
	status = sys_file_open(path, mode, &file, error);
	if (status != DD_OK)
	{
		return status;
	}
	status = sys_file_size(&file, &size, error);
	if (status == DD_OK && size > limit)
	{
		status = DD_TOO_SMALL;
	}
	if (status == DD_OK && size != 0)
	{
		data = dd_slice_u8_make((uint8_t*)dd_arena_alloc_uninit(arena, (size_t)size, 8), (size_t)size);
		status = data.p != NULL ? sys_app_read_open(&file, data, error) : DD_NO_MEMORY;
	}
	sys_file_close(&file);
	if (status == DD_OK)
	{
		*bytes = data;
	}
	return status;
}

// Writes all of data to the open file.
static dd_status sys_app_write_open(const sys_file* file, dd_view_u8 data, dd_error* error)
{
	size_t written = 0;
	while (written < data.len)
	{
		size_t done = 0;
		const dd_status status = sys_file_write_at(file, written, ld_view_u8_from(data, written), &done, error);
		if (status != DD_OK)
		{
			return status;
		}
		if (done == 0)
		{
			return dd_fail(error, DD_IO, dd_string_cstr("the file took no bytes"));
		}
		written += done;
	}
	return sys_file_flush(file, error);
}

// The name of a stage beside path: ".<name>.tmp-<8 hex digits>.tmp" in its folder, into storage.
static bool sys_app_stage_name(dd_string path, const char* prefix, uint32_t random, dd_slice_u8 storage, dd_string* out)
{
	static const char digits[] = "0123456789abcdef";
	const dd_string folder = sys_app_folder_of(path);
	uint8_t hex[8];
	ld_string_buf stage = ld_string_buf_make(storage);
	for (size_t i = 0; i < sizeof hex; ++i)
	{
		hex[i] = (uint8_t)digits[(random >> (28 - 4 * i)) & 15];
	}
	ld_string_buf_add(&stage, folder);
	if (folder.len != 0)
	{
		ld_string_buf_add(&stage, dd_string_cstr("/"));
	}
	ld_string_buf_add(&stage, dd_string_cstr(prefix));
	ld_string_buf_add(&stage, dd_string_make(hex, sizeof hex));
	ld_string_buf_add(&stage, dd_string_cstr(".tmp"));
	*out = ld_string_buf_text(&stage);
	return !stage.truncated;
}

dd_status sys_app_write_file_atomic(dd_string path, dd_view_u8 data, dd_error* error)
{
	uint8_t stage_text[SYS_APP_MAX_PATH + 64];
	uint8_t prefix_text[SYS_APP_MAX_PATH + 16];
	uint32_t random = 0;
	ld_string_buf prefix = ld_string_buf_make(dd_slice_of(prefix_text, sizeof prefix_text));
	dd_string stage;
	sys_open_mode mode;
	sys_file file = {0};
	dd_error ignored;
	dd_status status;
	if (path.len > SYS_APP_MAX_PATH || !sys_app_random_u32(&random))
	{
		return DD_INVALID_ARGUMENT;
	}
	ld_string_buf_add(&prefix, dd_string_cstr("."));
	ld_string_buf_add(&prefix, sys_app_name_of(path));
	ld_string_buf_add(&prefix, dd_string_cstr(".tmp-"));
	if (prefix.truncated ||
	    !sys_app_stage_name(path, (const char*)prefix.p, random, dd_slice_of(stage_text, sizeof stage_text), &stage))
	{
		return DD_INVALID_ARGUMENT;
	}

	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_NEW;
	mode.share = SYS_SHARE_ALL;
	mode.attributes = 0;
	mode.sequential = false;
	if (sys_test_atomic_forced(SYS_ATOMIC_TEST_OPEN))
	{
		return sys_test_fail(error, "the test set the atomic publish's open to fail");
	}
	status = sys_file_open(stage, mode, &file, error);
	if (status != DD_OK)
	{
		return status;
	}
	status = sys_app_write_open(&file, data, error);
	sys_file_close(&file);
	if (status == DD_OK)
	{
		status = sys_path_replace(stage, path, error);
	}
	if (status != DD_OK)
	{
		(void)sys_path_delete(stage, &ignored);
	}
	return status;
}

// Whether name is one of path's stages: the prefix, 8 hex digits, and ".tmp".
static bool sys_app_is_stage(dd_string name, dd_string prefix)
{
	static const char tail[] = ".tmp";
	if (name.len != prefix.len + 8 + sizeof tail - 1 || memcmp(name.p, prefix.p, prefix.len) != 0 ||
	    memcmp(name.p + prefix.len + 8, tail, sizeof tail - 1) != 0)
	{
		return false;
	}
	for (size_t i = 0; i < 8; ++i)
	{
		const uint8_t c = name.p[prefix.len + i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
		{
			return false;
		}
	}
	return true;
}

void sys_app_sweep_stages(dd_string path)
{
	uint8_t prefix_text[SYS_APP_MAX_PATH + 16];
	uint8_t names[4096];
	sys_dir_entry entries[16];
	ld_string_buf prefix = ld_string_buf_make(dd_slice_of(prefix_text, sizeof prefix_text));
	const dd_string folder = sys_app_folder_of(path);
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	ld_string_buf_add(&prefix, dd_string_cstr("."));
	ld_string_buf_add(&prefix, sys_app_name_of(path));
	ld_string_buf_add(&prefix, dd_string_cstr(".tmp-"));
	if (prefix.truncated || path.len > SYS_APP_MAX_PATH ||
	    sys_dir_open(folder.len != 0 ? folder : dd_string_cstr("."), &it, NULL) != DD_OK)
	{
		return;
	}
	for (;;)
	{
		size_t count = 0;
		if (sys_dir_next(&it, (sys_dir_entries){entries, sizeof entries / sizeof entries[0]},
		                 dd_slice_of(names, sizeof names), &count, NULL) != DD_OK ||
		    count == 0)
		{
			break;
		}
		for (size_t i = 0; i < count; ++i)
		{
			uint8_t stage_text[SYS_APP_MAX_PATH + 1100];
			ld_string_buf stage = ld_string_buf_make(dd_slice_of(stage_text, sizeof stage_text));
			if (entries[i].info.kind != SYS_KIND_FILE ||
			    !sys_app_is_stage(entries[i].name, ld_string_buf_text(&prefix)))
			{
				continue;
			}
			if (folder.len != 0)
			{
				ld_string_buf_add(&stage, folder);
				ld_string_buf_add(&stage, dd_string_cstr("/"));
			}
			ld_string_buf_add(&stage, entries[i].name);
			if (!stage.truncated)
			{
				(void)sys_path_delete(ld_string_buf_text(&stage), NULL);
			}
		}
	}
	sys_dir_close(&it);
}

dd_status sys_app_make_folders(dd_string folder, dd_error* error)
{
	if (folder.len == 0 || folder.len > SYS_APP_MAX_PATH)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (size_t i = 1; i <= folder.len; ++i)
	{
		const bool at_end = i == folder.len;
		dd_error words;
		dd_status status;
		if (!at_end && folder.p[i] != '/' && folder.p[i] != '\\')
		{
			continue;
		}
		if (folder.p[i - 1] == ':' || folder.p[i - 1] == '/' || folder.p[i - 1] == '\\')
		{
			continue;
		}
		const dd_string prefix = dd_string_make(folder.p, i);
		status = sys_dir_create(prefix, &words);
		if (status == DD_EXISTS)
		{
			sys_file_info info;
			if (sys_path_info(prefix, &info, NULL) == DD_OK && info.kind == SYS_KIND_DIRECTORY)
			{
				continue;
			}
			// A symlink to an existing directory (such as /var on macOS) opens as a directory.
			sys_dir_iter it;
			memset(&it, 0, sizeof it);
			if (sys_dir_open(prefix, &it, NULL) == DD_OK)
			{
				sys_dir_close(&it);
				continue;
			}
			return dd_fail(error, DD_NOT_DIRECTORY, dd_string_cstr("a file is in the way of the folder"));
		}
		if (status != DD_OK)
		{
			if (error != NULL)
			{
				*error = words;
			}
			return status;
		}
	}
	return DD_OK;
}

bool sys_app_folder_writable(dd_string folder)
{
	uint8_t probe_text[SYS_APP_MAX_PATH + 64];
	uint32_t random = 0;
	dd_string probe;
	sys_open_mode mode;
	sys_file file = {0};
	dd_status status;
	if (folder.len > SYS_APP_MAX_PATH || !sys_app_random_u32(&random))
	{
		return false;
	}
	{
		// The probe's name joins the folder with ".libdesktop-probe-<hex>.tmp", made as a stage beside a name in it.
		uint8_t joined_text[SYS_APP_MAX_PATH + 8];
		ld_string_buf joined = ld_string_buf_make(dd_slice_of(joined_text, sizeof joined_text));
		ld_string_buf_add(&joined, folder);
		ld_string_buf_add(&joined, dd_string_cstr("/x"));
		if (joined.truncated || !sys_app_stage_name(ld_string_buf_text(&joined), ".libdesktop-probe-", random,
		                                            dd_slice_of(probe_text, sizeof probe_text), &probe))
		{
			return false;
		}
	}
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_NEW;
	mode.share = SYS_SHARE_ALL;
	mode.attributes = 0;
	mode.sequential = false;
	status = sys_file_open(probe, mode, &file, NULL);
	if (status == DD_EXISTS)
	{
		return true; // a collision leaves the folder as it was: it is not read-only
	}
	if (status != DD_OK)
	{
		return false;
	}
	sys_file_close(&file);
	(void)sys_path_delete(probe, NULL);
	return true;
}

dd_status sys_app_running_folder(dd_slice_u8 storage, dd_string* folder, dd_error* error)
{
	dd_string exe = {NULL, 0};
	const dd_status status = sys_executable_path(storage, &exe, error);
	if (status != DD_OK)
	{
		return status;
	}
	*folder = sys_app_folder_of(exe);
	return DD_OK;
}

dd_status sys_app_stem(dd_string name, dd_slice_u8 storage, dd_string* stem)
{
	if (name.len >= storage.len)
	{
		return DD_TOO_SMALL;
	}
	for (size_t i = 0; i < name.len; ++i)
	{
		const uint8_t c = name.p[i];
		storage.p[i] = c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
	}
	storage.p[name.len] = 0;
	*stem = dd_string_make(storage.p, name.len);
	return DD_OK;
}

dd_status sys_app_data_folder(const sys_app* app, dd_slice_u8 storage, dd_string* folder, dd_error* error)
{
	const dd_status status = sys_app_platform_data(app, storage, folder, error);
	if (status != DD_OK)
	{
		return status;
	}
	return sys_app_make_folders(*folder, error);
}

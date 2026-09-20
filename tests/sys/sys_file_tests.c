// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: sys's files, paths, folders and mappings - opening, positional reads and writes, sizes, attributes, times,
// replacing, deleting, listing both ways, the folders the system names, and read-only mappings.

#include "sys_tests.h"

static void file_create_exclusive(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "exclusive.txt");
	sys_file file;
	dd_error error;
	uint8_t back[16];
	memset(&file, 0, sizeof file);
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "once"))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_EXISTS, sys_file_open(path, st_create_new, &file, &error));
	DD_EXPECT(t, error.text[0] != 0);
	DD_EXPECT(t, st_eq(st_read_whole(t, path, dd_slice_u8_make(back, sizeof back)), "once"));
}

static void file_open_failures(dd_test* t)
{
	st_path p;
	sys_file file;
	dd_error error;
	memset(&file, 0, sizeof file);
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_file_open(st_path_in(t, &p, "missing.txt"), st_open_read, &file, &error));
	DD_EXPECT_STATUS(t, DD_IS_DIRECTORY, sys_file_open(sys_test_temp_folder(t), st_open_read, &file, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_file_open(dd_string_make(NULL, 0), st_open_read, &file, &error));
	DD_EXPECT(t, file.native == 0);
}

// An exclusive lock keeps another open of the file from any lock until it is released; shared locks share.
static void file_lock(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "locked.bin");
	sys_file first;
	sys_file second;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "lock") || !DD_EXPECT_OK(t, sys_file_open(path, st_open_write, &first, &error)))
	{
		return;
	}
	if (DD_EXPECT_OK(t, sys_file_open(path, st_open_write, &second, &error)))
	{
		DD_EXPECT_OK(t, sys_file_lock(&first, true, 0, &error));
		DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_file_lock(&second, true, 0, &error));
		DD_EXPECT_STATUS(t, DD_TIMEOUT, sys_file_lock(&second, false, 20, &error));
		sys_file_unlock(&first);
		DD_EXPECT_OK(t, sys_file_lock(&second, false, 0, &error));
		DD_EXPECT_OK(t, sys_file_lock(&first, false, 0, &error));
		sys_file_unlock(&first);
		sys_file_unlock(&second);
		DD_EXPECT_OK(t, sys_file_lock(&second, true, SYS_WAIT_INFINITE, &error));
		sys_file_unlock(&second);
		sys_file_close(&second);
	}
	sys_file_close(&first);
}

static void file_offsets(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "offsets.bin");
	sys_file file;
	dd_error error;
	uint8_t buffer[16];
	size_t done = 0;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "0123456789") || !DD_EXPECT_OK(t, sys_file_open(path, st_open_write, &file, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_file_write_at(&file, 4, st_bytes("ABC"), &done, &error));
	DD_EXPECT_EQ_U64(t, 3, done);
	DD_EXPECT_OK(t, sys_file_read_at(&file, 2, dd_slice_u8_make(buffer, 8), &done, &error));
	DD_EXPECT_EQ_U64(t, 8, done);
	DD_EXPECT(t, st_eq(dd_view_u8_make(buffer, done), "23ABC789"));
	DD_EXPECT_OK(t, sys_file_read_at(&file, 8, dd_slice_u8_make(buffer, 8), &done, &error));
	DD_EXPECT_EQ_U64(t, 2, done);
	sys_file_close(&file);
}

static void file_set_size(dd_test* t)
{
	static const uint8_t expected[5] = {'a', 'b', 'c', 0, 0};
	st_path p;
	const dd_string path = st_path_in(t, &p, "size.bin");
	sys_file file;
	dd_error error;
	uint8_t back[16];
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "abcdef") || !DD_EXPECT_OK(t, sys_file_open(path, st_open_write, &file, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_file_set_size(&file, 3, &error));
	DD_EXPECT_OK(t, sys_file_set_size(&file, 5, &error));
	DD_EXPECT_OK(t, sys_file_flush(&file, &error));
	sys_file_close(&file);
	DD_EXPECT_BYTES(t, dd_view_u8_make(expected, sizeof expected),
	                st_read_whole(t, path, dd_slice_u8_make(back, sizeof back)));
}

static void file_info(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "info.txt");
	sys_file_info info;
	sys_file_info by_handle;
	sys_file_info folder;
	sys_file file;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "twelve bytes"))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_path_info(path, &info, &error));
	DD_EXPECT_EQ_U64(t, 12, info.size);
	DD_EXPECT(t, info.kind == SYS_KIND_FILE);
	DD_EXPECT(t, info.modified != SYS_TIME_UNSET && info.modified > 0);
	if (DD_EXPECT_OK(t, sys_file_open(path, st_open_read, &file, &error)))
	{
		DD_EXPECT_OK(t, sys_file_get_info(&file, &by_handle, &error));
		DD_EXPECT_EQ_U64(t, 12, by_handle.size);
		sys_file_close(&file);
	}
	DD_EXPECT_OK(t, sys_path_info(sys_test_temp_folder(t), &folder, &error));
	DD_EXPECT(t, folder.kind == SYS_KIND_DIRECTORY);
}

static void file_attributes(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "readonly.txt");
	sys_file_info info;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "keep"))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_path_set_attributes(path, SYS_ATTR_READ_ONLY | SYS_ATTR_HIDDEN, &error));
	DD_EXPECT_OK(t, sys_path_info(path, &info, &error));
	DD_EXPECT(t, (info.attributes & SYS_ATTR_READ_ONLY) != 0);
	DD_EXPECT(t, (info.attributes & SYS_ATTR_HIDDEN) != 0);
	DD_EXPECT_OK(t, sys_path_set_attributes(path, 0, &error));
	DD_EXPECT_OK(t, sys_path_info(path, &info, &error));
	DD_EXPECT(t, (info.attributes & SYS_ATTR_READ_ONLY) == 0);
	DD_EXPECT(t, (info.attributes & SYS_ATTR_HIDDEN) == 0);
}

static void file_times(dd_test* t)
{
	// 2000-01-01T00:00:00Z, in sys's time unit (100 ns since 1601).
	const int64_t when = INT64_C(125911584000000000);
	// 2100-01-01T00:00:00Z: an access time in the future, which Linux's relatime never moves when something reads the
	// file between the calls, as one older than the file's change time it does.
	const int64_t accessed = INT64_C(157469184000000000);
	st_path p;
	const dd_string path = st_path_in(t, &p, "times.txt");
	sys_file_info info;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "t"))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_path_set_times(path, SYS_TIME_UNSET, when, accessed, &error));
	DD_EXPECT_OK(t, sys_path_info(path, &info, &error));
	DD_EXPECT_EQ_I64(t, when, info.modified);
	DD_EXPECT_EQ_I64(t, accessed, info.accessed);
	DD_EXPECT_OK(t, sys_path_set_times(path, SYS_TIME_UNSET, when + 1, SYS_TIME_UNSET, &error));
	DD_EXPECT_OK(t, sys_path_info(path, &info, &error));
	DD_EXPECT_EQ_I64(t, when + 1, info.modified);
	DD_EXPECT_EQ_I64(t, accessed, info.accessed);
}

static void file_replace(dd_test* t)
{
	st_path tp;
	st_path sp;
	const dd_string target = st_path_in(t, &tp, "target.txt");
	const dd_string source = st_path_in(t, &sp, "source.txt");
	sys_file_info gone;
	dd_error error;
	uint8_t back[16];
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, target, "old") || !st_write_text(t, source, "new"))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_EXISTS, sys_path_rename(source, target, &error));
	DD_EXPECT_OK(t, sys_path_replace(source, target, &error));
	DD_EXPECT(t, st_eq(st_read_whole(t, target, dd_slice_u8_make(back, sizeof back)), "new"));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_path_info(source, &gone, &error));
}

static void file_delete(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "doomed.txt");
	sys_file_info gone;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "bye"))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_path_delete(path, &error));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_path_info(path, &gone, &error));
	DD_EXPECT_STATUS(t, DD_IS_DIRECTORY, sys_path_delete(sys_test_temp_folder(t), &error));
}

static void file_folders(dd_test* t)
{
	st_path fp;
	st_path ip;
	const dd_string folder = st_path_in(t, &fp, "made");
	dd_error error;
	dd_string inside;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_dir_create(folder, &error)))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_EXISTS, sys_dir_create(folder, &error));
	inside = st_join(t, &ip, folder, "inside.txt");
	if (!st_write_text(t, inside, "x"))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_NOT_EMPTY, sys_dir_remove(folder, &error));
	DD_EXPECT_OK(t, sys_path_delete(inside, &error));
	DD_EXPECT_OK(t, sys_dir_remove(folder, &error));
}

// A folder with two files of six bytes between them and a subfolder, for the listings.
static dd_string file_listing_folder(dd_test* t, st_path* folder_path)
{
	st_path p;
	dd_error error;
	const dd_string folder = st_dir(t, folder_path, "listing");
	memset(&error, 0, sizeof error);
	if (folder.len == 0 || !st_write_text(t, st_join(t, &p, folder, "alpha.txt"), "aa") ||
	    !st_write_text(t, st_join(t, &p, folder, "beta.txt"), "bbbb") ||
	    !DD_EXPECT_OK(t, sys_dir_create(st_join(t, &p, folder, "sub"), &error)))
	{
		return dd_string_make(NULL, 0);
	}
	return folder;
}

static void file_listing(dd_test* t)
{
	st_path fp;
	const dd_string folder = file_listing_folder(t, &fp);
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* listing = NULL;
	const sys_entry* records;
	sys_dir_iter it;
	dd_error error;
	size_t count = 0;
	size_t streamed = 0;
	uint64_t total = 0;
	bool saw_folder = false;
	if (folder.len == 0)
	{
		return;
	}
	memset(&error, 0, sizeof error);
	memset(&it, 0, sizeof it);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_listing_list(folder, true, &scratch, &pack, &listing, &error)))
	{
		DD_EXPECT(t, pack.allocated);
		records = sys_listing_entries(listing, &count);
		DD_EXPECT_EQ_U64(t, 3, count);
		for (size_t i = 0; i < count; ++i)
		{
			total += records[i].size;
			saw_folder = saw_folder || ((records[i].flags & SYS_STATE_DIRECTORY) != 0 &&
			                            dd_string_eq(sys_listing_name(listing, &records[i]), dd_string_cstr("sub")));
		}
		DD_EXPECT_EQ_U64(t, 6, total);
		DD_EXPECT(t, saw_folder);
		dd_block_free(listing, t->alloc);
	}
	dd_arena_free(&scratch);

	// The same entries, streamed one at a time.
	if (DD_EXPECT_OK(t, sys_dir_open(folder, &it, &error)))
	{
		for (;;)
		{
			sys_dir_entry entry;
			uint8_t names[1024];
			size_t got = 0;
			const sys_dir_entries out = {&entry, 1};
			if (!DD_EXPECT_OK(t, sys_dir_next(&it, out, dd_slice_u8_make(names, sizeof names), &got, &error)) ||
			    got == 0)
			{
				break;
			}
			streamed += got;
		}
		sys_dir_close(&it);
	}
	DD_EXPECT_EQ_U64(t, count, streamed);
	DD_EXPECT(t, it.native == 0);
}

static void file_system_folders(dd_test* t)
{
	uint8_t storage_bytes[4096];
	uint8_t exe_bytes[4096];
	const dd_slice_u8 storage = dd_slice_u8_make(storage_bytes, sizeof storage_bytes);
	const dd_slice_u8 exe_storage = dd_slice_u8_make(exe_bytes, sizeof exe_bytes);
	dd_string folder = {NULL, 0};
	dd_string exe_folder = {NULL, 0};
	dd_string exe = {NULL, 0};
	sys_file_info info;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, sys_folder_path(SYS_FOLDER_CURRENT, storage, &folder, &error));
	DD_EXPECT(t, folder.len > 0);
	DD_EXPECT_OK(t, sys_folder_path(SYS_FOLDER_TEMP, storage, &folder, &error));
	DD_EXPECT_OK(t, sys_path_info(folder, &info, &error));
	DD_EXPECT(t, info.kind == SYS_KIND_DIRECTORY);
	DD_EXPECT_OK(t, sys_folder_path(SYS_FOLDER_HOME, storage, &folder, &error));
	DD_EXPECT(t, folder.len > 0);
	DD_EXPECT_OK(t, sys_folder_path(SYS_FOLDER_EXECUTABLE, storage, &exe_folder, &error));
	DD_EXPECT_OK(t, sys_path_info(exe_folder, &info, &error));
	DD_EXPECT(t, info.kind == SYS_KIND_DIRECTORY);
	DD_EXPECT_OK(t, sys_executable_path(exe_storage, &exe, &error));
	DD_EXPECT(t, exe.len > exe_folder.len && memcmp(exe.p, exe_folder.p, exe_folder.len) == 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 sys_folder_path(SYS_FOLDER_CURRENT, dd_slice_u8_make(storage_bytes, 1), &folder, &error));
}

static void file_volume_space(dd_test* t)
{
	st_path p;
	const dd_string file = st_path_in(t, &p, "volume.txt");
	uint64_t available = 0;
	uint64_t total = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, file, "space"))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_volume_space(sys_test_temp_folder(t), &available, &total, &error));
	DD_EXPECT(t, available > 0 && available <= total);
	DD_EXPECT_OK(t, sys_volume_space(file, &available, &total, &error));
	DD_EXPECT(t, available > 0 && available <= total);
}

static void file_volume_space_missing(dd_test* t)
{
	st_path p;
	uint64_t available = 0;
	uint64_t total = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_volume_space(st_path_in(t, &p, "no-such-folder/none.txt"), &available, &total, &error));
}

static void file_map(dd_test* t)
{
	enum
	{
		SIZE = 100000
	};
	st_path p;
	const dd_string path = st_path_in(t, &p, "mapped.bin");
	uint8_t* pattern = (uint8_t*)dd_alloc(t->alloc, SIZE);
	sys_file file;
	sys_mapping whole;
	sys_mapping part;
	dd_error error;
	bool written;
	if (!DD_EXPECT(t, pattern != NULL))
	{
		return;
	}
	memset(&error, 0, sizeof error);
	for (size_t i = 0; i < SIZE; ++i)
	{
		pattern[i] = (uint8_t)(i % 251);
	}
	written = st_write_new(t, path, dd_view_u8_make(pattern, SIZE));
	if (written && DD_EXPECT_OK(t, sys_file_open(path, st_open_read, &file, &error)))
	{
		if (DD_EXPECT_OK(t, sys_map_file(&file, 0, 0, &whole, &error)))
		{
			DD_EXPECT_EQ_U64(t, SIZE, whole.view.len);
			DD_EXPECT_BYTES(t, dd_view_u8_make(pattern, SIZE), whole.view);
			sys_map_prefetch(whole.view);
			sys_unmap(&whole);
			DD_EXPECT(t, whole.view.p == NULL && whole.base == 0);
		}
		if (DD_EXPECT_OK(t, sys_map_file(&file, 70001, 1000, &part, &error)))
		{
			DD_EXPECT_EQ_U64(t, 1000, part.view.len);
			DD_EXPECT_BYTES(t, dd_view_u8_make(pattern + 70001, 1000), part.view);
			sys_unmap(&part);
		}
		sys_file_close(&file);
	}
	dd_free(t->alloc, pattern, SIZE);
}

static void file_map_empty(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "empty.bin");
	sys_file file;
	sys_mapping none;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "") || !DD_EXPECT_OK(t, sys_file_open(path, st_open_read, &file, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_map_file(&file, 0, 0, &none, &error));
	DD_EXPECT_EQ_U64(t, 0, none.view.len);
	sys_unmap(&none);
	sys_file_close(&file);
}

static void file_map_trim(dd_test* t)
{
	enum
	{
		SIZE = 65536
	};
	st_path p;
	const dd_string path = st_path_in(t, &p, "trimmed.bin");
	uint8_t* pattern = (uint8_t*)dd_alloc(t->alloc, SIZE);
	sys_file file;
	sys_mapping mapped;
	dd_error error;
	if (!DD_EXPECT(t, pattern != NULL))
	{
		return;
	}
	memset(&error, 0, sizeof error);
	memset(pattern, 'q', SIZE);
	pattern[4097] = 'z';
	if (st_write_new(t, path, dd_view_u8_make(pattern, SIZE)) &&
	    DD_EXPECT_OK(t, sys_file_open(path, st_open_read, &file, &error)))
	{
		if (DD_EXPECT_OK(t, sys_map_file(&file, 0, 0, &mapped, &error)))
		{
			sys_map_trim(&mapped);
			DD_EXPECT_BYTES(t, dd_view_u8_make(pattern, SIZE), mapped.view);
			sys_unmap(&mapped);
		}
		sys_file_close(&file);
	}
	dd_free(t->alloc, pattern, SIZE);
}

static void file_sequential(dd_test* t)
{
	enum
	{
		SIZE = 20000
	};
	st_path p;
	const dd_string path = st_path_in(t, &p, "sequential.txt");
	uint8_t* text = (uint8_t*)dd_alloc(t->alloc, SIZE);
	uint8_t* back = (uint8_t*)dd_alloc(t->alloc, SIZE);
	sys_open_mode mode = st_open_read;
	sys_file file;
	uint64_t position = 1;
	size_t done = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	mode.sequential = true;
	if (DD_EXPECT(t, text != NULL && back != NULL))
	{
		memset(text, 'k', SIZE);
		if (st_write_new(t, path, dd_view_u8_make(text, SIZE)) &&
		    DD_EXPECT_OK(t, sys_file_open(path, mode, &file, &error)))
		{
			DD_EXPECT_OK(t, sys_file_position(&file, &position, &error));
			DD_EXPECT_EQ_U64(t, 0, position);
			DD_EXPECT_OK(t, sys_file_read_at(&file, 0, dd_slice_u8_make(back, SIZE), &done, &error));
			DD_EXPECT_EQ_U64(t, SIZE, done);
			DD_EXPECT_BYTES(t, dd_view_u8_make(text, SIZE), dd_view_u8_make(back, done));
			sys_file_close(&file);
		}
	}
	dd_free(t->alloc, text, SIZE);
	dd_free(t->alloc, back, SIZE);
}

static void file_long_paths(dd_test* t)
{
	uint8_t text[1024];
	uint8_t back[16];
	char name[81];
	const dd_string root = sys_test_temp_folder(t);
	size_t len = root.len;
	size_t first_len = 0;
	sys_file_info info;
	dd_error error;
	static const uint8_t bad[8] = {'b', 'a', 'd', 0, 'n', 'a', 'm', 'e'};
	if (root.len == 0 || root.len + 5 * 81 + 16 > sizeof text)
	{
		DD_EXPECT(t, root.len != 0);
		return;
	}
	memset(&error, 0, sizeof error);
	memcpy(text, root.p, root.len);
	// Each folder's name is 80 characters, so the path passes 260 characters on every system.
	for (int i = 0; i < 4; ++i)
	{
		memset(name, 'a' + i, 80);
		text[len] = '/';
		memcpy(text + len + 1, name, 80);
		len += 81;
		text[len] = 0;
		if (i == 0)
		{
			first_len = len;
		}
		if (!DD_EXPECT_OK(t, sys_dir_create(dd_string_make(text, len), &error)))
		{
			return;
		}
	}
	memcpy(text + len, "/deep.txt", 10);
	len += 9;
	DD_EXPECT(t, len > 300);
	if (st_write_text(t, dd_string_make(text, len), "deep"))
	{
		DD_EXPECT(t, st_eq(st_read_whole(t, dd_string_make(text, len), dd_slice_u8_make(back, sizeof back)), "deep"));
		DD_EXPECT_OK(t, sys_path_info(dd_string_make(text, len), &info, &error));
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_path_info(dd_string_make(bad, sizeof bad), &info, &error));
	DD_EXPECT_OK(t, sys_test_remove_tree(dd_string_make(text, first_len), t->alloc, &error));
}

static void file_delete_while_open(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "shared.txt");
	sys_file file;
	uint8_t buffer[16];
	size_t done = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "still here") || !DD_EXPECT_OK(t, sys_file_open(path, st_open_read, &file, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, sys_path_delete(path, &error));
	DD_EXPECT_OK(t, sys_file_read_at(&file, 0, dd_slice_u8_make(buffer, sizeof buffer), &done, &error));
	DD_EXPECT_EQ_U64(t, 10, done);
	sys_file_close(&file);
}

static void file_system_words(dd_test* t)
{
	st_path p;
	sys_file file;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_file_open(st_path_in(t, &p, "nothing-here.txt"), st_open_read, &file, &error));
	DD_EXPECT(t, strlen(error.text) > 0);
}

// ---- The whole file, and dd.h's reader and writer ----------------------------------------------------------------------

static void file_read_all(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "whole.txt");
	uint8_t buffer[32];
	size_t size = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "the whole file"))
	{
		return;
	}
	// An empty buffer asks for the size; a buffer too small reads nothing.
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_file_read_all(path, dd_slice_u8_make(NULL, 0), &size, &error));
	DD_EXPECT_EQ_U64(t, 14, size);
	memset(buffer, '#', sizeof buffer);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_file_read_all(path, dd_slice_u8_make(buffer, 13), &size, &error));
	DD_EXPECT_EQ_U64(t, 14, size);
	DD_EXPECT(t, buffer[0] == '#');
	DD_EXPECT_OK(t, sys_file_read_all(path, dd_slice_u8_make(buffer, 14), &size, &error));
	DD_EXPECT(t, st_eq(dd_view_u8_make(buffer, size), "the whole file"));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_file_read_all(st_path_in(t, &p, "absent.txt"), dd_slice_u8_make(buffer, sizeof buffer), &size,
	                                   &error));
}

static void file_reader_writer(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "through-dd.bin");
	sys_file file;
	dd_file_reader reader;
	dd_file_writer writer;
	uint8_t back[16];
	size_t done = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "") || !DD_EXPECT_OK(t, sys_file_open(path, st_open_write, &file, &error)))
	{
		return;
	}
	writer = sys_file_writer(&file);
	DD_EXPECT_OK(t, writer.write_at(writer.ctx, 0, st_bytes("0123456789")));
	DD_EXPECT_OK(t, writer.write_at(writer.ctx, 10, st_bytes("ab")));
	DD_EXPECT_OK(t, writer.resize(writer.ctx, 11));
	DD_EXPECT_OK(t, writer.flush(writer.ctx));
	reader = sys_file_reader(&file);
	DD_EXPECT_EQ_U64(t, 11, reader.size(reader.ctx));
	DD_EXPECT_OK(t, reader.read_at(reader.ctx, 4, dd_slice_u8_make(back, sizeof back), &done));
	DD_EXPECT(t, st_eq(dd_view_u8_make(back, done), "456789a"));
	sys_file_close(&file);
}

static void file_mapping_reader(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "mapped-reader.txt");
	sys_file file;
	sys_mapping mapping;
	dd_file_reader reader;
	uint8_t back[8];
	size_t done = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, path, "mapped bytes") || !DD_EXPECT_OK(t, sys_file_open(path, st_open_read, &file, &error)))
	{
		return;
	}
	if (DD_EXPECT_OK(t, sys_map_file(&file, 0, 0, &mapping, &error)))
	{
		reader = sys_mapping_reader(&mapping);
		DD_EXPECT_EQ_U64(t, 12, reader.size(reader.ctx));
		DD_EXPECT_OK(t, reader.read_at(reader.ctx, 7, dd_slice_u8_make(back, sizeof back), &done));
		DD_EXPECT(t, st_eq(dd_view_u8_make(back, done), "bytes"));
		DD_EXPECT_OK(t, reader.read_at(reader.ctx, 12, dd_slice_u8_make(back, sizeof back), &done));
		DD_EXPECT_EQ_U64(t, 0, done);
		sys_unmap(&mapping);
	}
	sys_file_close(&file);
}

static const dd_test_case file_cases[] = {
	{"create_exclusive", file_create_exclusive},
	{"open_failures", file_open_failures},
	{"lock", file_lock},
	{"offsets", file_offsets},
	{"set_size", file_set_size},
	{"info", file_info},
	{"attributes", file_attributes},
	{"times", file_times},
	{"replace", file_replace},
	{"delete", file_delete},
	{"folders", file_folders},
	{"listing", file_listing},
	{"system_folders", file_system_folders},
	{"volume_space", file_volume_space},
	{"volume_space_missing", file_volume_space_missing},
	{"map", file_map},
	{"map_empty", file_map_empty},
	{"map_trim", file_map_trim},
	{"sequential", file_sequential},
	{"long_paths", file_long_paths},
	{"delete_while_open", file_delete_while_open},
	{"system_words", file_system_words},
	{"read_all", file_read_all},
	{"reader_writer", file_reader_writer},
	{"mapping_reader", file_mapping_reader},
};

const dd_test_suite sys_file_suite = {"file", file_cases, sizeof file_cases / sizeof file_cases[0]};

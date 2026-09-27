// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Recycle Bin as the Trash tests find it on Windows: an item moved there is the $R and $I pair the bin keeps
// in the folder of the account, on the item's own drive, found by the original path its $I file records, and taken out
// again. Its platform suite holds the file rules of Windows' own: a name with a lone surrogate, which NTFS allows, lists
// as WTF-8 and opens and deletes by that name; and a path's state, however it is asked for, agrees with a handle's.
// Fenced: CMake builds it on Windows alone.

#include "files_tests.h"

#include <windows.h>

// The length of the server and share, or the prefix, at the start of a path (path_win.c). Declared here rather than in a
// header: only this test reaches it, since a test has no server to make a folder on.
size_t sys_path_share_root(dd_string path);

bool files_trash_prepare(dd_test* t)
{
	(void)t;
	return true;
}

// The original path a $I file records, from its version 1 or 2 layout, as ASCII into out; empty when it is not one, or
// holds what is not ASCII.
static dd_string files_recycled_original(dd_view_u8 bytes, dd_slice_u8 out)
{
	size_t n = 0;
	size_t units = 0;
	size_t at = 24;
	if (bytes.len < 28)
	{
		return dd_string_make(NULL, 0);
	}
	if (bytes.p[0] == 2)
	{
		units = (size_t)bytes.p[24] | ((size_t)bytes.p[25] << 8) | ((size_t)bytes.p[26] << 16) |
		        ((size_t)bytes.p[27] << 24);
		at = 28;
		if (at + units * 2 > bytes.len)
		{
			return dd_string_make(NULL, 0);
		}
	}
	else
	{
		units = (bytes.len - at) / 2;
	}
	for (size_t i = 0; i < units && n < out.len; ++i)
	{
		const uint32_t unit = (uint32_t)bytes.p[at + 2 * i] | ((uint32_t)bytes.p[at + 2 * i + 1] << 8);
		if (unit == 0)
		{
			break;
		}
		if (unit >= 0x80)
		{
			return dd_string_make(NULL, 0);
		}
		out.p[n++] = unit == '\\' ? (uint8_t)'/' : (uint8_t)unit;
	}
	return dd_string_make(out.p, n);
}

// Whether text ends with tail, with separators read alike.
static bool files_ends_with(dd_string text, dd_string tail)
{
	if (text.len < tail.len)
	{
		return false;
	}
	for (size_t i = 0; i < tail.len; ++i)
	{
		const uint8_t a = text.p[text.len - tail.len + i];
		const uint8_t b = tail.p[i];
		if ((a == '\\' ? '/' : a) != (b == '\\' ? '/' : b))
		{
			return false;
		}
	}
	return true;
}

static const dd_block* files_list(dd_test* t, dd_string folder)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* listing = NULL;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (sys_listing_list(folder, true, &scratch, &pack, &listing, NULL) != DD_OK)
	{
		listing = NULL;
	}
	dd_arena_free(&scratch);
	return listing;
}

// Looks in one account's folder of the bin for the $I file that records the item, and removes it with its $R file.
static bool files_take_from(dd_test* t, dd_string owner, dd_string tail)
{
	uint8_t info[4096];
	uint8_t recorded_text[1024];
	st_path ip;
	st_path rp;
	char r_name[256];
	size_t count = 0;
	bool found = false;
	const dd_block* items = files_list(t, owner);
	const sys_entry* entries = sys_listing_entries(items, &count);
	for (size_t j = 0; j < count && !found; ++j)
	{
		const dd_string name = sys_listing_name(items, &entries[j]);
		size_t size = 0;
		dd_string recorded;
		dd_string info_path;
		if (name.len < 3 || name.len > 200 || name.p[0] != '$' || name.p[1] != 'I')
		{
			continue;
		}
		(void)snprintf(r_name, sizeof r_name, "%.*s", (int)name.len, (const char*)name.p);
		info_path = st_join(t, &ip, owner, r_name);
		if (sys_file_read_all(info_path, dd_slice_u8_make(info, sizeof info), &size, NULL) != DD_OK)
		{
			continue;
		}
		recorded = files_recycled_original(dd_view_u8_make(info, size),
		                                   dd_slice_u8_make(recorded_text, sizeof recorded_text));
		if (recorded.len == 0 || !files_ends_with(recorded, tail))
		{
			continue;
		}
		found = true;
		(void)sys_path_delete(info_path, NULL);
		r_name[1] = 'R';
		(void)sys_path_delete(st_join(t, &rp, owner, r_name), NULL);
	}
	dd_block_free(items, t->alloc);
	return found;
}

bool files_trash_take(dd_test* t, dd_string item, const char* leaf)
{
	uint8_t bin_text[16];
	st_path op;
	size_t count = 0;
	size_t slash;
	bool found = false;
	dd_string tail;
	const dd_block* folders;
	const sys_entry* entries;
	(void)leaf;
	if (!DD_EXPECT(t, item.len > 3 && item.p[1] == ':'))
	{
		return false;
	}
	// Each drive has its own bin, on the drive the item was on. The bin records the long form of the path, which TEMP may
	// give in its short form: the run's folder and the item's name identify the item.
	memcpy(bin_text, item.p, 2);
	memcpy(bin_text + 2, "/$Recycle.Bin", 13);
	slash = item.len;
	while (slash > 0 && item.p[slash - 1] != '/' && item.p[slash - 1] != '\\')
	{
		--slash;
	}
	if (slash > 1)
	{
		--slash;
		while (slash > 0 && item.p[slash - 1] != '/' && item.p[slash - 1] != '\\')
		{
			--slash;
		}
	}
	tail = dd_string_make(item.p + (slash > 0 ? slash - 1 : 0), item.len - (slash > 0 ? slash - 1 : 0));
	folders = files_list(t, dd_string_make(bin_text, 15));
	entries = sys_listing_entries(folders, &count);
	for (size_t i = 0; i < count && !found; ++i)
	{
		const dd_string name = sys_listing_name(folders, &entries[i]);
		char owner_name[256];
		(void)snprintf(owner_name, sizeof owner_name, "%.*s", (int)name.len, (const char*)name.p);
		found = files_take_from(t, st_join(t, &op, dd_string_make(bin_text, 15), owner_name), tail);
	}
	dd_block_free(folders, t->alloc);
	return DD_EXPECT(t, found);
}

// A name holding U+D800 alone lists as its WTF-8 bytes, ED A0 80, and that name opens and deletes the file.
static void platform_lone_surrogate_name_round_trips(dd_test* t)
{
	st_path rp;
	st_path p;
	const dd_string root = st_dir(t, &rp, "surrogate");
	if (root.len == 0)
	{
		return;
	}
	wchar_t wide[1024];
	const int units = MultiByteToWideChar(CP_UTF8, 0, (LPCCH)root.p, (int)root.len, wide, 1000);
	if (!DD_EXPECT(t, units > 0))
	{
		return;
	}
	static const wchar_t leaf[] = {L'\\', L'a', 0xD800, L'b', L'.', L't', L'x', L't', 0};
	memcpy(wide + units, leaf, sizeof leaf);
	const HANDLE made = CreateFileW(wide, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
	if (!DD_EXPECT(t, made != INVALID_HANDLE_VALUE))
	{
		return;
	}
	DWORD wrote = 0;
	(void)WriteFile(made, "abc", 3, &wrote, NULL);
	CloseHandle(made);

	static const char name[] = "a\xED\xA0\x80"
							   "b.txt";
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* listing = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (DD_EXPECT_OK(t, sys_listing_list(root, true, &scratch, &pack, &listing, &error)))
	{
		const sys_entry* found = files_find(listing, name);
		DD_EXPECT(t, found != NULL && found->size == 3);
		dd_block_free(listing, t->alloc);
	}
	dd_arena_free(&scratch);

	const dd_string path = st_join(t, &p, root, name);
	sys_file file;
	const sys_open_mode read = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	if (DD_EXPECT_OK(t, sys_file_open(path, read, &file, &error)))
	{
		sys_file_close(&file);
	}
	DD_EXPECT_OK(t, sys_path_delete(path, &error));
	DD_EXPECT(t, GetFileAttributesW(wide) == INVALID_FILE_ATTRIBUTES);
	// A pair spelt as two lone surrogates is not WTF-8: it would be a second spelling of a name UTF-8 already has.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_file_open(st_join(t, &p, root, "\xED\xA0\x80\xED\xB0\x80"), read, &file, &error));
}

// A path's state, which asks GetFileInformationByName where Windows has it, holds what an open handle says of the file.
static void platform_state_agrees_with_a_handle(dd_test* t)
{
	st_path rp;
	st_path p;
	const dd_string root = st_dir(t, &rp, "state");
	if (root.len == 0 || !st_write_text(t, st_join(t, &p, root, "a.txt"), "abcde"))
	{
		return;
	}
	const dd_string path = st_join(t, &p, root, "a.txt");
	sys_path_state state;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_path_state_get(path, &state, &error)))
	{
		return;
	}
	wchar_t wide[1024];
	const int units = MultiByteToWideChar(CP_UTF8, 0, (LPCCH)path.p, (int)path.len, wide, 1023);
	wide[units > 0 ? units : 0] = 0;
	const HANDLE handle = CreateFileW(wide, FILE_READ_ATTRIBUTES,
	                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
	                                  FILE_FLAG_BACKUP_SEMANTICS, NULL);
	BY_HANDLE_FILE_INFORMATION info;
	memset(&info, 0, sizeof info);
	const bool got = handle != INVALID_HANDLE_VALUE && GetFileInformationByHandle(handle, &info);
	if (handle != INVALID_HANDLE_VALUE)
	{
		CloseHandle(handle);
	}
	if (!DD_EXPECT(t, got))
	{
		return;
	}
	DD_EXPECT(t, state.presence == SYS_PRESENCE_FOUND);
	DD_EXPECT(t, (state.flags & SYS_STATE_IDENTITY) != 0);
	DD_EXPECT_EQ_U64(t, 5, state.size);
	DD_EXPECT_EQ_U64(t, info.dwVolumeSerialNumber, state.volume);
	DD_EXPECT_EQ_U64(t, ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow, state.index);
	DD_EXPECT_OK(t, sys_path_state_get(st_join(t, &p, root, "missing.txt"), &state, &error));
	DD_EXPECT(t, state.presence == SYS_PRESENCE_NOT_FOUND);
}

// Making a chain of folders never tries to make the server, the share or the prefix a path starts with.
static void platform_chain_below_a_root(dd_test* t)
{
	static const struct
	{
		const char* path;
		size_t root;
	} cases[] = {
		{"C:\\a", 0},
		{"\\a", 0},
		{"\\\\server\\share\\a", 14},
		{"//server/share/a", 14},
		{"\\\\server\\share", 14},
		{"\\\\server", 8},
		{"\\\\?\\C:\\a", 4},
		{"\\\\?\\UNC\\server\\share\\a", 20},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		DD_EXPECT_EQ_U64(t, cases[i].root, sys_path_share_root(dd_string_cstr(cases[i].path)));
	}

	st_path rp;
	st_path p;
	uint8_t text[1024];
	const dd_string root = st_dir(t, &rp, "prefixed");
	const dd_string deep = st_join(t, &p, root, "a/b");
	if (root.len == 0 || deep.len == 0 || deep.len + 4 > sizeof text)
	{
		return;
	}
	memcpy(text, "\\\\?\\", 4);
	for (size_t i = 0; i < deep.len; ++i)
	{
		text[4 + i] = deep.p[i] == '/' ? (uint8_t)'\\' : deep.p[i];
	}
	DD_EXPECT_OK(t, sys_dir_create_chain(dd_string_make(text, deep.len + 4), NULL));
	DD_EXPECT(t, files_is_directory(deep));
}

// A subfolder that cannot be listed is left out of a summary and of a selection, which hold everything else.
static void platform_unreadable_subfolder_is_left_out(dd_test* t)
{
	st_path rp;
	st_path p;
	const dd_string root = files_make_tree(t, &rp, "unreadable");
	const dd_string deeper = st_join(t, &p, root, "sub/deeper");
	if (root.len == 0 || deeper.len == 0)
	{
		return;
	}
	wchar_t wide[1024];
	const int units = MultiByteToWideChar(CP_UTF8, 0, (LPCCH)deeper.p, (int)deeper.len, wide, 1023);
	wide[units > 0 ? units : 0] = 0;
	// Held with no sharing, the folder cannot be opened to be listed.
	const HANDLE held = CreateFileW(wide, FILE_LIST_DIRECTORY, 0, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS,
	                                NULL);
	if (!DD_EXPECT(t, held != INVALID_HANDLE_VALUE))
	{
		return;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* listing = NULL;
	DD_EXPECT(t, sys_listing_list(deeper, true, &scratch, &pack, &listing, NULL) != DD_OK);

	sys_summary summary;
	memset(&summary, 0, sizeof summary);
	DD_EXPECT_OK(t, sys_folder_summary(root, true, NULL, &scratch, &summary, NULL));
	DD_EXPECT_EQ_U64(t, 3, summary.files);

	pack = dd_pack_alloc(t->alloc);
	listing = NULL;
	if (DD_EXPECT_OK(t,
	                 sys_listing_select(root, dd_string_cstr("*"), true, true, NULL, &scratch, &pack, &listing, NULL)))
	{
		DD_EXPECT(t, files_find(listing, "a.txt") != NULL);
		dd_block_free(listing, t->alloc);
	}
	dd_arena_free(&scratch);
	CloseHandle(held);
}

static const dd_test_case platform_cases[] = {
	{"state_agrees_with_a_handle", platform_state_agrees_with_a_handle},
	{"lone_surrogate_name_round_trips", platform_lone_surrogate_name_round_trips},
	{"chain_below_a_root", platform_chain_below_a_root},
	{"unreadable_subfolder_is_left_out", platform_unreadable_subfolder_is_left_out},
};

const dd_test_suite files_platform_suite = {"platform", platform_cases,
                                            sizeof platform_cases / sizeof platform_cases[0]};

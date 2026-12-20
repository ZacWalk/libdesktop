// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Recycle Bin as the Trash tests find it on Windows: an item moved there is the $R and $I pair the bin keeps
// in the folder of the account, on the item's own drive, found by the original path its $I file records, and taken out
// again. Windows has no file rules of its own to test apart from the system, so its platform suite is empty. Fenced:
// CMake builds it on Windows alone.

#include "files_tests.h"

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

const dd_test_suite files_platform_suite = {"platform", NULL, 0};

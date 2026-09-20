// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system suite - the drives and the storage a path is on, the known folders, the shell's description of a
// file, and thumbnails. Thumbnails of a picture are made where the system decodes one (Windows through WIC, macOS through
// ImageIO) and answer "unsupported" where it does not (Linux has no provider in sys); the test holds each system to its
// own answer. The drives and the shell's description are packed blocks, tested into the caller's buffer as well.

#include "files_tests.h"

static void put32(uint8_t* at, uint32_t value)
{
	for (size_t i = 0; i < 4; ++i)
	{
		at[i] = (uint8_t)((value >> (8 * i)) & 0xFF);
	}
}

// A 24-bit bitmap of width by height pixels, each row padded to four bytes, with a gradient to decode, in storage: its
// bytes, or empty when storage cannot hold it.
static dd_view_u8 system_bitmap(uint32_t width, uint32_t height, dd_slice_u8 storage)
{
	const uint32_t row = (width * 3 + 3) & ~UINT32_C(3);
	const uint32_t pixels = row * height;
	const size_t size = 54 + (size_t)pixels;
	if (storage.len < size)
	{
		return dd_view_u8_make(NULL, 0);
	}
	memset(storage.p, 0, size);
	storage.p[0] = 'B';
	storage.p[1] = 'M';
	put32(storage.p + 2, (uint32_t)size);
	put32(storage.p + 10, 54);
	put32(storage.p + 14, 40);
	put32(storage.p + 18, width);
	put32(storage.p + 22, height);
	storage.p[26] = 1;
	storage.p[28] = 24;
	put32(storage.p + 34, pixels);
	for (uint32_t y = 0; y < height; ++y)
	{
		for (uint32_t x = 0; x < width; ++x)
		{
			uint8_t* at = storage.p + 54 + (size_t)y * row + (size_t)x * 3;
			at[0] = (uint8_t)(x * 255 / width);
			at[1] = (uint8_t)(y * 255 / height);
			at[2] = 128;
		}
	}
	return dd_view_u8_make(storage.p, size);
}

// Whether a drive is the volume the run's folder is on: its drive letter on Windows, the root elsewhere.
static bool system_run_drive(dd_string name, dd_string run_folder)
{
	if (files_on_windows())
	{
		return name.len == 3 && run_folder.len >= 3 && name.p[1] == ':' &&
		       (name.p[0] | 0x20) == (run_folder.p[0] | 0x20);
	}
	return name.len == 1 && name.p[0] == '/';
}

static void system_drives(dd_test* t)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* drives = NULL;
	const sys_drive* list;
	const dd_string run_folder = sys_test_temp_folder(t);
	size_t count = 0;
	bool found = false;
	bool named = true;
	bool typed = true;
	bool within = true;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!DD_EXPECT_OK(t, sys_drives_scan(&scratch, &pack, &drives, &error)))
	{
		dd_arena_free(&scratch);
		return;
	}
	dd_arena_free(&scratch);
	list = sys_drives_entries(drives, &count);
	DD_EXPECT(t, count > 0);
	for (size_t i = 0; i < count; ++i)
	{
		const dd_string name = dd_block_string(drives, list[i].name);
		named = named && name.len != 0;
		typed = typed && list[i].type <= SYS_DRIVE_DEVICE;
		within = within && list[i].available <= list[i].capacity && list[i].used <= list[i].capacity;
		if (!system_run_drive(name, run_folder))
		{
			continue;
		}
		found = true;
		DD_EXPECT(t, list[i].capacity > 0);
		if (files_on_windows())
		{
			DD_EXPECT(t, list[i].type == SYS_DRIVE_FIXED || list[i].type == SYS_DRIVE_REMOVABLE);
		}
		else
		{
			DD_EXPECT(t, list[i].type == SYS_DRIVE_FIXED);
			DD_EXPECT(t, dd_block_string(drives, list[i].file_system).len != 0);
		}
	}
	DD_EXPECT(t, named);
	DD_EXPECT(t, typed);
	DD_EXPECT(t, within);
	DD_EXPECT(t, found);
	dd_block_free(drives, t->alloc);
}

static void system_drives_into_buffer(dd_test* t)
{
	dd_arena scratch;
	uint64_t tiny[2];
	uint64_t* exact;
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)tiny, sizeof tiny));
	const dd_block* drives = NULL;
	size_t needed;
	size_t count = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_drives_scan(&scratch, &pack, &drives, &error));
	needed = pack.needed;
	DD_EXPECT(t, drives == NULL && needed > sizeof tiny);
	// A volume mounted between the two scans could change the size, which a test machine does not do.
	exact = (uint64_t*)dd_alloc(t->alloc, needed);
	if (DD_EXPECT(t, exact != NULL))
	{
		pack = dd_pack_into(dd_slice_u8_make((uint8_t*)exact, needed));
		if (DD_EXPECT_OK(t, sys_drives_scan(&scratch, &pack, &drives, &error)))
		{
			DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)exact, needed), SYS_DRIVES_MAGIC,
			                            SYS_DRIVES_VERSION) == drives);
			DD_EXPECT(t, sys_drives_entries(drives, &count) != NULL && count > 0);
		}
		dd_free(t->alloc, exact, needed);
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_drives_scan(NULL, &pack, &drives, &error));
	dd_arena_free(&scratch);
}

static void system_storage(dd_test* t)
{
	st_path p;
	dd_arena scratch;
	sys_storage storage;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_OK(t, sys_storage_of(sys_test_temp_folder(t), &scratch, &storage, &error));
	DD_EXPECT(t, !storage.network);
	DD_EXPECT(t, storage.type != SYS_DRIVE_REMOTE);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_storage_of(st_path_in(t, &p, "no_such_volume_path"), &scratch, &storage, &error));
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
}

static void system_known_folders(dd_test* t)
{
	static const sys_known_folder folders[] = {
		SYS_KNOWN_HOME,
		SYS_KNOWN_DESKTOP,
		SYS_KNOWN_DOCUMENTS,
		SYS_KNOWN_DOWNLOADS,
		SYS_KNOWN_MUSIC,
		SYS_KNOWN_PICTURES,
		SYS_KNOWN_VIDEO,
		SYS_KNOWN_ROAMING_APP_DATA,
		SYS_KNOWN_ONEDRIVE_PICTURES,
		SYS_KNOWN_ONEDRIVE_VIDEO,
		SYS_KNOWN_ONEDRIVE_MUSIC,
		SYS_KNOWN_ONEDRIVE_CAMERA_ROLL,
	};
	uint8_t storage[4096];
	uint8_t tiny[2];
	dd_string home = {NULL, 0};
	bool absolute = true;
	bool answered = true;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, sys_known_folder_path(SYS_KNOWN_HOME, dd_slice_u8_make(storage, sizeof storage), &home, &error));
	DD_EXPECT(t, home.len > 0 && files_is_directory(home));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 sys_known_folder_path(SYS_KNOWN_HOME, dd_slice_u8_make(tiny, sizeof tiny), &home, &error));
	for (size_t i = 0; i < sizeof folders / sizeof folders[0]; ++i)
	{
		dd_string path = {NULL, 0};
		answered = answered &&
		           sys_known_folder_path(folders[i], dd_slice_u8_make(storage, sizeof storage), &path, &error) == DD_OK;
		// A named folder is absolute; one that is not set up on this system is empty, and need not exist.
		if (path.len != 0)
		{
			absolute = absolute && (path.p[0] == '/' || (path.len > 2 && path.p[1] == ':'));
		}
	}
	DD_EXPECT(t, answered);
	DD_EXPECT(t, absolute);
}

// The shell's description of path with the test's memory, or null with the status in *status.
static const dd_block* system_shell(dd_test* t, dd_string path, dd_status* status)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* props = NULL;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	*status = sys_shell_properties(path, &scratch, &pack, &props, NULL);
	dd_arena_free(&scratch);
	return *status == DD_OK ? props : NULL;
}

static void system_shell_properties(dd_test* t)
{
	st_path tp;
	st_path fp;
	st_path mp;
	const dd_string text = st_path_in(t, &tp, "described.txt");
	const dd_string folder = st_path_in(t, &fp, "described_folder");
	// macOS names a file's kind from Spotlight's index, which does not cover the temporary folder: there it may be empty.
	const bool kind_known = sys_environment_facts_now().family != SYS_FAMILY_MAC;
	const dd_block* props;
	dd_status status;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, text, "described") || !DD_EXPECT_OK(t, sys_dir_create(folder, &error)))
	{
		return;
	}
	props = system_shell(t, text, &status);
	if (DD_EXPECT_OK(t, status))
	{
		DD_EXPECT(t, !kind_known || sys_shell_type_name(props).len != 0);
		DD_EXPECT_EQ_U64(t, 0, sys_shell_title(props).len);
		DD_EXPECT_EQ_U64(t, 0, sys_shell_rating(props));
		DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)props, props->size), SYS_SHELL_MAGIC,
		                            SYS_SHELL_VERSION) == props);
		dd_block_free(props, t->alloc);
	}
	props = system_shell(t, folder, &status);
	if (DD_EXPECT_OK(t, status))
	{
		DD_EXPECT(t, !kind_known || sys_shell_type_name(props).len != 0);
		dd_block_free(props, t->alloc);
	}
	DD_EXPECT(t, system_shell(t, st_path_in(t, &mp, "described_missing.txt"), &status) == NULL);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, status);
	// A block of another kind describes nothing.
	DD_EXPECT_EQ_U64(t, 0, sys_shell_type_name(NULL).len);
}

static void system_thumbnail(dd_test* t)
{
	enum
	{
		BITMAP = 54 + 64 * 3 * 32
	};
	st_path pp;
	const dd_string picture = st_path_in(t, &pp, "picture.bmp");
	uint8_t bitmap[BITMAP];
	uint8_t pixels[16 * 16 * 4];
	const sys_os_family family = (sys_os_family)sys_environment_facts_now().family;
	sys_thumbnail_options options;
	sys_thumbnail_options bad;
	sys_thumbnail_info info;
	sys_thumbnail_info small;
	dd_error error;
	memset(&options, 0, sizeof options);
	memset(&bad, 0, sizeof bad);
	memset(&info, 0, sizeof info);
	memset(&small, 0, sizeof small);
	memset(&error, 0, sizeof error);
	if (!st_write_new(t, picture, system_bitmap(64, 32, dd_slice_u8_make(bitmap, sizeof bitmap))))
	{
		return;
	}
	options.max_width = 16;
	options.max_height = 16;
	if (family == SYS_FAMILY_WINDOWS || family == SYS_FAMILY_MAC)
	{
		DD_EXPECT_OK(t, sys_thumbnail_file(picture, &options, NULL, dd_slice_u8_make(pixels, sizeof pixels), &info,
		                                   &error));
		// The thumbnail fits the box and keeps the aspect.
		DD_EXPECT_EQ_U64(t, 16, info.width);
		DD_EXPECT_EQ_U64(t, 8, info.height);
		DD_EXPECT_EQ_U64(t, 64, info.source_width);
		DD_EXPECT_EQ_U64(t, 32, info.source_height);
		DD_EXPECT(t, info.source == SYS_THUMBNAIL_IMAGE);
		DD_EXPECT(t, !info.cancelled);
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 sys_thumbnail_file(picture, &options, NULL, dd_slice_u8_make(NULL, 0), &small, &error));
		// The size the caller needs is reported.
		DD_EXPECT_EQ_U64(t, 8, small.height);
	}
	else
	{
		// Linux has no thumbnail provider.
		DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
		                 sys_thumbnail_file(picture, &options, NULL, dd_slice_u8_make(pixels, sizeof pixels), &info,
		                                    &error));
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_thumbnail_file(picture, &bad, NULL, dd_slice_u8_make(pixels, sizeof pixels), &info, &error));
}

static void system_thumbnail_compound(dd_test* t)
{
	enum
	{
		PIXELS = 32 * 32 * 4
	};
	uint8_t* pixels = (uint8_t*)dd_alloc(t->alloc, PIXELS);
	sys_thumbnail_options options;
	sys_thumbnail_info info;
	dd_error error;
	if (!DD_EXPECT(t, pixels != NULL))
	{
		return;
	}
	memset(&options, 0, sizeof options);
	memset(&info, 0, sizeof info);
	memset(&error, 0, sizeof error);
	options.max_width = 32;
	options.max_height = 32;
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED,
	                 sys_thumbnail_compound(st_bytes("not a compound document at all"), &options, NULL,
	                                        dd_slice_u8_make(pixels, PIXELS), &info, &error));
	DD_EXPECT(t, info.source == SYS_THUMBNAIL_NONE);
	dd_free(t->alloc, pixels, PIXELS);
}

static void system_thumbnail_shell_size(dd_test* t)
{
	if (sys_environment_facts_now().family != SYS_FAMILY_WINDOWS)
	{
		dd_test_skip(t, "Only Windows uses a shell thumbnail factory.");
		return;
	}
	st_path p;
	const dd_string path = st_path_in(t, &p, "plain.txt");
	uint8_t pixels[4];
	sys_thumbnail_info info;
	sys_thumbnail_options options = {.max_width = UINT32_C(2147483648), .max_height = 1, .shell = true};
	if (st_write_new(t, path, st_bytes("plain text")))
	{
		DD_EXPECT_STATUS(t, DD_TOO_LARGE,
		                 sys_thumbnail_file(path, &options, NULL, dd_slice_u8_make(pixels, sizeof pixels), &info,
		                                    NULL));
	}
}

static const dd_test_case system_cases[] = {
	{"drives", system_drives},
	{"drives_into_buffer", system_drives_into_buffer},
	{"storage", system_storage},
	{"known_folders", system_known_folders},
	{"shell_properties", system_shell_properties},
	{"thumbnail", system_thumbnail},
	{"thumbnail_compound", system_thumbnail_compound},
	{"thumbnail_shell_size", system_thumbnail_shell_size},
};

const dd_test_suite files_system_suite = {"system", system_cases, sizeof system_cases / sizeof system_cases[0]};

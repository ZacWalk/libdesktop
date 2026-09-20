// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the shapes of sys's results - a packed result into the caller's buffer, refused with the size it needs, from
// the caller's allocator, and copied and checked; every allocation a call makes refused in turn; a listing read in
// batches into the caller's arrays; and a path's identity compared in scratch.

#include "sys_process_tests.h"

// A folder of five files, a.txt to e.txt, for the listings.
static dd_string result_folder(dd_test* t, st_path* folder_path)
{
	static const char* const names[] = {"a.txt", "b.txt", "c.txt", "d.txt", "e.txt"};
	const dd_string folder = st_dir(t, folder_path, "results");
	st_path p;
	for (size_t i = 0; folder.len != 0 && i < sizeof names / sizeof names[0]; ++i)
	{
		if (!st_write_text(t, st_join(t, &p, folder, names[i]), names[i]))
		{
			return dd_string_make(NULL, 0);
		}
	}
	return folder;
}

static void result_dir_list_into_buffer(dd_test* t)
{
	st_path fp;
	const dd_string folder = result_folder(t, &fp);
	uint64_t buffer[1024];
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)buffer, sizeof buffer));
	const dd_block* listing = NULL;
	dd_arena scratch;
	size_t count = 0;
	dd_error error;
	if (folder.len == 0)
	{
		return;
	}
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_listing_list(folder, true, &scratch, &pack, &listing, &error)))
	{
		DD_EXPECT(t, !pack.allocated);
		DD_EXPECT(t, (const void*)listing == (const void*)buffer);
		DD_EXPECT_EQ_U64(t, pack.needed, listing->size);
		DD_EXPECT(t, sys_listing_entries(listing, &count) != NULL);
		DD_EXPECT_EQ_U64(t, 5, count);
	}
	dd_arena_free(&scratch);
}

static void result_dir_list_too_small(dd_test* t)
{
	st_path fp;
	const dd_string folder = result_folder(t, &fp);
	uint64_t tiny[2];
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)tiny, sizeof tiny));
	const dd_block* listing = NULL;
	dd_arena scratch;
	uint8_t* exact;
	size_t needed;
	size_t count = 0;
	dd_error error;
	if (folder.len == 0)
	{
		return;
	}
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_listing_list(folder, true, &scratch, &pack, &listing, &error));
	DD_EXPECT(t, listing == NULL);
	needed = pack.needed;
	DD_EXPECT(t, needed > sizeof tiny);
	// A buffer of the size it said is enough.
	exact = (uint8_t*)dd_alloc(t->alloc, needed);
	if (DD_EXPECT(t, exact != NULL))
	{
		pack = dd_pack_into(dd_slice_u8_make(exact, needed));
		if (DD_EXPECT_OK(t, sys_listing_list(folder, true, &scratch, &pack, &listing, &error)))
		{
			DD_EXPECT(t, (const void*)listing == (const void*)exact);
			DD_EXPECT(t, sys_listing_entries(listing, &count) != NULL && count == 5);
		}
		dd_free(t->alloc, exact, needed);
	}
	dd_arena_free(&scratch);
}

static void result_dir_list_copy(dd_test* t)
{
	st_path fp;
	const dd_string folder = result_folder(t, &fp);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* listing = NULL;
	const dd_block* checked;
	const sys_entry* records;
	dd_arena scratch;
	uint64_t* copy;
	size_t words;
	size_t count = 0;
	size_t copied = 0;
	dd_error error;
	if (folder.len == 0)
	{
		return;
	}
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!DD_EXPECT_OK(t, sys_listing_list(folder, true, &scratch, &pack, &listing, &error)))
	{
		dd_arena_free(&scratch);
		return;
	}
	dd_arena_free(&scratch);
	DD_EXPECT(t, pack.allocated);
	(void)sys_listing_entries(listing, &count);
	// The block holds refs and no pointers: a copy made at an 8-byte boundary, as one read back from a cache is, answers
	// the same once it is checked.
	words = (listing->size + 7) / 8;
	copy = (uint64_t*)dd_alloc(t->alloc, words * 8);
	if (DD_EXPECT(t, copy != NULL))
	{
		memcpy(copy, listing, listing->size);
		checked = dd_block_check(dd_view_u8_make((const uint8_t*)copy, listing->size), SYS_LISTING_MAGIC,
		                         SYS_LISTING_VERSION);
		DD_EXPECT(t, checked != NULL);
		records = sys_listing_entries(checked, &copied);
		DD_EXPECT_EQ_U64(t, count, copied);
		DD_EXPECT(t, records != NULL && sys_listing_name(checked, &records[0]).len == 5);
		DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)copy, listing->size), SYS_LISTING_MAGIC,
		                            SYS_LISTING_VERSION + 1) == NULL);
		dd_free(t->alloc, copy, words * 8);
	}
	// Another kind of block is no listing.
	DD_EXPECT(t, sys_environment_vars(listing, &copied) == NULL && copied == 0);
	dd_block_free(listing, t->alloc);
}

typedef struct result_list_call
{
	dd_string folder;
} result_list_call;

static dd_status result_list_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const result_list_call* call = (const result_list_call*)ctx;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const dd_block* listing = NULL;
	size_t count = 0;
	dd_status status;
	dd_arena_init_growable(&scratch, alloc, 256);
	status = sys_listing_list(call->folder, true, &scratch, &pack, &listing, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		(void)sys_listing_entries(listing, &count);
		DD_EXPECT_EQ_U64(t, 5, count);
		dd_block_free(listing, alloc);
	}
	return status;
}

static void result_dir_list_refused(dd_test* t)
{
	st_path fp;
	result_list_call call;
	call.folder = result_folder(t, &fp);
	if (call.folder.len != 0)
	{
		dd_test_refuse_each(t, result_list_once, &call);
	}
}

static void result_dir_batches(dd_test* t)
{
	st_path fp;
	const dd_string folder = result_folder(t, &fp);
	sys_dir_iter it;
	sys_dir_entry entries[2];
	const sys_dir_entries out = {entries, 2};
	uint8_t names[64];
	uint8_t tiny[3];
	size_t count = 9;
	size_t total = 0;
	size_t calls = 0;
	dd_error error;
	if (folder.len == 0)
	{
		return;
	}
	memset(&it, 0, sizeof it);
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_dir_open(folder, &it, &error)))
	{
		return;
	}
	// Names that do not fit leave the entry for the next call: "a.txt" and its terminator take six bytes.
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_dir_next(&it, out, dd_slice_u8_make(tiny, sizeof tiny), &count, &error));
	DD_EXPECT_EQ_U64(t, 0, count);
	for (;;)
	{
		if (!DD_EXPECT_OK(t, sys_dir_next(&it, out, dd_slice_u8_make(names, sizeof names), &count, &error)) ||
		    count == 0)
		{
			break;
		}
		if (!DD_EXPECT(t, count <= 2))
		{
			break;
		}
		for (size_t i = 0; i < count; ++i)
		{
			DD_EXPECT_EQ_U64(t, 5, entries[i].name.len);
			DD_EXPECT(t, entries[i].name.p[entries[i].name.len] == 0);
			DD_EXPECT_EQ_U64(t, 5, entries[i].info.size);
		}
		total += count;
		calls += 1;
	}
	sys_dir_close(&it);
	DD_EXPECT_EQ_U64(t, 5, total);
	DD_EXPECT(t, calls >= 3);
	// A closed listing is zeroed.
	DD_EXPECT(t, it.native == 0);
}

static void result_environment_into_buffer(dd_test* t)
{
	uint64_t tiny[3];
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)tiny, sizeof tiny));
	const dd_block* block = NULL;
	dd_arena scratch;
	uint8_t* exact;
	size_t needed;
	size_t count = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_environment(&scratch, &pack, &block, &error));
	needed = pack.needed;
	DD_EXPECT(t, block == NULL && needed > sizeof tiny);
	// The environment may change between the two calls only if this program changes it, which it does not.
	exact = (uint8_t*)dd_alloc(t->alloc, needed);
	if (DD_EXPECT(t, exact != NULL))
	{
		pack = dd_pack_into(dd_slice_u8_make(exact, needed));
		if (DD_EXPECT_OK(t, sys_environment(&scratch, &pack, &block, &error)))
		{
			DD_EXPECT(t, !pack.allocated && (const void*)block == (const void*)exact);
			DD_EXPECT(t, sys_environment_vars(block, &count) != NULL && count > 0);
		}
		dd_free(t->alloc, exact, needed);
	}
	dd_arena_free(&scratch);
}

static dd_status result_environment_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const dd_block* block = NULL;
	dd_status status;
	(void)t;
	(void)ctx;
	dd_arena_init_growable(&scratch, alloc, 512);
	status = sys_environment(&scratch, &pack, &block, NULL);
	dd_arena_free(&scratch);
	dd_block_free(block, alloc);
	return status;
}

static void result_environment_refused(dd_test* t)
{
	dd_test_refuse_each(t, result_environment_once, NULL);
}

static void result_capture_into_buffer(dd_test* t)
{
	static const char* const words[] = {"echo"};
	proc_command command;
	const sys_process_options options = proc_options(t, &command, words, 1);
	uint64_t buffer[64];
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)buffer, 16));
	const dd_block* result = NULL;
	dd_arena scratch;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 sys_process_capture(options, st_bytes("into a buffer"), SYS_WAIT_INFINITE, &scratch, &pack,
	                                     &result, &error));
	DD_EXPECT(t, result == NULL && pack.needed > 16 && pack.needed <= sizeof buffer);
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)buffer, sizeof buffer));
	if (DD_EXPECT_OK(t, sys_process_capture(options, st_bytes("into a buffer"), SYS_WAIT_INFINITE, &scratch, &pack,
	                                        &result, &error)))
	{
		DD_EXPECT(t, (const void*)result == (const void*)buffer);
		DD_EXPECT(t, st_eq(sys_capture_out(result), "into a buffer"));
		DD_EXPECT_EQ_U64(t, 7, sys_capture_exit_code(result));
		DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)buffer, result->size), SYS_CAPTURE_MAGIC,
		                            SYS_CAPTURE_VERSION) == result);
	}
	dd_arena_free(&scratch);
}

typedef struct result_capture_call
{
	sys_process_options options;
} result_capture_call;

static dd_status result_capture_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const result_capture_call* call = (const result_capture_call*)ctx;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const dd_block* result = NULL;
	dd_status status;
	dd_arena_init_growable(&scratch, alloc, 0);
	status = sys_process_capture(call->options, st_bytes("hello"), SYS_WAIT_INFINITE, &scratch, &pack, &result, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		DD_EXPECT(t, st_eq(sys_capture_out(result), "hello"));
		dd_block_free(result, alloc);
	}
	return status;
}

static void result_capture_refused(dd_test* t)
{
	static const char* const words[] = {"echo"};
	proc_command command;
	result_capture_call call;
	call.options = proc_options(t, &command, words, 1);
	dd_test_refuse_each(t, result_capture_once, &call);
}

static void result_path_contains(dd_test* t)
{
	dd_arena scratch;
	bool contains = false;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_OK(t, sys_path_contains(dd_string_cstr("/photos"), dd_string_cstr("/photos/2024/a.jpg"), &scratch,
	                                  &contains));
	DD_EXPECT(t, contains);
	DD_EXPECT_OK(t, sys_path_contains(dd_string_cstr("/photos"), dd_string_cstr("/photos"), &scratch, &contains));
	DD_EXPECT(t, contains);
	// "/photo" does not contain "/photos": the folder is matched by whole names.
	DD_EXPECT_OK(t, sys_path_contains(dd_string_cstr("/photo"), dd_string_cstr("/photos/a.jpg"), &scratch, &contains));
	DD_EXPECT(t, !contains);
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_path_contains(dd_string_cstr("/a"), dd_string_cstr("/a/b"), NULL, &contains));
	dd_arena_free(&scratch);
}

static const dd_test_case result_cases[] = {
	{"dir_list_into_buffer", result_dir_list_into_buffer},
	{"dir_list_too_small", result_dir_list_too_small},
	{"dir_list_copy", result_dir_list_copy},
	{"dir_list_refused", result_dir_list_refused},
	{"dir_batches", result_dir_batches},
	{"environment_into_buffer", result_environment_into_buffer},
	{"environment_refused", result_environment_refused},
	{"capture_into_buffer", result_capture_into_buffer},
	{"capture_refused", result_capture_refused},
	{"path_contains", result_path_contains},
};

const dd_test_suite sys_result_suite = {"result", result_cases, sizeof result_cases / sizeof result_cases[0]};

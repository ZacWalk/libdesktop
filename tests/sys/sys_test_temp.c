// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the run's folder for C tests (sys_test_temp.h), over sys's files and folders. Its own memory - the walks that
// remove a tree - comes from sys's heap allocator, so a test's tally counts only what the test itself asked for.

#include "sys_test_temp.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	SYS_TEST_PATH_MAX = 4096,
	SYS_TEST_PREFIX_MAX = 128,
	SYS_TEST_BATCH = 16,
	SYS_TEST_NAMES = 4 * 1024,
	SYS_TEST_ATTEMPTS = 100,
	SYS_TEST_CHUNK = 64 * 1024
};

// A run's folder this old is one a killed run left: a day, in sys's time unit of 100 nanoseconds.
static const int64_t SYS_TEST_ABANDONED_TICKS = INT64_C(24) * 60 * 60 * 10000000;

static char g_prefix[SYS_TEST_PREFIX_MAX] = "libdesktop";
static uint8_t g_folder[SYS_TEST_PATH_MAX];
static size_t g_folder_len;
static bool g_made;
static bool g_refused; // the folder could not be made: every later ask fails at once
static uint32_t g_seq;

// ---- Removing a tree -----------------------------------------------------------------------------------------------

// A folder the walk has reached, and whether its entries have been taken: a listed folder is removed once every folder
// above it on the stack is gone.
typedef struct sys_test_node
{
	dd_string path;
	bool listed;
} sys_test_node;

typedef struct sys_test_walk
{
	dd_arena arena; // the paths and the stack, given back when the walk ends
	sys_test_node* stack;
	size_t depth;
	size_t cap;
} sys_test_walk;

static bool sys_test_push(sys_test_walk* w, dd_string path)
{
	if (w->depth == w->cap)
	{
		const size_t grown = w->cap == 0 ? 16 : w->cap * 2;
		sys_test_node* bigger = (sys_test_node*)dd_arena_grow(&w->arena, w->stack, w->cap * sizeof(sys_test_node),
		                                                      grown * sizeof(sys_test_node), _Alignof(sys_test_node));
		if (bigger == NULL)
		{
			return false;
		}
		w->stack = bigger;
		w->cap = grown;
	}
	w->stack[w->depth].path = path;
	w->stack[w->depth].listed = false;
	w->depth += 1;
	return true;
}

// folder and name joined with '/', NUL-terminated in arena; empty when the arena refuses it.
static dd_string sys_test_join(dd_arena* arena, dd_string folder, dd_string name)
{
	const size_t total = folder.len + 1 + name.len;
	uint8_t* p = (uint8_t*)dd_arena_alloc_uninit(arena, total + 1, 1);
	if (p == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	if (folder.len != 0)
	{
		memcpy(p, folder.p, folder.len);
	}
	p[folder.len] = '/';
	if (name.len != 0)
	{
		memcpy(p + folder.len + 1, name.p, name.len);
	}
	p[total] = 0;
	return dd_string_make(p, total);
}

// Deletes what is not a folder: a read-only file is made writable first, and a link to a folder, which Windows removes as
// a folder, is removed as one.
static dd_status sys_test_delete(dd_string path, dd_error* error)
{
	dd_status status = sys_path_delete(path, error);
	if (status == DD_ACCESS_DENIED && sys_path_set_attributes(path, 0, NULL) == DD_OK)
	{
		status = sys_path_delete(path, error);
	}
	if (status == DD_IS_DIRECTORY)
	{
		status = sys_dir_remove(path, error);
	}
	return status == DD_NOT_FOUND ? DD_OK : status;
}

// Takes a folder's entries: its folders are pushed to be walked, and everything else is deleted once the listing is
// closed, so nothing is deleted while the system lists the folder.
static dd_status sys_test_take_folder(sys_test_walk* w, dd_string folder, dd_error* error)
{
	sys_dir_iter it;
	sys_dir_entry entries[SYS_TEST_BATCH];
	uint8_t names[SYS_TEST_NAMES];
	dd_string* files = NULL;
	size_t file_count = 0;
	size_t file_cap = 0;
	dd_status status;
	memset(&it, 0, sizeof it);
	status = sys_dir_open(folder, &it, error);
	if (status == DD_NOT_FOUND)
	{
		return DD_OK;
	}
	while (status == DD_OK)
	{
		size_t count = 0;
		const sys_dir_entries out = {entries, SYS_TEST_BATCH};
		status = sys_dir_next(&it, out, dd_slice_u8_make(names, sizeof names), &count, error);
		if (status != DD_OK || count == 0)
		{
			break;
		}
		for (size_t i = 0; status == DD_OK && i < count; ++i)
		{
			const dd_string child = sys_test_join(&w->arena, folder, entries[i].name);
			if (w->arena.failed)
			{
				status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("the walk's memory was refused"));
			}
			else if (entries[i].info.kind == SYS_KIND_DIRECTORY)
			{
				if (!sys_test_push(w, child))
				{
					status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("the walk's memory was refused"));
				}
			}
			else
			{
				if (file_count == file_cap)
				{
					const size_t grown = file_cap == 0 ? 16 : file_cap * 2;
					dd_string* bigger = (dd_string*)dd_arena_grow(&w->arena, files, file_cap * sizeof(dd_string),
					                                              grown * sizeof(dd_string), _Alignof(dd_string));
					if (bigger == NULL)
					{
						status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("the walk's memory was refused"));
						break;
					}
					files = bigger;
					file_cap = grown;
				}
				files[file_count++] = child;
			}
		}
	}
	sys_dir_close(&it);
	for (size_t i = 0; status == DD_OK && i < file_count; ++i)
	{
		status = sys_test_delete(files[i], error);
	}
	return status;
}

dd_status sys_test_remove_tree(dd_string path, const dd_allocator* alloc, dd_error* error)
{
	sys_file_info info;
	sys_test_walk w;
	dd_status status = sys_path_info(path, &info, error);
	if (status == DD_NOT_FOUND)
	{
		return DD_OK;
	}
	if (status != DD_OK)
	{
		return status;
	}
	if (info.kind != SYS_KIND_DIRECTORY)
	{
		return sys_test_delete(path, error);
	}
	memset(&w, 0, sizeof w);
	dd_arena_init_growable(&w.arena, alloc, SYS_TEST_CHUNK);
	if (!sys_test_push(&w, path))
	{
		status = dd_fail(error, DD_NO_MEMORY, dd_string_cstr("the walk's memory was refused"));
	}
	while (status == DD_OK && w.depth != 0)
	{
		const size_t top = w.depth - 1;
		const dd_string folder = w.stack[top].path;
		if (!w.stack[top].listed)
		{
			w.stack[top].listed = true;
			status = sys_test_take_folder(&w, folder, error);
		}
		else
		{
			status = sys_dir_remove(folder, error);
			if (status == DD_NOT_FOUND)
			{
				status = DD_OK;
			}
			w.depth -= 1;
		}
	}
	dd_arena_free(&w.arena);
	return status;
}

// ---- The run's folder ----------------------------------------------------------------------------------------------

// Whether name is a run's folder of the prefix's: lead ("<prefix>-test-"), then digits, '-' and digits. Nothing else in
// the temporary folder is a run's, however its name begins.
static bool sys_test_is_run_folder(dd_string name, dd_string lead)
{
	size_t at;
	size_t digits = 0;
	if (name.len <= lead.len || memcmp(name.p, lead.p, lead.len) != 0)
	{
		return false;
	}
	at = lead.len;
	while (at < name.len && name.p[at] >= '0' && name.p[at] <= '9')
	{
		++at;
		++digits;
	}
	if (digits == 0 || at >= name.len || name.p[at] != '-')
	{
		return false;
	}
	++at;
	digits = 0;
	while (at < name.len && name.p[at] >= '0' && name.p[at] <= '9')
	{
		++at;
		++digits;
	}
	return digits != 0 && at == name.len;
}

// Removes the run folders of the prefix's that were last written a day ago or more: those of runs that were killed.
// They are listed first and removed once the listing is closed.
static void sys_test_remove_abandoned(dd_string temp, dd_string lead)
{
	dd_arena arena;
	sys_dir_iter it;
	sys_dir_entry entries[SYS_TEST_BATCH];
	uint8_t names[SYS_TEST_NAMES];
	dd_string* found = NULL;
	size_t found_count = 0;
	size_t found_cap = 0;
	const int64_t now = sys_utc_now();
	memset(&it, 0, sizeof it);
	dd_arena_init_growable(&arena, sys_heap_allocator(), SYS_TEST_CHUNK);
	if (sys_dir_open(temp, &it, NULL) == DD_OK)
	{
		for (;;)
		{
			size_t count = 0;
			const sys_dir_entries out = {entries, SYS_TEST_BATCH};
			if (sys_dir_next(&it, out, dd_slice_u8_make(names, sizeof names), &count, NULL) != DD_OK || count == 0)
			{
				break;
			}
			for (size_t i = 0; i < count; ++i)
			{
				const sys_file_info* info = &entries[i].info;
				dd_string* bigger;
				if (info->kind != SYS_KIND_DIRECTORY || !sys_test_is_run_folder(entries[i].name, lead) ||
				    info->modified == SYS_TIME_UNSET || now - info->modified < SYS_TEST_ABANDONED_TICKS)
				{
					continue;
				}
				if (found_count == found_cap)
				{
					const size_t grown = found_cap == 0 ? 8 : found_cap * 2;
					bigger = (dd_string*)dd_arena_grow(&arena, found, found_cap * sizeof(dd_string),
					                                   grown * sizeof(dd_string), _Alignof(dd_string));
					if (bigger == NULL)
					{
						break;
					}
					found = bigger;
					found_cap = grown;
				}
				found[found_count] = sys_test_join(&arena, temp, entries[i].name);
				if (!arena.failed)
				{
					found_count += 1;
				}
			}
		}
		sys_dir_close(&it);
	}
	for (size_t i = 0; i < found_count; ++i)
	{
		(void)sys_test_remove_tree(found[i], sys_heap_allocator(), NULL);
	}
	dd_arena_free(&arena);
}

// Makes the run's folder, <prefix>-test-<microseconds>-<attempt>, in the temporary folder, once the folders killed runs
// left are removed. A name that is taken - by a run started in the same microsecond - is tried again with the next attempt.
static bool sys_test_make_folder(void)
{
	uint8_t temp_text[SYS_TEST_PATH_MAX];
	char lead[SYS_TEST_PREFIX_MAX + 8];
	dd_string temp = {NULL, 0};
	int64_t micro;
	const int made = snprintf(lead, sizeof lead, "%s-test-", g_prefix);
	if (made <= 0 || (size_t)made >= sizeof lead)
	{
		return false;
	}
	if (sys_folder_path(SYS_FOLDER_TEMP, dd_slice_u8_make(temp_text, sizeof temp_text), &temp, NULL) != DD_OK ||
	    temp.len == 0)
	{
		return false;
	}
	while (temp.len > 1 && (temp.p[temp.len - 1] == '/' || temp.p[temp.len - 1] == '\\'))
	{
		temp.len -= 1;
	}
	sys_test_remove_abandoned(temp, dd_string_make((const uint8_t*)lead, (size_t)made));
	micro = sys_utc_now() / 10;
	for (uint32_t attempt = 0; attempt < SYS_TEST_ATTEMPTS; ++attempt)
	{
		dd_status status;
		const int n = snprintf((char*)g_folder, sizeof g_folder, "%.*s/%s%" PRId64 "-%" PRIu32, (int)temp.len,
		                       (const char*)temp.p, lead, micro, attempt);
		if (n <= 0 || (size_t)n >= sizeof g_folder)
		{
			return false;
		}
		status = sys_dir_create(dd_string_make(g_folder, (size_t)n), NULL);
		if (status == DD_OK)
		{
			g_folder_len = (size_t)n;
			g_made = true;
			return true;
		}
		if (status != DD_EXISTS)
		{
			return false;
		}
	}
	return false;
}

int sys_test_temp_main(int argc, char** argv, const dd_test_suite* const* suites, size_t suite_count,
                       const char* prefix)
{
	int result;
	if (prefix != NULL && prefix[0] != 0)
	{
		(void)snprintf(g_prefix, sizeof g_prefix, "%s", prefix);
	}
	result = dd_test_main(argc, argv, suites, suite_count);
	if (g_made)
	{
		dd_error error;
		memset(&error, 0, sizeof error);
		if (sys_test_remove_tree(dd_string_make(g_folder, g_folder_len), sys_heap_allocator(), &error) != DD_OK)
		{
			(void)printf("FAIL  the run's folder %s could not be removed: %s\n", (const char*)g_folder, error.text);
			result = 1;
		}
		g_made = false;
	}
	return result;
}

dd_string sys_test_temp_folder(dd_test* t)
{
	if (!g_made && !g_refused && !sys_test_make_folder())
	{
		g_refused = true;
	}
	if (!g_made)
	{
		(void)dd_test_failed_at(t, __FILE__, __LINE__, "the run's folder could not be made in the temporary folder");
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(g_folder, g_folder_len);
}

dd_string sys_test_temp_path(dd_test* t, const char* name, dd_slice_u8 storage)
{
	const dd_string folder = sys_test_temp_folder(t);
	const size_t name_len = strlen(name);
	if (folder.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	if (folder.len + 1 + name_len + 1 > storage.len)
	{
		(void)dd_test_failed_at(t, __FILE__, __LINE__, "a path in the run's folder does not fit its storage");
		return dd_string_make(NULL, 0);
	}
	memcpy(storage.p, folder.p, folder.len);
	storage.p[folder.len] = '/';
	memcpy(storage.p + folder.len + 1, name, name_len);
	storage.p[folder.len + 1 + name_len] = 0;
	return dd_string_make(storage.p, folder.len + 1 + name_len);
}

dd_string sys_test_temp_dir(dd_test* t, const char* name, dd_slice_u8 storage)
{
	char leaf[256];
	for (uint32_t attempt = 0; attempt < SYS_TEST_ATTEMPTS; ++attempt)
	{
		dd_string path;
		dd_status status;
		const int n = snprintf(leaf, sizeof leaf, "%s-%" PRIu32, name, ++g_seq);
		if (n <= 0 || (size_t)n >= sizeof leaf)
		{
			(void)dd_test_failed_at(t, __FILE__, __LINE__, "a test folder's name is too long");
			return dd_string_make(NULL, 0);
		}
		path = sys_test_temp_path(t, leaf, storage);
		if (path.len == 0)
		{
			return path;
		}
		status = sys_dir_create(path, NULL);
		if (status == DD_OK)
		{
			return path;
		}
		if (status != DD_EXISTS)
		{
			break;
		}
	}
	(void)dd_test_failed_at(t, __FILE__, __LINE__, "a test folder could not be made in the run's folder");
	return dd_string_make(NULL, 0);
}

bool sys_test_temp_write(dd_test* t, dd_string path, dd_view_u8 bytes)
{
	sys_file file;
	const sys_open_mode mode = {.access = SYS_ACCESS_WRITE, .disposition = SYS_CREATE_ALWAYS, .share = SYS_SHARE_ALL};
	size_t done = 0;
	dd_error error;
	dd_status status;
	memset(&error, 0, sizeof error);
	status = sys_file_open(path, mode, &file, &error);
	if (status == DD_OK)
	{
		if (bytes.len != 0)
		{
			status = sys_file_write_at(&file, 0, bytes, &done, &error);
		}
		sys_file_close(&file);
	}
	if (status != DD_OK)
	{
		char what[512];
		(void)snprintf(what, sizeof what, "%.*s could not be written: %s", (int)path.len, (const char*)path.p,
		               error.text);
		(void)dd_test_failed_at(t, __FILE__, __LINE__, what);
		return false;
	}
	return true;
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"

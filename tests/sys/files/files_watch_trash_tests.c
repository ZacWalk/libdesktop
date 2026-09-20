// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the folder watch and the Trash. A watch reports the folders that changed, each once, through the caller's
// pack, and a Trash move leaves its item where the Trash keeps it. The Trash tests put only this run's files there, and
// take them out again (files_platform_*_tests.c knows where each system keeps them).

#include "files_tests.h"

// Whether two paths are the same with their separators read alike, so an answer compares on every system.
static bool watch_same_path(dd_string a, dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		const uint8_t x = a.p[i] == '\\' ? (uint8_t)'/' : a.p[i];
		const uint8_t y = b.p[i] == '\\' ? (uint8_t)'/' : b.p[i];
		if (x != y)
		{
			return false;
		}
	}
	return true;
}

// Whether a take's block reports folder, and how many folders it reports.
static bool watch_reports(const dd_block* changes, dd_string folder)
{
	size_t count = 0;
	const dd_ref* refs = sys_watch_changed(changes, &count);
	for (size_t i = 0; i < count; ++i)
	{
		if (watch_same_path(dd_block_string(changes, refs[i]), folder))
		{
			return true;
		}
	}
	return false;
}

static size_t watch_count(const dd_block* changes)
{
	size_t count = 0;
	(void)sys_watch_changed(changes, &count);
	return count;
}

// A take with the test's memory: the block, to free with dd_block_free, or null with the test failed.
static const dd_block* watch_take(dd_test* t, sys_watch* watch, uint32_t timeout_ms)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* changes = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!DD_EXPECT_OK(t, sys_watch_take(watch, timeout_ms, &scratch, &pack, &changes, &error)))
	{
		changes = NULL;
	}
	dd_arena_free(&scratch);
	return changes;
}

static sys_watch* watch_open(dd_test* t, dd_string root, bool subfolders)
{
	sys_watch_root watched;
	sys_watch_roots roots;
	sys_watch* watch = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	watched.path = root;
	watched.subfolders = subfolders;
	roots.p = &watched;
	roots.len = 1;
	if (!DD_EXPECT_OK(t, sys_watch_open(roots, t->alloc, &watch, &error)))
	{
		return NULL;
	}
	return watch;
}

static void watch_reports_folder_once(dd_test* t)
{
	st_path rp;
	st_path sp;
	st_path p;
	const dd_string root = st_dir(t, &rp, "watched");
	const dd_string sub = files_make_folder(t, &sp, root, "sub");
	sys_watch* watch;
	const dd_block* changes;
	bool quiet = false;
	if (root.len == 0 || sub.len == 0 || (watch = watch_open(t, root, true)) == NULL)
	{
		return;
	}
	if (st_write_text(t, st_join(t, &p, sub, "new.txt"), "change"))
	{
		changes = watch_take(t, watch, 5000);
		// The folder with the change is reported, and only that folder.
		DD_EXPECT(t, watch_reports(changes, sub));
		DD_EXPECT(t, !watch_reports(changes, root));
		dd_block_free(changes, t->alloc);
		// One write can come as several notifications, the last of them after the first take returned. Takes run until
		// one comes back empty: the folder is reported only while those trailing notifications come in.
		for (int attempt = 0; attempt < 50 && !quiet; ++attempt)
		{
			changes = watch_take(t, watch, 100);
			quiet = changes != NULL && watch_count(changes) == 0;
			dd_block_free(changes, t->alloc);
		}
		DD_EXPECT(t, quiet);
	}
	sys_watch_close(watch, t->alloc);
}

static void watch_reports_root(dd_test* t)
{
	st_path rp;
	st_path p;
	const dd_string root = st_dir(t, &rp, "watched_root");
	sys_watch* watch;
	const dd_block* changes;
	if (root.len == 0 || (watch = watch_open(t, root, false)) == NULL)
	{
		return;
	}
	if (st_write_text(t, st_join(t, &p, root, "here.txt"), "change"))
	{
		changes = watch_take(t, watch, 5000);
		DD_EXPECT(t, watch_reports(changes, root));
		dd_block_free(changes, t->alloc);
	}
	sys_watch_close(watch, t->alloc);
}

static void watch_reports_new_folder(dd_test* t)
{
	st_path rp;
	st_path sp;
	const dd_string root = st_dir(t, &rp, "watched_create");
	sys_watch* watch;
	if (root.len == 0 || (watch = watch_open(t, root, true)) == NULL)
	{
		return;
	}
	const dd_string sub = files_make_folder(t, &sp, root, "new");
	if (sub.len != 0)
	{
		const dd_block* changes = watch_take(t, watch, 5000);
		DD_EXPECT(t, watch_reports(changes, sub) || watch_reports(changes, root));
		dd_block_free(changes, t->alloc);
	}
	sys_watch_close(watch, t->alloc);
}

static void watch_times_out(dd_test* t)
{
	st_path rp;
	const dd_string root = st_dir(t, &rp, "quiet");
	sys_watch* watch;
	const dd_block* changes;
	if (root.len == 0 || (watch = watch_open(t, root, true)) == NULL)
	{
		return;
	}
	changes = watch_take(t, watch, 50);
	DD_EXPECT(t, changes != NULL && watch_count(changes) == 0);
	dd_block_free(changes, t->alloc);
	sys_watch_close(watch, t->alloc);
}

static void watch_refusals(dd_test* t)
{
	st_path fp;
	st_path mp;
	const dd_string file = st_path_in(t, &fp, "not_a_folder.txt");
	sys_watch_root root;
	sys_watch_roots roots;
	sys_watch* watch = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, file, "file"))
	{
		return;
	}
	roots.p = &root;
	roots.len = 1;
	root.path = st_path_in(t, &mp, "no_folder_here");
	root.subfolders = true;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_watch_open(roots, t->alloc, &watch, &error));
	DD_EXPECT(t, watch == NULL);
	root.path = file;
	root.subfolders = false;
	DD_EXPECT_STATUS(t, DD_NOT_DIRECTORY, sys_watch_open(roots, t->alloc, &watch, &error));
	DD_EXPECT(t, watch == NULL);
	// A watch keeps the allocator it is opened with, which it must be given.
	root.path = sys_test_temp_folder(t);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_watch_open(roots, NULL, &watch, &error));
	DD_EXPECT(t, watch == NULL);
}

// A take whose block does not fit reports what it held at the next take, as an overflow is reported: the root.
static void watch_too_small_reports_again(dd_test* t)
{
	st_path rp;
	st_path p;
	const dd_string root = st_dir(t, &rp, "watched_small");
	uint64_t tiny[2];
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)tiny, sizeof tiny));
	const dd_block* changes = NULL;
	dd_arena scratch;
	sys_watch* watch;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (root.len == 0 || (watch = watch_open(t, root, false)) == NULL)
	{
		return;
	}
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (st_write_text(t, st_join(t, &p, root, "lost.txt"), "change"))
	{
		DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_watch_take(watch, 5000, &scratch, &pack, &changes, &error));
		DD_EXPECT(t, changes == NULL && pack.needed > sizeof tiny);
		changes = watch_take(t, watch, 0);
		DD_EXPECT(t, watch_reports(changes, root));
		dd_block_free(changes, t->alloc);
	}
	dd_arena_free(&scratch);
	sys_watch_close(watch, t->alloc);
}

typedef struct watch_call
{
	dd_string root;
} watch_call;

static dd_status watch_open_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const watch_call* call = (const watch_call*)ctx;
	sys_watch_root root;
	sys_watch_roots roots;
	sys_watch* watch = NULL;
	dd_status status;
	(void)t;
	root.path = call->root;
	root.subfolders = true;
	roots.p = &root;
	roots.len = 1;
	status = sys_watch_open(roots, alloc, &watch, NULL);
	sys_watch_close(watch, alloc);
	return status;
}

static void watch_open_refused(dd_test* t)
{
	st_path rp;
	st_path p;
	watch_call call;
	call.root = st_dir(t, &rp, "watched_refused");
	if (call.root.len == 0 || files_make_folder(t, &p, call.root, "a").len == 0 ||
	    files_make_folder(t, &p, call.root, "a/b").len == 0)
	{
		return;
	}
	dd_test_refuse_each(t, watch_open_once, &call);
}

static void trash_name(dd_test* t)
{
	dd_arena scratch;
	const dd_view_string none = {NULL, 0};
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STR(t, files_on_windows() ? "Recycle Bin" : "Trash", sys_trash_name());
	DD_EXPECT(t, !sys_trash_can(none, &scratch));
	DD_EXPECT(t, !sys_trash_can(none, NULL));
	dd_arena_free(&scratch);
}

static void trash_move(dd_test* t)
{
	char leaf[96];
	char missing_leaf[128];
	st_path ip;
	st_path mp;
	dd_string item;
	dd_string missing;
	dd_view_string list;
	dd_arena scratch;
	dd_error error;
	memset(&error, 0, sizeof error);
	(void)snprintf(leaf, sizeof leaf, "trash_me_%" PRId64 ".txt", sys_utc_now());
	(void)snprintf(missing_leaf, sizeof missing_leaf, "never_made_%s", leaf);
	item = st_path_in(t, &ip, leaf);
	if (item.len == 0 || !st_write_text(t, item, "trash me") || !files_trash_prepare(t))
	{
		return;
	}
	list.p = &item;
	list.len = 1;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (sys_trash_can(list, &scratch))
	{
		DD_EXPECT_OK(t, sys_trash_move(list, &scratch, &error));
		DD_EXPECT(t, !files_exists(item));
		DD_EXPECT(t, files_trash_take(t, item, leaf));
	}
	else
	{
		// An item that cannot be trashed is left in place.
		DD_EXPECT(t, sys_trash_move(list, &scratch, &error) != DD_OK && files_exists(item));
		(void)sys_path_delete(item, NULL);
	}
	missing = st_path_in(t, &mp, missing_leaf);
	list.p = &missing;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_trash_move(list, &scratch, &error));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_trash_move(list, NULL, &error));
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
}

static const dd_test_case watch_trash_cases[] = {
	{"watch_reports_folder_once", watch_reports_folder_once},
	{"watch_reports_root", watch_reports_root},
	{"watch_reports_new_folder", watch_reports_new_folder},
	{"watch_times_out", watch_times_out},
	{"watch_refusals", watch_refusals},
	{"watch_too_small_reports_again", watch_too_small_reports_again},
	{"watch_open_refused", watch_open_refused},
	{"trash_name", trash_name},
	{"trash_move", trash_move},
};

const dd_test_suite files_watch_trash_suite = {"watch_trash", watch_trash_cases,
                                               sizeof watch_trash_cases / sizeof watch_trash_cases[0]};

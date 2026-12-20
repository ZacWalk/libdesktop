// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the transfer suite - copying, moving and deleting files and folder trees with progress and cancellation, and
// making folders: a destination that exists is refused and kept, a copy is complete or absent, and a delete stops at
// its first failure.

#include "files_tests.h"

// Records the progress a copy reports, and asks for a stop after the first report: through the token when one is given,
// else by answering false.
typedef struct progress_log
{
	uint64_t done[16];
	size_t count;
	uint64_t total;
	sys_cancel* cancel;
	bool refuse;
} progress_log;

static bool progress_record(void* ctx, uint64_t done, uint64_t total)
{
	progress_log* log = (progress_log*)ctx;
	if (log->count < sizeof log->done / sizeof log->done[0])
	{
		log->done[log->count] = done;
	}
	log->count += 1;
	log->total = total;
	if (log->cancel != NULL)
	{
		sys_cancel_request(log->cancel);
	}
	return !log->refuse;
}

// size bytes of a pattern, from the test's memory: to free with dd_free and t->alloc.
static uint8_t* transfer_pattern(dd_test* t, size_t size)
{
	uint8_t* bytes = (uint8_t*)dd_alloc(t->alloc, size);
	if (!DD_EXPECT(t, bytes != NULL))
	{
		return NULL;
	}
	for (size_t i = 0; i < size; ++i)
	{
		bytes[i] = (uint8_t)('a' + (i * 7) % 26);
	}
	return bytes;
}

// The number of entries in a folder, hidden ones included; SIZE_MAX when it cannot be listed.
static size_t transfer_entry_count(dd_test* t, dd_string folder)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* listing = NULL;
	size_t count = SIZE_MAX;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (sys_listing_list(folder, true, &scratch, &pack, &listing, NULL) == DD_OK)
	{
		(void)sys_listing_entries(listing, &count);
		dd_block_free(listing, t->alloc);
	}
	dd_arena_free(&scratch);
	return count;
}

// A copy with the test's scratch.
static dd_status transfer_copy(dd_test* t, dd_string from, dd_string to, const sys_transfer_options* options,
                               sys_transfer_result* result, dd_error* error)
{
	dd_arena scratch;
	dd_status status;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	status = sys_copy_file(from, to, options, &scratch, result, error);
	dd_arena_free(&scratch);
	return status;
}

static dd_status transfer_move(dd_test* t, dd_string from, dd_string to, const sys_transfer_options* options,
                               sys_transfer_result* result, dd_error* error)
{
	dd_arena scratch;
	dd_status status;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	status = sys_move_item(from, to, options, &scratch, result, error);
	dd_arena_free(&scratch);
	return status;
}

// Whether the file at path holds exactly bytes.
static bool transfer_holds(dd_test* t, dd_string path, dd_view_u8 bytes)
{
	size_t size = 0;
	uint8_t* back = (uint8_t*)dd_alloc(t->alloc, bytes.len + 1);
	bool same = false;
	if (back != NULL && sys_file_read_all(path, dd_slice_u8_make(back, bytes.len + 1), &size, NULL) == DD_OK)
	{
		same = size == bytes.len && (size == 0 || memcmp(back, bytes.p, size) == 0);
	}
	dd_free(t->alloc, back, bytes.len + 1);
	return same;
}

static void transfer_copy_keeps_source(dd_test* t)
{
	st_path sp;
	st_path tp;
	const dd_string source = st_path_in(t, &sp, "copy_src.bin");
	const dd_string target = st_path_in(t, &tp, "copy_dst.bin");
	uint8_t* bytes = transfer_pattern(t, 1000);
	sys_transfer_result result;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (bytes != NULL && st_write_new(t, source, dd_view_u8_make(bytes, 1000)))
	{
		DD_EXPECT_OK(t, transfer_copy(t, source, target, NULL, &result, &error));
		DD_EXPECT_EQ_U64(t, 1000, result.bytes);
		DD_EXPECT(t, !result.cancelled);
		DD_EXPECT(t, transfer_holds(t, target, dd_view_u8_make(bytes, 1000)));
		DD_EXPECT(t, transfer_holds(t, source, dd_view_u8_make(bytes, 1000)));
	}
	dd_free(t->alloc, bytes, 1000);
}

static void transfer_copy_refuses_existing(dd_test* t)
{
	// The regression this case exists for: a refused copy once removed the destination it refused to replace.
	st_path sp;
	st_path tp;
	const dd_string source = st_path_in(t, &sp, "refuse_src.txt");
	const dd_string target = st_path_in(t, &tp, "refuse_dst.txt");
	sys_transfer_options options;
	sys_transfer_result result;
	dd_error error;
	memset(&options, 0, sizeof options);
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, source, "new content") || !st_write_text(t, target, "original"))
	{
		return;
	}
	options.fail_if_exists = true;
	DD_EXPECT_STATUS(t, DD_EXISTS, transfer_copy(t, source, target, &options, &result, &error));
	DD_EXPECT_EQ_U64(t, 0, result.bytes);
	DD_EXPECT(t, transfer_holds(t, target, st_bytes("original")));
}

static void transfer_copy_replaces(dd_test* t)
{
	st_path fp;
	st_path sp;
	st_path tp;
	const dd_string folder = st_dir(t, &fp, "replace");
	const dd_string source = st_join(t, &sp, folder, "replace_src.txt");
	const dd_string target = st_join(t, &tp, folder, "replace_dst.txt");
	sys_transfer_result result;
	size_t before;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (folder.len == 0 || !st_write_text(t, source, "fresh") || !st_write_text(t, target, "stale and longer"))
	{
		return;
	}
	before = transfer_entry_count(t, folder);
	DD_EXPECT_OK(t, transfer_copy(t, source, target, NULL, &result, &error));
	DD_EXPECT(t, transfer_holds(t, target, st_bytes("fresh")));
	// No stage is left beside the destination.
	DD_EXPECT_EQ_U64(t, before, transfer_entry_count(t, folder));
}

static void transfer_copy_refusals(dd_test* t)
{
	st_path fp;
	st_path dp;
	st_path xp;
	st_path mp;
	const dd_string file = st_path_in(t, &fp, "self.txt");
	const dd_string folder = st_path_in(t, &dp, "copy_folder");
	const dd_string x = st_path_in(t, &xp, "x.txt");
	sys_transfer_result result;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, file, "self") || !DD_EXPECT_OK(t, sys_dir_create(folder, &error)))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, transfer_copy(t, file, file, NULL, &result, &error));
	DD_EXPECT_STATUS(t, DD_IS_DIRECTORY, transfer_copy(t, folder, x, NULL, &result, &error));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, transfer_copy(t, st_path_in(t, &mp, "no_such_source"), x, NULL, &result, &error));
	DD_EXPECT(t, !files_exists(x));
	// A copy works in scratch, which it must be given.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_copy_file(file, x, NULL, NULL, &result, &error));
}

static void transfer_copy_progress(dd_test* t)
{
	enum
	{
		SIZE = 200 * 1024
	};
	st_path sp;
	st_path tp;
	const dd_string source = st_path_in(t, &sp, "progress_src.bin");
	const dd_string target = st_path_in(t, &tp, "progress_dst.bin");
	uint8_t* bytes = transfer_pattern(t, SIZE);
	progress_log log;
	dd_progress progress;
	sys_transfer_options options;
	sys_transfer_result result;
	dd_error error;
	memset(&log, 0, sizeof log);
	memset(&options, 0, sizeof options);
	memset(&error, 0, sizeof error);
	progress.report = progress_record;
	progress.ctx = &log;
	options.progress = &progress;
	if (bytes != NULL && st_write_new(t, source, dd_view_u8_make(bytes, SIZE)))
	{
		DD_EXPECT_OK(t, transfer_copy(t, source, target, &options, &result, &error));
		// One report per 64 KiB chunk, the total the source's size, the last report the whole file, and growing.
		DD_EXPECT_EQ_U64(t, 4, log.count);
		DD_EXPECT_EQ_U64(t, SIZE, log.total);
		DD_EXPECT_EQ_U64(t, SIZE, log.done[3]);
		DD_EXPECT(t, log.done[0] < log.done[1] && log.done[1] < log.done[2] && log.done[2] < log.done[3]);
	}
	dd_free(t->alloc, bytes, SIZE);
}

// A copy that is stopped after its first chunk: by the token, or by the progress answering false.
static void transfer_copy_stopped(dd_test* t, bool by_token)
{
	enum
	{
		SIZE = 200 * 1024
	};
	st_path sp;
	st_path tp;
	const dd_string source = st_path_in(t, &sp, by_token ? "cancel_src.bin" : "refuse_progress_src.bin");
	const dd_string target = st_path_in(t, &tp, by_token ? "cancel_dst.bin" : "refuse_progress_dst.bin");
	uint8_t* bytes = transfer_pattern(t, SIZE);
	sys_cancel cancel;
	progress_log log;
	dd_progress progress;
	sys_transfer_options options;
	sys_transfer_result result;
	dd_error error;
	memset(&cancel, 0, sizeof cancel);
	memset(&log, 0, sizeof log);
	memset(&options, 0, sizeof options);
	memset(&error, 0, sizeof error);
	log.cancel = by_token ? &cancel : NULL;
	log.refuse = !by_token;
	progress.report = progress_record;
	progress.ctx = &log;
	options.progress = &progress;
	options.cancel = &cancel;
	if (bytes != NULL && st_write_new(t, source, dd_view_u8_make(bytes, SIZE)))
	{
		// A cancelled copy is not an error; nothing is left at the destination, and the source is untouched.
		DD_EXPECT_OK(t, transfer_copy(t, source, target, &options, &result, &error));
		DD_EXPECT(t, result.cancelled);
		DD_EXPECT(t, !files_exists(target));
		DD_EXPECT(t, transfer_holds(t, source, dd_view_u8_make(bytes, SIZE)));
	}
	dd_free(t->alloc, bytes, SIZE);
}

static void transfer_copy_cancelled(dd_test* t)
{
	transfer_copy_stopped(t, true);
}

static void transfer_copy_progress_refuses(dd_test* t)
{
	transfer_copy_stopped(t, false);
}

static void transfer_copy_cancel_progress(dd_test* t)
{
	// The token as a dd_progress, for a library's work: it reports nothing, and stops the work once it is requested.
	sys_cancel cancel;
	dd_progress progress;
	memset(&cancel, 0, sizeof cancel);
	progress = sys_cancel_progress(&cancel);
	DD_EXPECT(t, dd_progress_report(&progress, 1, 10));
	sys_cancel_request(&cancel);
	DD_EXPECT(t, !dd_progress_report(&progress, 2, 10));
	DD_EXPECT(t, sys_cancel_requested(&cancel));
	DD_EXPECT(t, !sys_cancel_requested(NULL));
}

static void transfer_copy_makes_folders(dd_test* t)
{
	st_path sp;
	st_path tp;
	const dd_string source = st_path_in(t, &sp, "mk_src.txt");
	const dd_string target = st_path_in(t, &tp, "made_here/deeper/out.txt");
	sys_transfer_options options;
	sys_transfer_result result;
	dd_error error;
	memset(&options, 0, sizeof options);
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, source, "made"))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, transfer_copy(t, source, target, NULL, &result, &error));
	options.create_folders = true;
	DD_EXPECT_OK(t, transfer_copy(t, source, target, &options, &result, &error));
	DD_EXPECT(t, transfer_holds(t, target, st_bytes("made")));
}

static void transfer_copy_keeps_time(dd_test* t)
{
	const int64_t stamp = INT64_C(133000000000000000);
	st_path sp;
	st_path tp;
	const dd_string source = st_path_in(t, &sp, "time_src.txt");
	const dd_string target = st_path_in(t, &tp, "time_dst.txt");
	sys_transfer_result result;
	sys_path_state state;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, source, "timed") ||
	    !DD_EXPECT_OK(t, sys_path_set_times(source, SYS_TIME_UNSET, stamp, SYS_TIME_UNSET, &error)))
	{
		return;
	}
	DD_EXPECT_OK(t, transfer_copy(t, source, target, NULL, &result, &error));
	DD_EXPECT_OK(t, sys_path_state_get(target, &state, &error));
	DD_EXPECT_EQ_I64(t, stamp, state.modified);
}

static void transfer_move_file(dd_test* t)
{
	st_path p1;
	st_path p2;
	st_path p3;
	const dd_string first = st_path_in(t, &p1, "m1.txt");
	const dd_string second = st_path_in(t, &p2, "m2.txt");
	const dd_string third = st_path_in(t, &p3, "m3.txt");
	sys_transfer_options refuse;
	sys_transfer_result result;
	dd_error error;
	memset(&refuse, 0, sizeof refuse);
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, first, "one"))
	{
		return;
	}
	DD_EXPECT_OK(t, transfer_move(t, first, second, NULL, &result, &error));
	DD_EXPECT(t, !files_exists(first));
	DD_EXPECT(t, transfer_holds(t, second, st_bytes("one")));
	if (!st_write_text(t, third, "three"))
	{
		return;
	}
	refuse.fail_if_exists = true;
	DD_EXPECT_STATUS(t, DD_EXISTS, transfer_move(t, second, third, &refuse, &result, &error));
	DD_EXPECT(t, transfer_holds(t, third, st_bytes("three")));
	DD_EXPECT(t, files_exists(second));
	DD_EXPECT_OK(t, transfer_move(t, second, third, NULL, &result, &error));
	DD_EXPECT(t, transfer_holds(t, third, st_bytes("one")));
}

static void transfer_move_folder(dd_test* t)
{
	st_path tp;
	st_path ip;
	st_path mp;
	st_path np;
	const dd_string tree = st_path_in(t, &tp, "tree");
	const dd_string moved = st_path_in(t, &mp, "moved_tree");
	sys_transfer_result result;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, sys_dir_create(tree, &error)) ||
	    !st_write_text(t, st_join(t, &ip, tree, "inside.txt"), "inside"))
	{
		return;
	}
	DD_EXPECT_OK(t, transfer_move(t, tree, moved, NULL, &result, &error));
	DD_EXPECT(t, !files_exists(tree));
	DD_EXPECT(t, transfer_holds(t, st_join(t, &np, moved, "inside.txt"), st_bytes("inside")));
}

static void transfer_delete_stops_at_failure(dd_test* t)
{
	st_path dp;
	st_path p;
	st_path tree_p;
	st_path one_p;
	st_path absent_p;
	st_path after_p;
	const dd_string del = st_dir(t, &dp, "del");
	dd_string paths[4];
	dd_view_string list;
	dd_arena scratch;
	sys_transfer_result result;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (del.len == 0 || files_make_folder(t, &p, del, "tree").len == 0 ||
	    files_make_folder(t, &p, del, "tree/nested").len == 0 ||
	    !st_write_text(t, st_join(t, &p, del, "tree/nested/deep.txt"), "deep") ||
	    !st_write_text(t, st_join(t, &p, del, "one.txt"), "one") ||
	    !st_write_text(t, st_join(t, &p, del, "after.txt"), "after"))
	{
		return;
	}
	paths[0] = st_join(t, &tree_p, del, "tree");
	paths[1] = st_join(t, &one_p, del, "one.txt");
	paths[2] = st_join(t, &absent_p, del, "absent");
	paths[3] = st_join(t, &after_p, del, "after.txt");
	list.p = paths;
	list.len = 4;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_delete_items(list, SYS_DELETE_PERMANENT, NULL, &scratch, &result, &error));
	dd_arena_free(&scratch);
	// The folder and its contents, and the items before the failure, are removed; the items after it stay.
	DD_EXPECT(t, !files_exists(paths[0]));
	DD_EXPECT(t, !files_exists(paths[1]));
	DD_EXPECT(t, files_exists(paths[3]));
	DD_EXPECT(t, !result.cancelled);
}

static void transfer_delete_cancelled(dd_test* t)
{
	st_path p;
	dd_string paths[1];
	dd_view_string list;
	dd_arena scratch;
	sys_cancel cancel;
	sys_transfer_result result;
	dd_error error;
	memset(&cancel, 0, sizeof cancel);
	memset(&error, 0, sizeof error);
	paths[0] = st_path_in(t, &p, "cancel_one.txt");
	if (!st_write_text(t, paths[0], "one"))
	{
		return;
	}
	list.p = paths;
	list.len = 1;
	sys_cancel_request(&cancel);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_OK(t, sys_delete_items(list, SYS_DELETE_PERMANENT, &cancel, &scratch, &result, &error));
	dd_arena_free(&scratch);
	DD_EXPECT(t, result.cancelled);
	DD_EXPECT(t, files_exists(paths[0]));
}

static void transfer_create_chain(dd_test* t)
{
	st_path p;
	st_path bp;
	dd_string blocker;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, sys_dir_create_chain(st_path_in(t, &p, "chain/a/b/c"), &error));
	DD_EXPECT(t, files_is_directory(st_path_in(t, &p, "chain/a/b/c")));
	DD_EXPECT_OK(t, sys_dir_create_chain(st_path_in(t, &p, "chain/a"), &error));
	blocker = st_path_in(t, &bp, "blocker.txt");
	if (!st_write_text(t, blocker, "file"))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_NOT_DIRECTORY, sys_dir_create_chain(st_path_in(t, &p, "blocker.txt/below"), &error));
}

// A path past Windows' MAX_PATH resolves "..", as a short path does: Windows' \\?\ prefix turns off the system's own
// resolution, so sys resolves the path before it is prefixed. Every system answers as a short path does.
static void transfer_long_dotted_path(dd_test* t)
{
	uint8_t text[1024];
	uint8_t resolved[1024];
	char name[51];
	st_path sp;
	const dd_string root = sys_test_temp_folder(t);
	const dd_string source = st_path_in(t, &sp, "resolve_source.txt");
	size_t len = root.len;
	size_t c_len = 0;
	sys_transfer_result result;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (root.len == 0 || root.len + 6 * 51 + 32 > sizeof text || !st_write_text(t, source, "resolved"))
	{
		return;
	}
	memcpy(text, root.p, root.len);
	// Six folders of 50 characters pass 260 whatever the length of the run's folder.
	for (int i = 0; i < 6; ++i)
	{
		memset(name, 'a' + i, 50);
		text[len] = '/';
		memcpy(text + len + 1, name, 50);
		len += 51;
		if (i == 4)
		{
			c_len = len;
		}
		if (!DD_EXPECT_OK(t, sys_dir_create(dd_string_make(text, len), &error)))
		{
			return;
		}
	}
	DD_EXPECT(t, len > 260);
	memcpy(text + len, "/../resolved.txt", 16);
	DD_EXPECT_OK(t, transfer_copy(t, source, dd_string_make(text, len + 16), NULL, &result, &error));
	memcpy(resolved, text, c_len);
	memcpy(resolved + c_len, "/resolved.txt", 13);
	DD_EXPECT(t, transfer_holds(t, dd_string_make(resolved, c_len + 13), st_bytes("resolved")));
}

// A relative name whose full path is past MAX_PATH names the file it should: the copy is made by a child of this program
// started in the run's folder, so the relative name is read from there.
static void transfer_long_relative_name(dd_test* t)
{
	// A folder of 60 characters, then a name of 204, which leaves room for what a copy appends to the name it stages
	// under: the full path passes 260 whatever the length of the run's folder.
	char name[61 + 205];
	uint8_t self_text[1024];
	uint8_t made_text[1024];
	st_path sp;
	st_path fp;
	const dd_string root = sys_test_temp_folder(t);
	const dd_string source = st_path_in(t, &sp, "relative_source.txt");
	const size_t name_len = 61 + 204;
	dd_string words[5];
	sys_process_options options;
	sys_process child;
	dd_arena scratch;
	uint32_t code = 1;
	dd_error error;
	memset(&options, 0, sizeof options);
	memset(&error, 0, sizeof error);
	memset(name, 'f', 60);
	name[60] = '\0';
	if (root.len == 0 || root.len > sizeof made_text - (name_len + 2) || !st_write_text(t, source, "relative") ||
	    !DD_EXPECT_OK(t, sys_dir_create(st_path_in(t, &fp, name), &error)))
	{
		return;
	}
	name[60] = '/';
	memset(name + 61, 'r', 200);
	memcpy(name + 261, ".txt", 5);
	DD_EXPECT(t, root.len + 1 + name_len > 260);
	words[0] = st_self(t, dd_slice_u8_make(self_text, sizeof self_text));
	words[1] = dd_string_cstr("--files-child");
	words[2] = dd_string_cstr("copy");
	words[3] = source;
	words[4] = dd_string_cstr(name);
	options.argv.p = words;
	options.argv.len = 5;
	options.working_dir = root;
	options.in = SYS_STDIO_NULL;
	options.out = SYS_STDIO_NULL;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_process_spawn(options, &scratch, &child, &error)))
	{
		DD_EXPECT_OK(t, sys_process_wait(&child, SYS_WAIT_INFINITE, &code, &error));
		DD_EXPECT_EQ_U64(t, 0, code);
		sys_process_close(&child);
	}
	dd_arena_free(&scratch);
	memcpy(made_text, root.p, root.len);
	made_text[root.len] = '/';
	memcpy(made_text + root.len + 1, name, name_len);
	DD_EXPECT(t, transfer_holds(t, dd_string_make(made_text, root.len + 1 + name_len), st_bytes("relative")));
}

static const dd_test_case transfer_cases[] = {
	{"copy_keeps_source", transfer_copy_keeps_source},
	{"copy_refuses_existing", transfer_copy_refuses_existing},
	{"copy_replaces", transfer_copy_replaces},
	{"copy_refusals", transfer_copy_refusals},
	{"copy_progress", transfer_copy_progress},
	{"copy_cancelled", transfer_copy_cancelled},
	{"copy_progress_refuses", transfer_copy_progress_refuses},
	{"cancel_progress", transfer_copy_cancel_progress},
	{"copy_makes_folders", transfer_copy_makes_folders},
	{"copy_keeps_time", transfer_copy_keeps_time},
	{"move", transfer_move_file},
	{"move_folder", transfer_move_folder},
	{"delete_stops_at_failure", transfer_delete_stops_at_failure},
	{"delete_cancelled", transfer_delete_cancelled},
	{"create_chain", transfer_create_chain},
	{"long_dotted_path", transfer_long_dotted_path},
	{"long_relative_name", transfer_long_relative_name},
};

const dd_test_suite files_transfer_suite = {"transfer", transfer_cases,
                                            sizeof transfer_cases / sizeof transfer_cases[0]};

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: paths - the parts of a path, a folder's containment and a path's identity key, the temporary file beside a
// target that a save is published through, and the failures a publish can meet at each stage. The long-path cases are
// made of folders longer in total than the 260 characters a Windows path used to be held to.

#include "app_tests.h"

static bool path_case_folded(void)
{
	const sys_os_family family = (sys_os_family)sys_environment_facts_now().family;
	return family == SYS_FAMILY_WINDOWS || family == SYS_FAMILY_MAC;
}

static bool path_contains(dd_test* t, const char* folder, const char* path)
{
	dd_arena scratch;
	bool result = false;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_OK(t, sys_path_contains(dd_string_cstr(folder), dd_string_cstr(path), &scratch, &result));
	dd_arena_free(&scratch);
	return result;
}

// Whether two paths have one identity key.
static bool path_same_key(dd_test* t, const char* a, const char* b)
{
	dd_arena arena;
	dd_string ka = {NULL, 0};
	dd_string kb = {NULL, 0};
	bool same;
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT_OK(t, sys_path_key(dd_string_cstr(a), &arena, &ka));
	DD_EXPECT_OK(t, sys_path_key(dd_string_cstr(b), &arena, &kb));
	same = dd_string_eq(ka, kb);
	dd_arena_free(&arena);
	return same;
}

// Makes levels folders of forty-odd characters each, one inside the other, beneath a new folder of the test's own named
// what; writes the deepest into out.
static dd_string path_make_chain(dd_test* t, const char* what, int levels, uint8_t* out, size_t cap)
{
	st_path base;
	const dd_string root = st_dir(t, &base, what);
	size_t len = root.len;
	if (root.len == 0 || root.len >= cap)
	{
		return dd_string_make(NULL, 0);
	}
	memcpy(out, root.p, root.len);
	for (int level = 0; level < levels; ++level)
	{
		if (len + 1 + 40 + 2 + 1 > cap)
		{
			return dd_string_make(NULL, 0);
		}
		out[len] = '/';
		memset(out + len + 1, 'a' + level, 40);
		out[len + 41] = '-';
		out[len + 42] = (uint8_t)('0' + level);
		len += 43;
		out[len] = 0;
		if (!DD_EXPECT_OK(t, sys_dir_create(dd_string_make(out, len), NULL)))
		{
			return dd_string_make(NULL, 0);
		}
	}
	return dd_string_make(out, len);
}

static void path_parts(dd_test* t)
{
	DD_EXPECT_STR(t, "b.txt", sys_path_file_name(dd_string_cstr("C:\\a\\b.txt")));
	DD_EXPECT_STR(t, "b", sys_path_file_name(dd_string_cstr("b")));
	DD_EXPECT_STR(t, "", sys_path_file_name(dd_string_cstr("a/")));
	DD_EXPECT_STR(t, "C:\\a", sys_path_folder(dd_string_cstr("C:\\a\\b.txt")));
	// A root keeps its separator; a deeper folder is cut at its last separator; a name with no folder has none.
	DD_EXPECT_STR(t, "C:\\", sys_path_folder(dd_string_cstr("C:\\a")));
	DD_EXPECT_STR(t, "/", sys_path_folder(dd_string_cstr("/a")));
	DD_EXPECT_STR(t, "a/b", sys_path_folder(dd_string_cstr("a/b/c")));
	DD_EXPECT_STR(t, "", sys_path_folder(dd_string_cstr("file.txt")));
	// The extension is from the last dot of the last name, dot included.
	DD_EXPECT_STR(t, ".gz", sys_path_extension(dd_string_cstr("a.tar.gz")));
	DD_EXPECT_STR(t, "", sys_path_extension(dd_string_cstr("dir.x/file")));
	DD_EXPECT_STR(t, ".bashrc", sys_path_extension(dd_string_cstr(".bashrc")));
	DD_EXPECT_STR(t, ".", sys_path_extension(dd_string_cstr("name.")));
	DD_EXPECT_STR(t, "", sys_path_extension(dd_string_cstr("none")));
}

static void path_contains_cases(dd_test* t)
{
	DD_EXPECT(t, path_contains(t, "C:\\photo", "C:\\photo"));
	DD_EXPECT(t, path_contains(t, "C:\\photo", "C:\\photo\\a.jpg"));
	// Not a folder whose name it begins.
	DD_EXPECT(t, !path_contains(t, "C:\\photo", "C:\\photos\\a.jpg"));
	DD_EXPECT(t, path_contains(t, "C:\\", "C:\\photo\\a.jpg"));
	DD_EXPECT(t, !path_contains(t, "C:\\photo\\a.jpg", "C:\\photo"));
	DD_EXPECT(t, path_contains(t, "/a", "/a/b"));
	DD_EXPECT(t, !path_contains(t, "/a/", "/a"));
	if (sys_environment_facts_now().family == SYS_FAMILY_WINDOWS)
	{
		// Windows folds case and reads '/' as '\'.
		DD_EXPECT(t, path_contains(t, "C:\\Photo", "c:/photo/x.jpg"));
	}
	// A case-insensitive system folds case; a case-sensitive one keeps it.
	DD_EXPECT(t, path_contains(t, "/Photo", "/photo/x.jpg") == path_case_folded());
}

static void path_keys(dd_test* t)
{
	const sys_os_family family = (sys_os_family)sys_environment_facts_now().family;
	if (family == SYS_FAMILY_WINDOWS)
	{
		// One key to spellings that name one file, and different keys to different files.
		DD_EXPECT(t, path_same_key(t, "C:/Dir/File.TXT", "c:\\dir\\file.txt"));
		DD_EXPECT(t, !path_same_key(t, "C:\\a", "C:\\b"));
	}
	else if (family == SYS_FAMILY_MAC)
	{
		DD_EXPECT(t, path_same_key(t, "/Dir/File.TXT", "/dir/file.txt"));
	}
	else
	{
		// Linux keeps the spelling, so case tells files apart.
		DD_EXPECT(t, !path_same_key(t, "/A", "/a"));
	}
}

static void path_temp_beside(dd_test* t)
{
	uint8_t storage[1024];
	uint8_t back[16];
	st_path p;
	const dd_string target = st_path_in(t, &p, "saved.txt");
	dd_string temp = {NULL, 0};
	sys_file file;
	size_t done = 0;
	bool hex = true;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, target, "old") ||
	    !DD_EXPECT_OK(t, sys_temp_file_beside(target, dd_string_cstr(".sys-copy-"),
	                                          dd_slice_u8_make(storage, sizeof storage), &temp, &file, &error)))
	{
		return;
	}
	// It is named after the target and the suffix, and sixteen lower-case hex digits follow.
	DD_EXPECT(t, temp.len == target.len + 10 + 16 && memcmp(temp.p, target.p, target.len) == 0 &&
	                 memcmp(temp.p + target.len, ".sys-copy-", 10) == 0);
	for (size_t i = target.len + 10; i < temp.len; ++i)
	{
		hex = hex && ((temp.p[i] >= '0' && temp.p[i] <= '9') || (temp.p[i] >= 'a' && temp.p[i] <= 'f'));
	}
	DD_EXPECT(t, hex);
	DD_EXPECT_OK(t, sys_file_write_at(&file, 0, st_bytes("new"), &done, &error));
	DD_EXPECT_EQ_U64(t, 3, done);
	DD_EXPECT_OK(t, sys_file_flush(&file, &error));
	sys_file_close(&file);
	DD_EXPECT_OK(t, sys_path_replace(temp, target, &error));
	DD_EXPECT(t, st_eq(st_read_whole(t, target, dd_slice_u8_make(back, sizeof back)), "new"));
	DD_EXPECT(t, sys_path_info(temp, &(sys_file_info){0}, NULL) == DD_NOT_FOUND);
}

static void path_temp_names_differ(dd_test* t)
{
	uint8_t storage[1024];
	uint8_t back[16];
	st_path p;
	const dd_string target = st_path_in(t, &p, "twice.txt");
	dd_string first = {NULL, 0};
	dd_string second = {NULL, 0};
	sys_file first_file;
	sys_file second_file;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!st_write_text(t, target, "kept") ||
	    !DD_EXPECT_OK(t, sys_temp_file_beside(target, dd_string_cstr(".tmp-"), dd_slice_u8_make(storage, 512), &first,
	                                          &first_file, &error)))
	{
		return;
	}
	if (DD_EXPECT_OK(t, sys_temp_file_beside(target, dd_string_cstr(".tmp-"), dd_slice_u8_make(storage + 512, 512),
	                                         &second, &second_file, &error)))
	{
		DD_EXPECT(t, !dd_string_eq(first, second));
		sys_file_close(&second_file);
		(void)sys_path_delete(second, NULL);
	}
	sys_file_close(&first_file);
	(void)sys_path_delete(first, NULL);
	// The target is left as it was.
	DD_EXPECT(t, st_eq(st_read_whole(t, target, dd_slice_u8_make(back, sizeof back)), "kept"));
}

static void path_temp_refusals(dd_test* t)
{
	uint8_t storage[1024];
	uint8_t small[8];
	st_path p;
	const dd_string target = st_path_in(t, &p, "x.txt");
	dd_string temp = {NULL, 0};
	sys_file file;
	dd_error error;
	memset(&error, 0, sizeof error);
	// A suffix holding a separator would leave the folder; storage too short for the name is refused.
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_temp_file_beside(target, dd_string_cstr("a/b"), dd_slice_u8_make(storage, sizeof storage),
	                                      &temp, &file, &error));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 sys_temp_file_beside(target, dd_string_cstr(".tmp"), dd_slice_u8_make(small, sizeof small), &temp,
	                                      &file, &error));
}

static void path_long_paths(dd_test* t)
{
	uint8_t deep_text[1024];
	uint8_t names[256];
	uint8_t back[16];
	st_path fp;
	st_path rp;
	st_path op;
	const dd_string deep = path_make_chain(t, "long", 6, deep_text, sizeof deep_text);
	dd_string file;
	dd_string renamed;
	dd_string other;
	sys_file_info info;
	uint64_t available = 0;
	uint64_t total = 0;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (deep.len == 0)
	{
		return;
	}
	DD_EXPECT(t, deep.len > 300);
	file = st_join(t, &fp, deep, "data.txt");
	if (!st_write_text(t, file, "long"))
	{
		return;
	}
	DD_EXPECT(t, st_eq(st_read_whole(t, file, dd_slice_u8_make(back, sizeof back)), "long"));
	DD_EXPECT(t, sys_path_info(file, &info, NULL) == DD_OK && info.kind == SYS_KIND_FILE);
	DD_EXPECT_STR(t, "data.txt", app_names(t, deep, dd_slice_u8_make(names, sizeof names)));
	renamed = st_join(t, &rp, deep, "moved.txt");
	DD_EXPECT_OK(t, sys_path_rename(file, renamed, &error));
	other = st_join(t, &op, deep, "other.txt");
	if (st_write_text(t, other, "other"))
	{
		DD_EXPECT_OK(t, sys_path_replace(other, renamed, &error));
		DD_EXPECT(t, st_eq(st_read_whole(t, renamed, dd_slice_u8_make(back, sizeof back)), "other"));
	}
	DD_EXPECT_OK(t, sys_path_delete(renamed, &error));
	DD_EXPECT(t, sys_path_info(renamed, &info, NULL) == DD_NOT_FOUND);
	DD_EXPECT(t, sys_volume_space(deep, &available, &total, &error) == DD_OK && available > 0);
}

// A relative name longer than MAX_PATH once it is made absolute: a child of this program started in the run's folder
// writes it and reads it back, so the relative name is read from there.
static void path_long_relative_name(dd_test* t)
{
	uint8_t deep_text[1024];
	uint8_t self_text[1024];
	uint8_t back[16];
	st_path lp;
	const dd_string root = sys_test_temp_folder(t);
	const dd_string deep = path_make_chain(t, "relative", 6, deep_text, sizeof deep_text);
	char relative[1024];
	dd_string words[4];
	sys_process_options options;
	sys_process child;
	dd_arena scratch;
	uint32_t code = 1;
	dd_error error;
	int n;
	memset(&options, 0, sizeof options);
	memset(&error, 0, sizeof error);
	if (deep.len == 0 || deep.len <= root.len)
	{
		return;
	}
	n = snprintf(relative, sizeof relative, "%.*s/local.txt", (int)(deep.len - root.len - 1),
	             (const char*)deep.p + root.len + 1);
	if (!DD_EXPECT(t, n > 0 && (size_t)n < sizeof relative))
	{
		return;
	}
	words[0] = st_self(t, dd_slice_u8_make(self_text, sizeof self_text));
	words[1] = dd_string_cstr("--write-file-probe");
	words[2] = dd_string_cstr(relative);
	words[3] = dd_string_cstr("relative");
	options.argv.p = words;
	options.argv.len = 4;
	options.working_dir = root;
	options.in = SYS_STDIO_NULL;
	options.out = SYS_STDIO_NULL;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (DD_EXPECT_OK(t, sys_process_spawn(options, &scratch, &child, &error)))
	{
		DD_EXPECT_OK(t, sys_process_wait(&child, SYS_WAIT_INFINITE, &code, &error));
		// The child reads back what it wrote by the relative name.
		DD_EXPECT_EQ_U64(t, 0, code);
		sys_process_close(&child);
	}
	dd_arena_free(&scratch);
	// It is the file under that folder.
	DD_EXPECT(t, st_eq(st_read_whole(t, st_join(t, &lp, deep, "local.txt"), dd_slice_u8_make(back, sizeof back)),
	                   "relative"));
}

static void path_long_dot_segments(dd_test* t)
{
	uint8_t deep_text[1024];
	uint8_t detour[1200];
	uint8_t back[16];
	st_path fp;
	const dd_string deep = path_make_chain(t, "dots", 6, deep_text, sizeof deep_text);
	size_t last = deep.len;
	size_t len;
	if (deep.len == 0 || !st_write_text(t, st_join(t, &fp, deep, "data.txt"), "dotted"))
	{
		return;
	}
	while (last > 0 && deep.p[last - 1] != '/')
	{
		--last;
	}
	// deep/../<last>/data.txt names the same file.
	memcpy(detour, deep.p, deep.len);
	memcpy(detour + deep.len, "/../", 4);
	len = deep.len + 4;
	memcpy(detour + len, deep.p + last, deep.len - last);
	len += deep.len - last;
	memcpy(detour + len, "/data.txt", 9);
	len += 9;
	DD_EXPECT(t, st_eq(st_read_whole(t, dd_string_make(detour, len), dd_slice_u8_make(back, sizeof back)), "dotted"));
}

// A publish as a save makes it: a stage beside target is opened, written and flushed, then moved onto target. It answers
// whether it took. When it did not, why holds the words of the step that failed, and the stage is removed.
static bool path_publish(dd_string target, const char* text, dd_error* why)
{
	uint8_t storage[1024];
	dd_string temp = {NULL, 0};
	sys_file file;
	size_t done = 0;
	dd_status status = sys_temp_file_beside(target, dd_string_cstr(".sys-test-"),
	                                        dd_slice_u8_make(storage, sizeof storage), &temp, &file, why);
	if (status != DD_OK)
	{
		return false;
	}
	status = sys_file_write_at(&file, 0, st_bytes(text), &done, why);
	if (status == DD_OK)
	{
		status = sys_file_flush(&file, why);
	}
	sys_file_close(&file);
	if (status == DD_OK)
	{
		status = sys_path_replace(temp, target, why);
	}
	if (status == DD_OK)
	{
		return true;
	}
	(void)sys_path_delete(temp, NULL);
	return false;
}

// How many stages beside target its folder holds: names that begin with its own and ".sys-test-".
static size_t path_stages_beside(dd_test* t, dd_string folder, const char* leaf)
{
	char prefix[128];
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* listing = NULL;
	size_t count = 0;
	size_t stages = 0;
	const int n = snprintf(prefix, sizeof prefix, "%s.sys-test-", leaf);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (n > 0 && DD_EXPECT_OK(t, sys_listing_list(folder, true, &scratch, &pack, &listing, NULL)))
	{
		const sys_entry* entries = sys_listing_entries(listing, &count);
		for (size_t i = 0; i < count; ++i)
		{
			const dd_string name = sys_listing_name(listing, &entries[i]);
			stages += name.len >= (size_t)n && memcmp(name.p, prefix, (size_t)n) == 0 ? 1 : 0;
		}
		dd_block_free(listing, t->alloc);
	}
	dd_arena_free(&scratch);
	return stages;
}

static void path_publish_failures(dd_test* t)
{
	static const sys_atomic_test_failure failures[] = {SYS_ATOMIC_TEST_OPEN, SYS_ATOMIC_TEST_WRITE,
	                                                   SYS_ATOMIC_TEST_FLUSH, SYS_ATOMIC_TEST_COMMIT};
	static const char* const words[] = {"open", "write", "flush", "commit"};
	uint8_t back[16];
	st_path fp;
	st_path tp;
	const dd_string folder = st_dir(t, &fp, "publish");
	const dd_string target = st_join(t, &tp, folder, "profile.txt");
	dd_error why;
	if (folder.len == 0)
	{
		return;
	}
	for (size_t i = 0; i < 4; ++i)
	{
		char expected[96];
		bool took;
		memset(&why, 0, sizeof why);
		if (!sys_test_temp_write(t, target, st_bytes("old")))
		{
			return;
		}
		sys_test_set_atomic_file_failure(failures[i]);
		took = path_publish(target, "new", &why);
		sys_test_set_atomic_file_failure(SYS_ATOMIC_TEST_NONE);
		// A publish fails when its stage is set to fail, its words name that stage, the live file is unchanged, and no
		// stage is left beside the target.
		DD_EXPECT(t, !took);
		(void)snprintf(expected, sizeof expected, "the test set the atomic publish's %s to fail", words[i]);
		DD_EXPECT_STR(t, expected, dd_string_cstr(why.text));
		DD_EXPECT(t, st_eq(st_read_whole(t, target, dd_slice_u8_make(back, sizeof back)), "old"));
		DD_EXPECT_EQ_U64(t, 0, path_stages_beside(t, folder, "profile.txt"));
	}
	memset(&why, 0, sizeof why);
	DD_EXPECT(t, path_publish(target, "new", &why));
	DD_EXPECT(t, st_eq(st_read_whole(t, target, dd_slice_u8_make(back, sizeof back)), "new"));
}

static void path_publish_collision(dd_test* t)
{
	uint8_t back[16];
	st_path fp;
	st_path tp;
	const dd_string folder = st_dir(t, &fp, "collide");
	const dd_string target = st_join(t, &tp, folder, "collide.txt");
	dd_error why;
	bool took;
	memset(&why, 0, sizeof why);
	if (folder.len == 0 || !st_write_text(t, target, "old"))
	{
		return;
	}
	sys_test_set_atomic_file_failure(SYS_ATOMIC_TEST_STAGE_COLLISION);
	took = path_publish(target, "new", &why);
	sys_test_set_atomic_file_failure(SYS_ATOMIC_TEST_NONE);
	// A publish whose first stage name is taken still takes, under another name, and no stage is left.
	DD_EXPECT(t, took);
	DD_EXPECT(t, st_eq(st_read_whole(t, target, dd_slice_u8_make(back, sizeof back)), "new"));
	DD_EXPECT_EQ_U64(t, 0, path_stages_beside(t, folder, "collide.txt"));
}

// --write-file-probe <path> <text>: writes text as the file at path, as it is given, then reads it back; 0 when it reads
// back the same.
int app_write_file_probe(const char* path, const char* text)
{
	static const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL, 0, false};
	uint8_t back[256];
	sys_file file;
	size_t done = 0;
	size_t size = 0;
	if (sys_file_open(dd_string_cstr(path), mode, &file, NULL) != DD_OK)
	{
		return 2;
	}
	if (sys_file_write_at(&file, 0, st_bytes(text), &done, NULL) != DD_OK)
	{
		sys_file_close(&file);
		return 3;
	}
	sys_file_close(&file);
	if (sys_file_read_all(dd_string_cstr(path), dd_slice_u8_make(back, sizeof back), &size, NULL) != DD_OK)
	{
		return 4;
	}
	return st_eq(dd_view_u8_make(back, size), text) ? 0 : 5;
}

static const dd_test_case path_cases[] = {
	{"parts", path_parts},
	{"contains", path_contains_cases},
	{"keys", path_keys},
	{"temp_beside", path_temp_beside},
	{"temp_names_differ", path_temp_names_differ},
	{"temp_refusals", path_temp_refusals},
	{"long_paths", path_long_paths},
	{"long_relative_name", path_long_relative_name},
	{"long_dot_segments", path_long_dot_segments},
	{"publish_failures", path_publish_failures},
	{"publish_collision", path_publish_collision},
};

const dd_test_suite app_path_suite = {"path", path_cases, sizeof path_cases / sizeof path_cases[0]};

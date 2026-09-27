// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the settings store - the INI file's text, which is compared byte for byte, its reading, each value's type, the
// overlay over another store, the crash guards, a value read into the caller's buffer with the size it needs, the
// scratch a store takes from its allocator, and an INI store with each allocation refused. The registry and profile
// stores, which exist on Windows alone, are the platform suites' (app_platform_*_tests.c).

#include "app_tests.h"

#include <locale.h>
#include <stdio.h>

// A settings store with the block it lives in, which comes from alloc, as does the store's scratch.
typedef struct settings_store
{
	sys_settings_config config;
	const dd_allocator* alloc;
	void* block;
	size_t size;
	sys_settings* settings;
} settings_store;

static dd_string s_(const char* text)
{
	return dd_string_cstr(text);
}

static void store_close(settings_store* s)
{
	if (s->block != NULL)
	{
		dd_free(s->alloc, s->block, s->size);
	}
	s->block = NULL;
	s->settings = NULL;
}

static dd_status store_make(settings_store* s, const dd_allocator* alloc, const dd_allocator* scratch,
                            size_t max_entries)
{
	memset(s, 0, sizeof *s);
	s->config.max_entries = max_entries;
	s->config.max_bytes = 8192;
	s->config.alloc = scratch;
	s->alloc = alloc;
	s->size = sys_settings_size(&s->config);
	s->block = dd_alloc(alloc, s->size);
	return s->block != NULL ? DD_OK : DD_NO_MEMORY;
}

static dd_status store_ini(settings_store* s, const dd_allocator* alloc, dd_string path, size_t max_entries,
                           dd_error* error)
{
	dd_status status = store_make(s, alloc, alloc, max_entries);
	if (status == DD_OK)
	{
		status = sys_settings_open_ini(dd_slice_u8_make((uint8_t*)s->block, s->size), &s->config, path, &s->settings,
		                               error);
	}
	if (status != DD_OK)
	{
		store_close(s);
	}
	return status;
}

// Opens the INI store at path with the test's memory; false, with the test failed, when it does not open.
static bool open_ini(dd_test* t, settings_store* s, dd_string path, size_t max_entries)
{
	return DD_EXPECT_OK(t, store_ini(s, t->alloc, path, max_entries, NULL));
}

static bool open_overlay(dd_test* t, settings_store* s, sys_settings* beneath, const dd_allocator* scratch)
{
	dd_status status = store_make(s, t->alloc, scratch, 64);
	if (status == DD_OK)
	{
		status = sys_settings_open_overlay(dd_slice_u8_make((uint8_t*)s->block, s->size), &s->config, beneath,
		                                   &s->settings);
	}
	if (!DD_EXPECT_OK(t, status))
	{
		store_close(s);
		return false;
	}
	return true;
}

// The text a store holds, copied into storage; empty, with the test failed, when it does not read.
static dd_string read_text(dd_test* t, const sys_settings* settings, const char* section, const char* name,
                           dd_slice_u8 storage)
{
	dd_string value = {NULL, 0};
	(void)DD_EXPECT_OK(t, sys_settings_get_text(settings, s_(section), s_(name), storage, &value, NULL));
	return value;
}

// Whether the list a store holds is items, item for item, in order.
static bool list_is(dd_test* t, const sys_settings* settings, const char* section, const char* name,
                    const char* const* items, size_t count)
{
	dd_arena arena;
	dd_view_string list = {NULL, 0};
	bool same;
	dd_arena_init_growable(&arena, t->alloc, 0);
	same = DD_EXPECT_OK(t, sys_settings_get_list(settings, s_(section), s_(name), &arena, &list)) && list.len == count;
	for (size_t i = 0; same && i < count; ++i)
	{
		same = dd_string_eq(list.p[i], s_(items[i]));
	}
	dd_arena_free(&arena);
	return same;
}

static bool set_list(sys_settings* settings, const char* section, const char* name, const char* const* items,
                     size_t count)
{
	dd_string strings[8];
	for (size_t i = 0; i < count && i < 8; ++i)
	{
		strings[i] = s_(items[i]);
	}
	return count <= 8 && sys_settings_set_list(settings, s_(section), s_(name), (dd_view_string){strings, count});
}

// The file at path, read whole into buffer; empty, with the test failed, when it cannot be read.
static dd_view_u8 file_text(dd_test* t, dd_string path, uint8_t* buffer, size_t cap)
{
	return st_read_whole(t, path, dd_slice_u8_make(buffer, cap));
}

static bool bytes_hold(dd_view_u8 bytes, const char* text)
{
	const size_t n = strlen(text);
	for (size_t i = 0; i + n <= bytes.len; ++i)
	{
		if (memcmp(bytes.p + i, text, n) == 0)
		{
			return true;
		}
	}
	return false;
}

static void settings_round_trip(dd_test* t)
{
	static const char* const folders[] = {"", "C:\\My Photos", "say \"it's cheese\"", "a\r\nb\t", "", "  "};
	static const uint8_t blob[] = {0, 1, 2, 0xfe, 0xff};
	uint8_t storage[512];
	uint8_t buffer[16];
	uint8_t file[2048];
	st_path p;
	const dd_string path = st_path_in(t, &p, "types.ini");
	settings_store store;
	bool flag = false;
	uint32_t count = 0;
	int32_t negative = 0;
	int32_t smallest = 0;
	uint64_t wide = 0;
	int64_t low = 0;
	double scale = 0;
	dd_view_u8 bytes = {NULL, 0};
	if (!open_ini(t, &store, path, 64))
	{
		return;
	}
	// A file that is missing makes a new root.
	DD_EXPECT(t, sys_settings_root_created(store.settings));
	DD_EXPECT(t, sys_settings_set_bool(store.settings, s_("typed"), s_("flag"), true));
	DD_EXPECT(t, sys_settings_set_u32(store.settings, s_("typed"), s_("count"), UINT32_MAX));
	DD_EXPECT(t, sys_settings_set_i32(store.settings, s_("typed"), s_("negative"), -42));
	DD_EXPECT(t, sys_settings_set_i32(store.settings, s_("typed"), s_("smallest"), INT32_MIN));
	DD_EXPECT(t, sys_settings_set_u64(store.settings, s_("typed"), s_("wide"), UINT64_MAX));
	DD_EXPECT(t, sys_settings_set_i64(store.settings, s_("typed"), s_("low"), INT64_MIN));
	DD_EXPECT(t, sys_settings_set_f64(store.settings, s_("typed"), s_("scale"), 0.1));
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_("typed"), s_("path"), s_("C:\\My Photos")));
	DD_EXPECT(t, sys_settings_set_bytes(store.settings, s_("typed"), s_("blob"), dd_view_u8_make(blob, sizeof blob)));
	DD_EXPECT(t, set_list(store.settings, "typed", "folders", folders, sizeof folders / sizeof folders[0]));
	store_close(&store);

	if (!open_ini(t, &store, path, 64))
	{
		return;
	}
	// A file that exists is not a new root; every value reads back as it was written.
	DD_EXPECT(t, !sys_settings_root_created(store.settings));
	DD_EXPECT(t, sys_settings_get_bool(store.settings, s_("typed"), s_("flag"), &flag) && flag);
	DD_EXPECT(t, sys_settings_get_u32(store.settings, s_("typed"), s_("count"), &count) && count == UINT32_MAX);
	DD_EXPECT(t, sys_settings_get_i32(store.settings, s_("typed"), s_("negative"), &negative));
	DD_EXPECT_EQ_I64(t, -42, negative);
	DD_EXPECT(t, sys_settings_get_i32(store.settings, s_("typed"), s_("smallest"), &smallest));
	DD_EXPECT_EQ_I64(t, INT32_MIN, smallest);
	DD_EXPECT(t, sys_settings_get_u64(store.settings, s_("typed"), s_("wide"), &wide) && wide == UINT64_MAX);
	DD_EXPECT(t, sys_settings_get_i64(store.settings, s_("typed"), s_("low"), &low));
	DD_EXPECT_EQ_I64(t, INT64_MIN, low);
	DD_EXPECT(t, sys_settings_get_f64(store.settings, s_("typed"), s_("scale"), &scale) && scale == 0.1);
	DD_EXPECT_STR(t, "C:\\My Photos",
	              read_text(t, store.settings, "typed", "path", dd_slice_u8_make(storage, sizeof storage)));
	DD_EXPECT_OK(t, sys_settings_get_bytes(store.settings, s_("typed"), s_("blob"),
	                                       dd_slice_u8_make(buffer, sizeof buffer), &bytes, NULL));
	DD_EXPECT_BYTES(t, dd_view_u8_make(blob, sizeof blob), bytes);
	// The list reads back item for item, with its quotes, line break and empty items, kept in the versioned JSON form.
	DD_EXPECT(t, list_is(t, store.settings, "typed", "folders", folders, sizeof folders / sizeof folders[0]));
	DD_EXPECT(t, bytes_hold(file_text(t, path, file, sizeof file), "folders=@list/1:["));
	store_close(&store);
}

static void settings_exact_file(dd_test* t)
{
	static const char expected[] = "[]\nroot=r\n\n[a]\nb=x\n\n[esc]\nv=cr"
								   "\x10"
								   "rlf"
								   "\x10"
								   "ndle"
								   "\x10\x10"
								   "end\n\n[lines]\nvalue=first"
								   "\x10"
								   "nsecond=line\n\n[view]\nzoom=3\n\n";
	uint8_t file[512];
	st_path p;
	const dd_string path = st_path_in(t, &p, "exact.ini");
	settings_store store;
	if (!open_ini(t, &store, path, 64))
	{
		return;
	}
	DD_EXPECT(t, sys_settings_set_u32(store.settings, s_("view"), s_("zoom"), 3));
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_("lines"), s_("value"), s_("first\nsecond=line")));
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_("esc"), s_("v"),
	                                   s_("cr\rlf\ndle"
	                                      "\x10"
	                                      "end")));
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_("a"), s_("b"), s_("x")));
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_(""), s_("root"), s_("r")));
	store_close(&store);
	// The file is sorted by section, with DLE escapes for carriage return, line feed and DLE, and blank lines.
	DD_EXPECT_BYTES(t, st_bytes(expected), file_text(t, path, file, sizeof file));
}

// A value set to what the file already holds writes nothing: the file is not restaged and replaced. A new value is.
static void settings_unchanged_not_rewritten(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "unchanged.ini");
	settings_store store;
	sys_path_state first;
	sys_path_state again;
	sys_path_state changed;
	if (!open_ini(t, &store, path, 64))
	{
		return;
	}
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_("a"), s_("b"), s_("same")));
	DD_EXPECT_OK(t, sys_path_state_get(path, &first, NULL));
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_("a"), s_("b"), s_("same")));
	DD_EXPECT_OK(t, sys_path_state_get(path, &again, NULL));
	DD_EXPECT_EQ_U64(t, first.index, again.index);
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_("a"), s_("b"), s_("other")));
	DD_EXPECT_OK(t, sys_path_state_get(path, &changed, NULL));
	DD_EXPECT(t, changed.index != first.index);
	store_close(&store);
}

static void settings_reads_crlf(dd_test* t)
{
	uint8_t storage[64];
	uint8_t buffer[64];
	st_path p;
	const dd_string path = st_path_in(t, &p, "read.ini");
	settings_store store;
	uint32_t count = 0;
	dd_string missing = {NULL, 0};
	if (!sys_test_temp_write(t, path,
	                         st_bytes("; a comment=1\r\n# another=2\r\n[general]\r\nname=Alice   \r\ncount=7\r\n\r\n"
	                                  "[ spaced ]\r\nkey=value\r\nno equals line\r\n")) ||
	    !open_ini(t, &store, path, 64))
	{
		return;
	}
	// An existing file is read, not replaced; trailing spaces in values are preserved; a CRLF line's value reads without its return.
	DD_EXPECT(t, !sys_settings_root_created(store.settings));
	DD_EXPECT_STR(t, "Alice   ",
	              read_text(t, store.settings, "general", "name", dd_slice_u8_make(storage, sizeof storage)));
	DD_EXPECT(t, sys_settings_get_u32(store.settings, s_("general"), s_("count"), &count) && count == 7);
	// A section keeps its spaces; a line without an equals sign is not a setting; ';' and '#' begin comments.
	DD_EXPECT_STR(t, "value",
	              read_text(t, store.settings, " spaced ", "key", dd_slice_u8_make(storage, sizeof storage)));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_settings_get_text(store.settings, s_(" spaced "), s_("no equals line"),
	                                       dd_slice_u8_make(buffer, sizeof buffer), &missing, NULL));
	DD_EXPECT(t, !sys_settings_get_u32(store.settings, s_(""), s_("; a comment"), &count));
	DD_EXPECT(t, !sys_settings_get_u32(store.settings, s_(""), s_("# another"), &count));
	store_close(&store);
}

static void settings_overlay(dd_test* t)
{
	static const char* const list[] = {"", "a \"b' c"};
	uint8_t before[256];
	uint8_t after[256];
	st_path p;
	const dd_string path = st_path_in(t, &p, "beneath.ini");
	settings_store beneath;
	settings_store overlay;
	settings_store empty;
	dd_view_u8 was;
	uint32_t zoom = 0;
	if (!open_ini(t, &beneath, path, 64))
	{
		return;
	}
	DD_EXPECT(t, sys_settings_set_u32(beneath.settings, s_("view"), s_("zoom"), 3));
	store_close(&beneath);
	was = file_text(t, path, before, sizeof before);
	if (!open_ini(t, &beneath, path, 64))
	{
		return;
	}
	if (!open_overlay(t, &overlay, beneath.settings, t->alloc))
	{
		store_close(&beneath);
		return;
	}
	// The overlay reads what is beneath, keeps a change and reads it back; the store and file beneath keep theirs.
	DD_EXPECT(t, sys_settings_get_u32(overlay.settings, s_("view"), s_("zoom"), &zoom) && zoom == 3);
	DD_EXPECT(t, sys_settings_set_u32(overlay.settings, s_("view"), s_("zoom"), 5));
	DD_EXPECT(t, sys_settings_get_u32(overlay.settings, s_("view"), s_("zoom"), &zoom) && zoom == 5);
	DD_EXPECT(t, sys_settings_get_u32(beneath.settings, s_("view"), s_("zoom"), &zoom) && zoom == 3);
	DD_EXPECT_BYTES(t, was, file_text(t, path, after, sizeof after));
	// An overlay keeps a list as it was given.
	DD_EXPECT(t, set_list(overlay.settings, "view", "folders", list, 2) &&
	                 list_is(t, overlay.settings, "view", "folders", list, 2));
	// A value of another kind is kept, and hides the one beneath, which the store beneath still has.
	DD_EXPECT(t, sys_settings_set_text(overlay.settings, s_("view"), s_("zoom"), s_("seven")));
	DD_EXPECT(t, !sys_settings_get_u32(overlay.settings, s_("view"), s_("zoom"), &zoom));
	DD_EXPECT(t, sys_settings_get_u32(beneath.settings, s_("view"), s_("zoom"), &zoom) && zoom == 3);
	store_close(&overlay);
	store_close(&beneath);
	// An overlay over nothing starts empty, and keeps what is written to read back.
	if (open_overlay(t, &empty, NULL, t->alloc))
	{
		DD_EXPECT(t, !sys_settings_get_u32(empty.settings, s_("view"), s_("zoom"), &zoom));
		DD_EXPECT(t, sys_settings_set_u32(empty.settings, s_("view"), s_("zoom"), 9));
		DD_EXPECT(t, sys_settings_get_u32(empty.settings, s_("view"), s_("zoom"), &zoom) && zoom == 9);
		store_close(&empty);
	}
}

static void settings_crash_guards(dd_test* t)
{
	uint8_t file[256];
	st_path p;
	const dd_string path = st_path_in(t, &p, "guards.ini");
	settings_store store;
	if (!open_ini(t, &store, path, 64))
	{
		return;
	}
	// A guard is set and reads back as set; the other is clear; the guard is kept in the crash section.
	DD_EXPECT(t, sys_guard_set(store.settings, SYS_GUARD_GPU_RENDER, true));
	DD_EXPECT(t, sys_guard_read(store.settings, SYS_GUARD_GPU_RENDER));
	DD_EXPECT(t, !sys_guard_read(store.settings, SYS_GUARD_HW_VIDEO_DECODE));
	DD_EXPECT_BYTES(t, st_bytes("[crash]\ngpu_render_active=1\n\n"), file_text(t, path, file, sizeof file));
	// A clean shutdown clears it; both guards are kept, in name order.
	DD_EXPECT(t, sys_guard_set(store.settings, SYS_GUARD_GPU_RENDER, false));
	DD_EXPECT(t, sys_guard_set(store.settings, SYS_GUARD_HW_VIDEO_DECODE, true));
	DD_EXPECT_BYTES(t, st_bytes("[crash]\ngpu_render_active=0\nhw_decode_active=1\n\n"),
	                file_text(t, path, file, sizeof file));
	store_close(&store);
	// A guard still set at the next launch says the run crashed; a cleared guard stays clear.
	if (open_ini(t, &store, path, 64))
	{
		DD_EXPECT(t, sys_guard_read(store.settings, SYS_GUARD_HW_VIDEO_DECODE));
		DD_EXPECT(t, !sys_guard_read(store.settings, SYS_GUARD_GPU_RENDER));
		store_close(&store);
	}
	// Suppression and failure are for this process alone.
	DD_EXPECT(t, !sys_guard_suppressed(SYS_GUARD_HW_VIDEO_DECODE));
	sys_guard_suppress(SYS_GUARD_HW_VIDEO_DECODE, true);
	DD_EXPECT(t, sys_guard_suppressed(SYS_GUARD_HW_VIDEO_DECODE));
	sys_guard_suppress(SYS_GUARD_HW_VIDEO_DECODE, false);
	DD_EXPECT(t, !sys_guard_suppressed(SYS_GUARD_HW_VIDEO_DECODE));
	DD_EXPECT(t, !sys_guard_failed(SYS_GUARD_GPU_RENDER));
	sys_guard_fail(SYS_GUARD_GPU_RENDER);
	DD_EXPECT(t, sys_guard_failed(SYS_GUARD_GPU_RENDER));
}

static void settings_missing_and_too_small(dd_test* t)
{
	uint8_t buffer[16];
	uint8_t four[4];
	st_path p;
	settings_store store;
	bool flag = true;
	uint32_t number = 9;
	dd_string text = {NULL, 0};
	dd_view_u8 bytes = {NULL, 0};
	dd_view_string list = {NULL, 0};
	dd_arena arena;
	size_t needed = 99;
	if (!open_ini(t, &store, st_path_in(t, &p, "missing.ini"), 64))
	{
		return;
	}
	// A missing value is not read, and leaves what it would have written as it was.
	DD_EXPECT(t, !sys_settings_get_bool(store.settings, s_("nothing"), s_("flag"), &flag) && flag);
	DD_EXPECT(t, !sys_settings_get_u32(store.settings, s_("nothing"), s_("count"), &number) && number == 9);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_settings_get_text(store.settings, s_("nothing"), s_("name"),
	                                       dd_slice_u8_make(buffer, sizeof buffer), &text, NULL));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_settings_get_bytes(store.settings, s_("nothing"), s_("blob"),
	                                        dd_slice_u8_make(buffer, sizeof buffer), &bytes, NULL));
	dd_arena_init_growable(&arena, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_settings_get_list(store.settings, s_("nothing"), s_("items"), &arena, &list));
	dd_arena_free(&arena);
	// A text that does not fit answers too small, writes nothing to the value, and says the size it needs.
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_("a"), s_("long"), s_("0123456789")));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 sys_settings_get_text(store.settings, s_("a"), s_("long"), dd_slice_u8_make(four, sizeof four),
	                                       &text, &needed));
	DD_EXPECT_EQ_U64(t, 0, text.len);
	DD_EXPECT_EQ_U64(t, 10, needed);
	// An empty text is read back as present.
	DD_EXPECT(t, sys_settings_set_text(store.settings, s_("a"), s_("empty"), s_("")));
	needed = 99;
	DD_EXPECT_OK(t, sys_settings_get_text(store.settings, s_("a"), s_("empty"), dd_slice_u8_make(NULL, 0), &text,
	                                      &needed));
	DD_EXPECT_EQ_U64(t, 0, text.len);
	DD_EXPECT_EQ_U64(t, 0, needed);
	store_close(&store);
}

// A value is asked for with no storage, which says its size, then read into storage of that size.
static void settings_needed_then_read(dd_test* t)
{
	static const uint8_t blob[] = {0, 1, 2, 0xfe, 0xff};
	uint8_t storage[10];
	st_path p;
	settings_store stores[2];
	dd_string text = {NULL, 0};
	dd_view_u8 bytes = {NULL, 0};
	size_t needed = 0;
	if (!open_ini(t, &stores[0], st_path_in(t, &p, "needed.ini"), 64))
	{
		return;
	}
	if (!open_overlay(t, &stores[1], NULL, t->alloc))
	{
		store_close(&stores[0]);
		return;
	}
	// The INI store keeps text and base64; the overlay keeps both as they are given. Each says the size alike.
	for (size_t i = 0; i < 2; ++i)
	{
		sys_settings* settings = stores[i].settings;
		DD_EXPECT(t, sys_settings_set_text(settings, s_("a"), s_("t"), s_("0123456789")));
		DD_EXPECT(t, sys_settings_set_bytes(settings, s_("a"), s_("b"), dd_view_u8_make(blob, sizeof blob)));
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 sys_settings_get_text(settings, s_("a"), s_("t"), dd_slice_u8_make(NULL, 0), &text, &needed));
		DD_EXPECT_EQ_U64(t, 10, needed);
		if (needed <= sizeof storage)
		{
			DD_EXPECT_OK(t, sys_settings_get_text(settings, s_("a"), s_("t"), dd_slice_u8_make(storage, needed), &text,
			                                      &needed));
			DD_EXPECT_STR(t, "0123456789", text);
		}
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 sys_settings_get_bytes(settings, s_("a"), s_("b"), dd_slice_u8_make(NULL, 0), &bytes,
		                                        &needed));
		DD_EXPECT_EQ_U64(t, sizeof blob, needed);
		if (needed <= sizeof storage)
		{
			DD_EXPECT_OK(t, sys_settings_get_bytes(settings, s_("a"), s_("b"), dd_slice_u8_make(storage, needed),
			                                       &bytes, &needed));
			DD_EXPECT_BYTES(t, dd_view_u8_make(blob, sizeof blob), bytes);
		}
	}
	store_close(&stores[1]);
	store_close(&stores[0]);
}

static void settings_entry_limit(dd_test* t)
{
	uint8_t file[128];
	st_path p;
	const dd_string path = st_path_in(t, &p, "limit.ini");
	settings_store store;
	if (!open_ini(t, &store, path, 2))
	{
		return;
	}
	DD_EXPECT(t, sys_settings_set_u32(store.settings, s_("s"), s_("a"), 1));
	DD_EXPECT(t, sys_settings_set_u32(store.settings, s_("s"), s_("b"), 2));
	// A third value is refused at the entry limit, and the file is left as it was.
	DD_EXPECT(t, !sys_settings_set_u32(store.settings, s_("s"), s_("c"), 3));
	DD_EXPECT_BYTES(t, st_bytes("[s]\na=1\nb=2\n\n"), file_text(t, path, file, sizeof file));
	// A value already held is replaced at the limit, and the file shows the replacement.
	DD_EXPECT(t, sys_settings_set_u32(store.settings, s_("s"), s_("a"), 5));
	DD_EXPECT_BYTES(t, st_bytes("[s]\na=5\nb=2\n\n"), file_text(t, path, file, sizeof file));
	store_close(&store);
}

static void settings_bytes_base64(dd_test* t)
{
	static const uint8_t blob[] = {0, 1, 2, 0xfe, 0xff};
	uint8_t file[128];
	uint8_t buffer[16];
	st_path p;
	const dd_string path = st_path_in(t, &p, "bytes.ini");
	settings_store store;
	dd_view_u8 bytes = {NULL, 0};
	if (!open_ini(t, &store, path, 64))
	{
		return;
	}
	DD_EXPECT(t, sys_settings_set_bytes(store.settings, s_("bytes"), s_("blob"), dd_view_u8_make(blob, sizeof blob)));
	store_close(&store);
	// Bytes are kept as base64 text, and decode to the bytes written.
	DD_EXPECT_BYTES(t, st_bytes("[bytes]\nblob=AAEC/v8=\n\n"), file_text(t, path, file, sizeof file));
	if (open_ini(t, &store, path, 64))
	{
		DD_EXPECT_OK(t, sys_settings_get_bytes(store.settings, s_("bytes"), s_("blob"),
		                                       dd_slice_u8_make(buffer, sizeof buffer), &bytes, NULL));
		DD_EXPECT_BYTES(t, dd_view_u8_make(blob, sizeof blob), bytes);
		store_close(&store);
	}
}

static void settings_list_json(dd_test* t)
{
	static const char* const list[] = {"a\"b", "c\\d", "e\nf", ""};
	uint8_t file[256];
	st_path p;
	const dd_string path = st_path_in(t, &p, "lists.ini");
	settings_store store;
	if (!open_ini(t, &store, path, 64))
	{
		return;
	}
	DD_EXPECT(t, set_list(store.settings, "lists", "folders", list, 4));
	store_close(&store);
	// The list is JSON after a version tag, with its escapes, and reads back item for item.
	DD_EXPECT_BYTES(t, st_bytes("[lists]\nfolders=@list/1:[\"a\\\"b\",\"c\\\\d\",\"e\\nf\",\"\"]\n\n"),
	                file_text(t, path, file, sizeof file));
	if (open_ini(t, &store, path, 64))
	{
		DD_EXPECT(t, list_is(t, store.settings, "lists", "folders", list, 4));
		// An empty list is written, and reads back empty.
		DD_EXPECT(t, sys_settings_set_list(store.settings, s_("lists"), s_("none"), (dd_view_string){NULL, 0}));
		store_close(&store);
	}
	if (open_ini(t, &store, path, 64))
	{
		DD_EXPECT(t, list_is(t, store.settings, "lists", "none", NULL, 0));
		store_close(&store);
	}
}

static void settings_numbers_shortest(dd_test* t)
{
	uint8_t file[128];
	st_path p;
	const dd_string path = st_path_in(t, &p, "numbers.ini");
	settings_store store;
	double value = 0;
	if (!open_ini(t, &store, path, 64))
	{
		return;
	}
	DD_EXPECT(t, sys_settings_set_f64(store.settings, s_("f"), s_("a"), 0.1));
	DD_EXPECT(t, sys_settings_set_f64(store.settings, s_("f"), s_("b"), 1.0 / 3.0));
	DD_EXPECT(t, sys_settings_set_f64(store.settings, s_("f"), s_("c"), 1e100));
	DD_EXPECT(t, sys_settings_set_f64(store.settings, s_("f"), s_("d"), -2.5));
	store_close(&store);
	// Each number is written as its shortest text, and reads back exactly.
	DD_EXPECT_BYTES(t, st_bytes("[f]\na=0.1\nb=0.3333333333333333\nc=1e+100\nd=-2.5\n\n"),
	                file_text(t, path, file, sizeof file));
	if (open_ini(t, &store, path, 64))
	{
		DD_EXPECT(t, sys_settings_get_f64(store.settings, s_("f"), s_("b"), &value) && value == 1.0 / 3.0);
		DD_EXPECT(t, sys_settings_get_f64(store.settings, s_("f"), s_("c"), &value) && value == 1e100);
		store_close(&store);
	}
}

static void settings_legacy_extremes(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "legacy.ini");
	settings_store store;
	int32_t minus = 0;
	uint64_t big = 0;
	int64_t signed_value = 0;
	if (!sys_test_temp_write(t, path,
	                         st_bytes("[legacy]\nminus=-17\nbig=18446744073709551615\nsigned=-5000000000\n\n")) ||
	    !open_ini(t, &store, path, 64))
	{
		return;
	}
	// A signed number written as text, the largest unsigned number and a negative 64-bit number read back.
	DD_EXPECT(t, sys_settings_get_i32(store.settings, s_("legacy"), s_("minus"), &minus) && minus == -17);
	DD_EXPECT(t, sys_settings_get_u64(store.settings, s_("legacy"), s_("big"), &big) && big == UINT64_MAX);
	DD_EXPECT(t, sys_settings_get_i64(store.settings, s_("legacy"), s_("signed"), &signed_value) &&
	                 signed_value == INT64_C(-5000000000));
	store_close(&store);
}

// An INI store needs an allocator for its scratch, and every store a block of the size asked, aligned to 8.
static void settings_open_refusals(dd_test* t)
{
	static uint64_t block[4];
	st_path p;
	const dd_string path = st_path_in(t, &p, "refusals.ini");
	settings_store store;
	sys_settings* settings = NULL;
	if (!DD_EXPECT_OK(t, store_make(&store, t->alloc, NULL, 64)))
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_settings_open_ini(dd_slice_u8_make((uint8_t*)store.block, store.size), &store.config, path,
	                                       &settings, NULL));
	store.config.alloc = t->alloc;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_settings_open_ini(dd_slice_u8_make((uint8_t*)store.block, store.size - 1), &store.config, path,
	                                       &settings, NULL));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 sys_settings_open_overlay(dd_slice_u8_make((uint8_t*)block, sizeof block), &store.config, NULL,
	                                           &settings));
	DD_EXPECT(t, settings == NULL);
	store_close(&store);
}

static void settings_ini_rejects_partial_load(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "over-capacity.ini");
	const dd_view_u8 original = st_bytes("[view]\na=one\nb=two\n");
	uint8_t file[64];
	dd_error error = {0};
	if (!sys_test_temp_write(t, path, original))
	{
		return;
	}
	for (size_t entries = 1; entries <= 2; ++entries)
	{
		settings_store store;
		if (!DD_EXPECT_OK(t, store_make(&store, t->alloc, t->alloc, entries)))
		{
			return;
		}
		if (entries == 2)
		{
			store.config.max_bytes = 10; // One key and value fit, but not both.
		}
		DD_EXPECT_STATUS(t, DD_LIMIT,
		                 sys_settings_open_ini(dd_slice_u8_make((uint8_t*)store.block, store.size), &store.config, path,
		                                       &store.settings, &error));
		DD_EXPECT(t, store.settings == NULL);
		DD_EXPECT_BYTES(t, original, file_text(t, path, file, sizeof file));
		store_close(&store);
	}
}

// A store with no allocator encodes no more than 2 KiB of text; with one, it encodes what its bytes hold.
static void settings_scratch_from_allocator(dd_test* t)
{
	static char item[1001];
	const char* const items[] = {item, item, item};
	settings_store bounded;
	settings_store grown;
	memset(item, 'x', sizeof item - 1);
	if (!open_overlay(t, &bounded, NULL, NULL))
	{
		return;
	}
	if (open_overlay(t, &grown, NULL, t->alloc))
	{
		DD_EXPECT(t, set_list(bounded.settings, "view", "small", items, 1));
		DD_EXPECT(t, !set_list(bounded.settings, "view", "large", items, 3));
		DD_EXPECT(t, set_list(grown.settings, "view", "large", items, 3) &&
		                 list_is(t, grown.settings, "view", "large", items, 3));
		store_close(&grown);
	}
	store_close(&bounded);
}

typedef struct settings_refusal
{
	dd_string folder;
	uint32_t run;
} settings_refusal;

static dd_status settings_ini_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	static const uint8_t blob[] = {1, 2, 3};
	static const char* const items[] = {"one", "two"};
	settings_refusal* refusal = (settings_refusal*)ctx;
	char name[64];
	st_path p;
	settings_store store;
	dd_arena arena;
	dd_view_string list = {NULL, 0};
	dd_string strings[2] = {s_(items[0]), s_(items[1])};
	dd_string path;
	dd_status status;
	(void)snprintf(name, sizeof name, "refused-%u.ini", (unsigned int)refusal->run++);
	path = st_join(t, &p, refusal->folder, name);
	status = store_ini(&store, alloc, path, 16, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	if (!sys_settings_set_u32(store.settings, s_("a"), s_("n"), 7) ||
	    !sys_settings_set_bytes(store.settings, s_("a"), s_("b"), dd_view_u8_make(blob, sizeof blob)) ||
	    !sys_settings_set_list(store.settings, s_("a"), s_("list"), (dd_view_string){strings, 2}))
	{
		store_close(&store);
		return DD_NO_MEMORY;
	}
	store_close(&store);
	// Read back, with the file's text in the store's scratch and the list in an arena of the same allocator.
	status = store_ini(&store, alloc, path, 16, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	dd_arena_init_growable(&arena, alloc, 256);
	status = sys_settings_get_list(store.settings, s_("a"), s_("list"), &arena, &list);
	if (status == DD_OK)
	{
		DD_EXPECT(t, list.len == 2 && dd_string_eq(list.p[0], strings[0]) && dd_string_eq(list.p[1], strings[1]));
	}
	dd_arena_free(&arena);
	store_close(&store);
	return status;
}

static void settings_ini_refused(dd_test* t)
{
	st_path p;
	settings_refusal refusal;
	refusal.folder = st_dir(t, &p, "settings-refused");
	refusal.run = 0;
	if (refusal.folder.len != 0)
	{
		dd_test_refuse_each(t, settings_ini_once, &refusal);
	}
}

// Values that grow, again and again, take many times the store's bytes over its life: the space each leaves is reclaimed.
static void settings_values_grow(dd_test* t)
{
	static char text[401];
	uint8_t storage[512];
	st_path p;
	const dd_string path = st_path_in(t, &p, "grow.ini");
	settings_store store;
	memset(text, 'g', sizeof text - 1);
	if (!open_ini(t, &store, path, 16))
	{
		return;
	}
	sys_settings_begin(store.settings);
	bool all = true;
	for (size_t n = 1; n < sizeof text; ++n)
	{
		all = all &&
		      sys_settings_set_text(store.settings, s_("grow"), s_("a"), dd_string_make((const uint8_t*)text, n));
		all = all && sys_settings_set_u32(store.settings, s_("grow"), s_("count"), (uint32_t)n);
	}
	DD_EXPECT(t, all);
	DD_EXPECT_OK(t, sys_settings_commit(store.settings, NULL));
	store_close(&store);
	if (open_ini(t, &store, path, 16))
	{
		uint32_t count = 0;
		DD_EXPECT(t, sys_settings_get_u32(store.settings, s_("grow"), s_("count"), &count));
		DD_EXPECT_EQ_U64(t, sizeof text - 1, count);
		DD_EXPECT_EQ_U64(t, sizeof text - 1,
		                 read_text(t, store.settings, "grow", "a", dd_slice_u8_make(storage, sizeof storage)).len);
		store_close(&store);
	}
}

// The changes of a batch are written once, at the outermost commit.
static void settings_batch(dd_test* t)
{
	st_path p;
	const dd_string path = st_path_in(t, &p, "batch.ini");
	settings_store store;
	sys_path_state first;
	sys_path_state during;
	sys_path_state after;
	uint32_t value = 0;
	if (!open_ini(t, &store, path, 16))
	{
		return;
	}
	DD_EXPECT(t, sys_settings_set_u32(store.settings, s_("a"), s_("one"), 1));
	DD_EXPECT_OK(t, sys_path_state_get(path, &first, NULL));
	sys_settings_begin(store.settings);
	sys_settings_begin(store.settings);
	DD_EXPECT(t, sys_settings_set_u32(store.settings, s_("a"), s_("two"), 2));
	DD_EXPECT(t, sys_settings_set_u32(store.settings, s_("a"), s_("three"), 3));
	DD_EXPECT_OK(t, sys_settings_commit(store.settings, NULL));
	DD_EXPECT(t, sys_settings_get_u32(store.settings, s_("a"), s_("three"), &value) && value == 3);
	DD_EXPECT_OK(t, sys_path_state_get(path, &during, NULL));
	DD_EXPECT_EQ_U64(t, first.index, during.index);
	DD_EXPECT_OK(t, sys_settings_commit(store.settings, NULL));
	DD_EXPECT_OK(t, sys_path_state_get(path, &after, NULL));
	DD_EXPECT(t, after.index != first.index);
	// A commit with nothing set writes nothing.
	sys_settings_begin(store.settings);
	DD_EXPECT_OK(t, sys_settings_commit(store.settings, NULL));
	DD_EXPECT_OK(t, sys_path_state_get(path, &during, NULL));
	DD_EXPECT_EQ_U64(t, after.index, during.index);
	store_close(&store);
	if (open_ini(t, &store, path, 16))
	{
		DD_EXPECT(t, sys_settings_get_u32(store.settings, s_("a"), s_("two"), &value) && value == 2);
		DD_EXPECT(t, sys_settings_get_u32(store.settings, s_("a"), s_("three"), &value) && value == 3);
		store_close(&store);
	}
}

// Two stores over one file, as two instances of an application keep: each write keeps what the other wrote, and the
// value set last wins.
static void settings_stores_merge(dd_test* t)
{
	uint8_t storage[64];
	st_path p;
	const dd_string path = st_path_in(t, &p, "shared.ini");
	settings_store first;
	settings_store second;
	settings_store reader;
	if (!open_ini(t, &first, path, 16))
	{
		return;
	}
	if (open_ini(t, &second, path, 16))
	{
		DD_EXPECT(t, sys_settings_set_text(first.settings, s_("a"), s_("first"), s_("1")));
		DD_EXPECT(t, sys_settings_set_text(first.settings, s_("a"), s_("both"), s_("first")));
		DD_EXPECT(t, sys_settings_set_text(second.settings, s_("a"), s_("second"), s_("2")));
		DD_EXPECT(t, sys_settings_set_text(second.settings, s_("a"), s_("both"), s_("second")));
		DD_EXPECT(t, sys_settings_set_text(first.settings, s_("a"), s_("later"), s_("3")));
		if (open_ini(t, &reader, path, 16))
		{
			const dd_slice_u8 room = dd_slice_u8_make(storage, sizeof storage);
			DD_EXPECT_STR(t, "1", read_text(t, reader.settings, "a", "first", room));
			DD_EXPECT_STR(t, "2", read_text(t, reader.settings, "a", "second", room));
			DD_EXPECT_STR(t, "3", read_text(t, reader.settings, "a", "later", room));
			DD_EXPECT_STR(t, "second", read_text(t, reader.settings, "a", "both", room));
			store_close(&reader);
		}
		store_close(&second);
	}
	store_close(&first);
}

// A number is written and read with a point whatever the C locale's decimal separator is.
static void settings_numbers_any_locale(dd_test* t)
{
	static const char* const comma_locales[] = {"de-DE", "de_DE.UTF-8", "de_DE", "fr_FR.UTF-8"};
	uint8_t file[256];
	char was[128];
	st_path p;
	const dd_string path = st_path_in(t, &p, "locale.ini");
	settings_store store;
	double value = 0;
	const char* current = setlocale(LC_NUMERIC, NULL);
	(void)snprintf(was, sizeof was, "%s", current != NULL ? current : "C");
	for (size_t i = 0; i < sizeof comma_locales / sizeof comma_locales[0]; ++i)
	{
		if (setlocale(LC_NUMERIC, comma_locales[i]) != NULL)
		{
			break;
		}
	}
	if (open_ini(t, &store, path, 16))
	{
		DD_EXPECT(t, sys_settings_set_f64(store.settings, s_("n"), s_("half"), 1.5));
		DD_EXPECT(t, sys_settings_set_text(store.settings, s_("n"), s_("quarter"), s_("2.25")));
		DD_EXPECT(t, sys_settings_get_f64(store.settings, s_("n"), s_("half"), &value) && value == 1.5);
		DD_EXPECT(t, sys_settings_get_f64(store.settings, s_("n"), s_("quarter"), &value) && value == 2.25);
		DD_EXPECT(t, bytes_hold(file_text(t, path, file, sizeof file), "half=1.5"));
		store_close(&store);
	}
	(void)setlocale(LC_NUMERIC, was);
}

// The stages a crashed write left beside the file are deleted at open; another file that only looks like one is not.
static void settings_sweeps_stages(dd_test* t)
{
	st_path p;
	st_path stage;
	st_path other;
	sys_file_info info;
	settings_store store;
	const dd_string path = st_path_in(t, &p, "swept.ini");
	const dd_string stage_path = st_path_in(t, &stage, ".swept.ini.tmp-0123abcd.tmp");
	const dd_string other_path = st_path_in(t, &other, ".swept.ini.tmp-0123abcg.tmp");
	if (!sys_test_temp_write(t, stage_path, st_bytes("half")) || !sys_test_temp_write(t, other_path, st_bytes("keep")))
	{
		return;
	}
	if (open_ini(t, &store, path, 16))
	{
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, sys_path_info(stage_path, &info, NULL));
		DD_EXPECT_OK(t, sys_path_info(other_path, &info, NULL));
		store_close(&store);
	}
}

// A file that is there and cannot be read, here because it is longer than a store reads, is not written over; the value
// stays to be written, and setting it again writes it once the file can be read.
static void settings_unreadable_file_kept(dd_test* t)
{
	enum
	{
		TOO_LONG = 64 * 1024 * 1024 + 1
	};
	st_path p;
	uint8_t storage[1024];
	settings_store store;
	sys_file file;
	sys_file_info info;
	const dd_string path = st_path_in(t, &p, "unreadable.ini");
	const sys_open_mode create = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL, 0, false};
	if (!open_ini(t, &store, path, 16))
	{
		return;
	}
	if (DD_EXPECT_OK(t, sys_file_open(path, create, &file, NULL)))
	{
		DD_EXPECT_OK(t, sys_file_set_size(&file, TOO_LONG, NULL));
		sys_file_close(&file);
		DD_EXPECT(t, !sys_settings_set_text(store.settings, s_("a"), s_("mine"), s_("1")));
		DD_EXPECT(t, DD_EXPECT_OK(t, sys_path_info(path, &info, NULL)) && info.size == TOO_LONG);

		if (sys_test_temp_write(t, path, st_bytes("[a]\nother=2\n")))
		{
			DD_EXPECT(t, sys_settings_set_text(store.settings, s_("a"), s_("mine"), s_("1")));
			const dd_view_u8 text = file_text(t, path, storage, sizeof storage);
			DD_EXPECT(t, bytes_hold(text, "mine=1"));
			DD_EXPECT(t, bytes_hold(text, "other=2"));
		}
	}
	store_close(&store);
}

static const dd_test_case settings_cases[] = {
	{"round_trip", settings_round_trip},
	{"exact_file", settings_exact_file},
	{"unchanged_not_rewritten", settings_unchanged_not_rewritten},
	{"reads_crlf", settings_reads_crlf},
	{"overlay", settings_overlay},
	{"crash_guards", settings_crash_guards},
	{"missing_and_too_small", settings_missing_and_too_small},
	{"needed_then_read", settings_needed_then_read},
	{"entry_limit", settings_entry_limit},
	{"bytes_base64", settings_bytes_base64},
	{"list_json", settings_list_json},
	{"numbers_shortest", settings_numbers_shortest},
	{"legacy_extremes", settings_legacy_extremes},
	{"open_refusals", settings_open_refusals},
	{"ini_rejects_partial_load", settings_ini_rejects_partial_load},
	{"scratch_from_allocator", settings_scratch_from_allocator},
	{"ini_refused", settings_ini_refused},
	{"values_grow", settings_values_grow},
	{"batch", settings_batch},
	{"stores_merge", settings_stores_merge},
	{"numbers_any_locale", settings_numbers_any_locale},
	{"sweeps_stages", settings_sweeps_stages},
	{"unreadable_file_kept", settings_unreadable_file_kept},
};

const dd_test_suite app_settings_suite = {"settings", settings_cases, sizeof settings_cases / sizeof settings_cases[0]};

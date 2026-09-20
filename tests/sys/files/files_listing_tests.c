// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the listing suite - a folder's entries with their state, a path's state, the wildcard selection of a tree,
// a folder's summary, the rules for names and the canonical form of a path, and the listing's packed block: into the
// caller's buffer, refused with its size, copied and checked, and with each allocation refused in turn.

#include "files_tests.h"

// Lists folder with the test's memory: the block, to free with dd_block_free, or null with the status in *status.
static const dd_block* listing_of(dd_test* t, dd_string folder, bool show_hidden, dd_status* status)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* listing = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	*status = sys_listing_list(folder, show_hidden, &scratch, &pack, &listing, &error);
	dd_arena_free(&scratch);
	return *status == DD_OK ? listing : NULL;
}

static const dd_block* selection_of(dd_test* t, dd_string folder, const char* wildcard, bool recursive,
                                    const sys_cancel* cancel, dd_status* status)
{
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dd_block* found = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	*status = sys_listing_select(folder, dd_string_cstr(wildcard), recursive, true, cancel, &scratch, &pack, &found,
	                             &error);
	dd_arena_free(&scratch);
	return *status == DD_OK ? found : NULL;
}

static void listing_hides_hidden(dd_test* t)
{
	st_path rp;
	st_path p;
	uint8_t names[256];
	const dd_string root = st_dir(t, &rp, "listing");
	const char* hidden = files_on_windows() ? "h.txt" : ".hidden";
	const dd_block* listing;
	const sys_entry* sub;
	const sys_entry* a;
	const sys_entry* hidden_entry;
	dd_status status;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (root.len == 0 || !st_write_text(t, st_join(t, &p, root, "a.txt"), "abc") ||
	    files_make_folder(t, &p, root, "sub").len == 0 || !st_write_text(t, st_join(t, &p, root, hidden), "hidden"))
	{
		return;
	}
	// Windows hides by the attribute; POSIX by a name that begins with a dot.
	if (files_on_windows() &&
	    !DD_EXPECT_OK(t, sys_path_set_attributes(st_join(t, &p, root, hidden), SYS_ATTR_HIDDEN, &error)))
	{
		return;
	}
	listing = listing_of(t, root, false, &status);
	if (DD_EXPECT_OK(t, status))
	{
		DD_EXPECT_STR(t, "a.txt,sub", files_names(listing, dd_slice_u8_make(names, sizeof names)));
		sub = files_find(listing, "sub");
		DD_EXPECT(t, sub != NULL && (sub->flags & SYS_STATE_DIRECTORY) != 0);
		DD_EXPECT(t, sub != NULL && (sub->flags & SYS_STATE_CAN_RECURSE) != 0);
		a = files_find(listing, "a.txt");
		DD_EXPECT(t, a != NULL && a->size == 3 && (a->flags & SYS_STATE_DIRECTORY) == 0);
		dd_block_free(listing, t->alloc);
	}
	listing = listing_of(t, root, true, &status);
	if (DD_EXPECT_OK(t, status))
	{
		size_t count = 0;
		(void)sys_listing_entries(listing, &count);
		DD_EXPECT_EQ_U64(t, 3, count);
		hidden_entry = files_find(listing, hidden);
		DD_EXPECT(t, hidden_entry != NULL && (hidden_entry->flags & SYS_STATE_HIDDEN) != 0);
		dd_block_free(listing, t->alloc);
	}
}

static void listing_refuses_missing_and_file(dd_test* t)
{
	st_path rp;
	st_path p;
	const dd_string root = st_dir(t, &rp, "listing_refused");
	dd_status status;
	if (root.len == 0 || !st_write_text(t, st_join(t, &p, root, "plain.txt"), "text"))
	{
		return;
	}
	DD_EXPECT(t, listing_of(t, st_join(t, &p, root, "missing"), true, &status) == NULL);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, status);
	DD_EXPECT(t, listing_of(t, st_join(t, &p, root, "plain.txt"), true, &status) == NULL);
	DD_EXPECT_STATUS(t, DD_NOT_DIRECTORY, status);
}

static void listing_path_state(dd_test* t)
{
	st_path rp;
	st_path p;
	const dd_string root = files_make_tree(t, &rp, "state");
	sys_path_state state;
	dd_error error;
	if (root.len == 0)
	{
		return;
	}
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, sys_path_state_get(st_join(t, &p, root, "a.txt"), &state, &error));
	DD_EXPECT(t, state.presence == SYS_PRESENCE_FOUND);
	DD_EXPECT_EQ_U64(t, 3, state.size);
	DD_EXPECT(t, (state.flags & SYS_STATE_DIRECTORY) == 0);
	DD_EXPECT(t, state.modified != SYS_TIME_UNSET);
	DD_EXPECT_OK(t, sys_path_state_get(st_join(t, &p, root, "sub"), &state, &error));
	DD_EXPECT(t, (state.flags & SYS_STATE_DIRECTORY) != 0);
	DD_EXPECT_EQ_U64(t, 0, state.size);
	DD_EXPECT_OK(t, sys_path_state_get(st_join(t, &p, root, "absent"), &state, &error));
	DD_EXPECT(t, state.presence == SYS_PRESENCE_NOT_FOUND);
}

static void listing_select(dd_test* t)
{
	st_path rp;
	uint8_t names[256];
	const dd_string root = files_make_tree(t, &rp, "select");
	const dd_block* found;
	dd_status status;
	if (root.len == 0)
	{
		return;
	}
	found = selection_of(t, root, "*.txt", true, NULL, &status);
	if (DD_EXPECT_OK(t, status))
	{
		// Recursive names are relative to the folder.
		DD_EXPECT_STR(t, "a.txt,sub/b.TXT,sub/deeper/c.txt", files_names(found, dd_slice_u8_make(names, sizeof names)));
		dd_block_free(found, t->alloc);
	}
	found = selection_of(t, root, "*.txt", false, NULL, &status);
	if (DD_EXPECT_OK(t, status))
	{
		DD_EXPECT_STR(t, "a.txt", files_names(found, dd_slice_u8_make(names, sizeof names)));
		dd_block_free(found, t->alloc);
	}
	found = selection_of(t, root, "?.log", true, NULL, &status);
	if (DD_EXPECT_OK(t, status))
	{
		DD_EXPECT_STR(t, "d.log", files_names(found, dd_slice_u8_make(names, sizeof names)));
		dd_block_free(found, t->alloc);
	}
}

static void listing_select_cancelled(dd_test* t)
{
	st_path rp;
	const dd_string root = files_make_tree(t, &rp, "select_cancel");
	sys_cancel cancel;
	dd_status status;
	if (root.len == 0)
	{
		return;
	}
	memset(&cancel, 0, sizeof cancel);
	sys_cancel_request(&cancel);
	DD_EXPECT(t, selection_of(t, root, "*", true, &cancel, &status) == NULL);
	DD_EXPECT_STATUS(t, DD_CANCELLED, status);
	DD_EXPECT(t, sys_cancel_requested(&cancel));
}

static void listing_folder_summary(dd_test* t)
{
	st_path rp;
	const dd_string root = files_make_tree(t, &rp, "summary");
	sys_summary summary;
	sys_cancel cancel;
	dd_arena scratch;
	dd_error error;
	if (root.len == 0)
	{
		return;
	}
	memset(&error, 0, sizeof error);
	memset(&cancel, 0, sizeof cancel);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_OK(t, sys_folder_summary(root, true, NULL, &scratch, &summary, &error));
	DD_EXPECT_EQ_U64(t, 4, summary.files);
	DD_EXPECT_EQ_U64(t, 17, summary.bytes);
	DD_EXPECT(t, !summary.cancelled);
	sys_cancel_request(&cancel);
	DD_EXPECT_OK(t, sys_folder_summary(root, true, &cancel, &scratch, &summary, &error));
	DD_EXPECT(t, summary.cancelled);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, sys_folder_summary(root, true, NULL, NULL, &summary, &error));
	dd_arena_free(&scratch);
}

static void listing_name_rules(dd_test* t)
{
	static const uint8_t with_nul[3] = {'a', 0, 'b'};
	DD_EXPECT(t, sys_name_is_valid(dd_string_cstr("a.txt")));
	DD_EXPECT(t, sys_name_is_valid(dd_string_cstr("caf\xC3\xA9 notes.md")));
	DD_EXPECT(t, !sys_name_is_valid(dd_string_make(NULL, 0)));
	DD_EXPECT(t, !sys_name_is_valid(dd_string_cstr(".")));
	DD_EXPECT(t, !sys_name_is_valid(dd_string_cstr("..")));
	DD_EXPECT(t, !sys_name_is_valid(dd_string_cstr("a/b")));
	DD_EXPECT(t, !sys_name_is_valid(dd_string_make(with_nul, sizeof with_nul)));
	if (files_on_windows())
	{
		DD_EXPECT(t, !sys_name_is_valid(dd_string_cstr("a\\b")));
		DD_EXPECT(t, !sys_name_is_valid(dd_string_cstr("a:b")));
		DD_EXPECT(t, !sys_name_is_valid(dd_string_cstr("CON")));
		DD_EXPECT(t, !sys_name_is_valid(dd_string_cstr("lpt1.txt")));
		DD_EXPECT(t, !sys_name_is_valid(dd_string_cstr("trailing.")));
		DD_EXPECT(t, sys_name_is_valid(dd_string_cstr("CONSOLE.txt")));
	}
	else
	{
		DD_EXPECT(t, sys_name_is_valid(dd_string_cstr("a\\b")));
		DD_EXPECT(t, sys_name_is_valid(dd_string_cstr("a:b")));
		DD_EXPECT(t, sys_name_is_valid(dd_string_cstr("CON")));
	}
}

static void listing_canonical(dd_test* t)
{
	st_path rp;
	st_path p;
	uint8_t storage[1024];
	uint8_t other[1024];
	uint8_t small[8];
	const dd_string root = files_make_tree(t, &rp, "canonical");
	dd_string direct = {NULL, 0};
	dd_string dotted = {NULL, 0};
	dd_string out = {NULL, 0};
	const uint8_t* found = NULL;
	dd_error error;
	if (root.len == 0)
	{
		return;
	}
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, sys_path_canonical(st_join(t, &p, root, "sub"), dd_slice_u8_make(storage, sizeof storage), &direct,
	                                   &error));
	DD_EXPECT_OK(t, sys_path_canonical(st_join(t, &p, root, "sub/deeper/../../sub"),
	                                   dd_slice_u8_make(other, sizeof other), &dotted, &error));
	DD_EXPECT(t, dd_string_eq(direct, dotted));
	for (size_t i = 0; i + 9 <= direct.len && found == NULL; ++i)
	{
		found = memcmp(direct.p + i, "canonical", 9) == 0 ? direct.p + i : NULL;
	}
	DD_EXPECT(t, found != NULL);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 sys_path_canonical(st_join(t, &p, root, "sub"), dd_slice_u8_make(small, sizeof small), &out,
	                                    &error));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 sys_path_canonical(st_join(t, &p, root, "absent"), dd_slice_u8_make(storage, sizeof storage), &out,
	                                    &error));
}

static void listing_into_buffer(dd_test* t)
{
	st_path rp;
	const dd_string root = files_make_tree(t, &rp, "packed");
	uint64_t tiny[2];
	uint64_t* exact;
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)tiny, sizeof tiny));
	const dd_block* listing = NULL;
	const dd_block* checked;
	dd_arena scratch;
	size_t needed;
	size_t count = 0;
	dd_error error;
	if (root.len == 0)
	{
		return;
	}
	memset(&error, 0, sizeof error);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, sys_listing_list(root, true, &scratch, &pack, &listing, &error));
	needed = pack.needed;
	DD_EXPECT(t, listing == NULL && needed > sizeof tiny);
	exact = (uint64_t*)dd_alloc(t->alloc, needed);
	if (DD_EXPECT(t, exact != NULL))
	{
		pack = dd_pack_into(dd_slice_u8_make((uint8_t*)exact, needed));
		if (DD_EXPECT_OK(t, sys_listing_list(root, true, &scratch, &pack, &listing, &error)))
		{
			DD_EXPECT(t, !pack.allocated && (const void*)listing == (const void*)exact);
			// The block holds no pointer, so the buffer is checked as one read back from a cache would be.
			checked = dd_block_check(dd_view_u8_make((const uint8_t*)exact, needed), SYS_LISTING_MAGIC,
			                         SYS_LISTING_VERSION);
			DD_EXPECT(t, checked == listing);
			DD_EXPECT(t, sys_listing_entries(checked, &count) != NULL && count == 3);
			DD_EXPECT(t, files_find(checked, "d.log") != NULL);
		}
		dd_free(t->alloc, exact, needed);
	}
	dd_arena_free(&scratch);
}

typedef struct listing_call
{
	dd_string root;
	bool select;
} listing_call;

static dd_status listing_once(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const listing_call* call = (const listing_call*)ctx;
	dd_arena scratch;
	dd_pack pack = dd_pack_alloc(alloc);
	const dd_block* listing = NULL;
	size_t count = 0;
	dd_status status;
	dd_arena_init_growable(&scratch, alloc, 256);
	status = call->select ? sys_listing_select(call->root, dd_string_cstr("*.txt"), true, true, NULL, &scratch, &pack,
	                                           &listing, NULL)
	                      : sys_listing_list(call->root, true, &scratch, &pack, &listing, NULL);
	dd_arena_free(&scratch);
	if (status == DD_OK)
	{
		(void)sys_listing_entries(listing, &count);
		DD_EXPECT_EQ_U64(t, 3, count);
		dd_block_free(listing, alloc);
	}
	return status;
}

static void listing_refused(dd_test* t)
{
	st_path rp;
	listing_call call;
	call.root = files_make_tree(t, &rp, "refused");
	if (call.root.len == 0)
	{
		return;
	}
	call.select = false;
	dd_test_refuse_each(t, listing_once, &call);
	call.select = true;
	dd_test_refuse_each(t, listing_once, &call);
}

static const dd_test_case listing_cases[] = {
	{"hides_hidden", listing_hides_hidden},
	{"refuses_missing_and_file", listing_refuses_missing_and_file},
	{"path_state", listing_path_state},
	{"select", listing_select},
	{"select_cancelled", listing_select_cancelled},
	{"folder_summary", listing_folder_summary},
	{"name_rules", listing_name_rules},
	{"canonical", listing_canonical},
	{"into_buffer", listing_into_buffer},
	{"refused", listing_refused},
};

const dd_test_suite files_listing_suite = {"listing", listing_cases, sizeof listing_cases / sizeof listing_cases[0]};

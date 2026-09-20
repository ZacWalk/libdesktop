// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the text buffer suite. Cases by hand: the instance in the caller's block and from the allocator, each
// allocation refused; the text taken out into the caller's slice; and growth in a few large pieces. The buffer is held
// to an earlier implementation's answers on the golden corpora - tab expansion, selection text, appended lines, and
// seeded scripts of edits, moves, undo steps and flag changes, each step's requests and state hashed per script - and
// those answers are kept in golden/text_buffer.txt.

#include "text_tests.h"

#include <stdio.h>
#include <string.h>

static uint8_t buffer_storage[1 << 18];

static dd_string buffer_cstr(const char* text)
{
	return dd_string_cstr(text);
}

static txt_buffer* buffer_new(dd_test* t)
{
	const txt_buffer_config config = {.alloc = t->alloc};
	txt_buffer* b = NULL;
	if (!DD_EXPECT_OK(t, txt_buffer_create(&config, t->alloc, &b)))
	{
		return NULL;
	}
	return b;
}

static void buffer_free(dd_test* t, txt_buffer* b)
{
	txt_buffer_destroy(b, t->alloc);
}

/* The text a call into the suite's storage wrote, or text no document holds when it failed. */
static dd_string buffer_written(const dd_status status, const size_t len)
{
	return status == DD_OK ? dd_string_make(buffer_storage, len) : buffer_cstr("\x01(failed)");
}

static dd_slice_u8 buffer_out(void)
{
	return dd_slice_u8_make(buffer_storage, sizeof buffer_storage);
}

static dd_string buffer_document(const txt_buffer* b)
{
	size_t len = 0;
	const dd_status s = txt_buffer_document(b, buffer_out(), &len);
	return buffer_written(s, len);
}

static dd_string buffer_copy(const txt_buffer* b)
{
	size_t len = 0;
	const dd_status s = txt_buffer_copy(b, buffer_out(), &len);
	return buffer_written(s, len);
}

static bool buffer_same(const dd_string a, const dd_string b)
{
	return a.len == b.len && (a.len == 0 || memcmp(a.p, b.p, a.len) == 0);
}

static txt_location buffer_at(const int32_t x, const int32_t y)
{
	const txt_location at = {x, y};
	return at;
}

static txt_selection buffer_sel(const txt_location start, const txt_location end)
{
	const txt_selection sel = {start, end};
	return sel;
}

/* One edit in a group of its own. */
static void buffer_insert(dd_test* t, txt_buffer* b, const txt_location at, const char* text)
{
	txt_group g;
	if (DD_EXPECT_OK(t, txt_group_begin(b, &g)))
	{
		txt_location end = {0, 0};
		DD_EXPECT_OK(t, txt_buffer_insert_text(&g, at, buffer_cstr(text), &end));
		txt_group_end(&g);
	}
}

static void buffer_delete(dd_test* t, txt_buffer* b, const txt_selection sel)
{
	txt_group g;
	if (DD_EXPECT_OK(t, txt_group_begin(b, &g)))
	{
		txt_location start = {0, 0};
		DD_EXPECT_OK(t, txt_buffer_delete_selection(&g, sel, &start));
		txt_group_end(&g);
	}
}

static void buffer_delete_before(dd_test* t, txt_buffer* b, const txt_location at)
{
	txt_group g;
	if (DD_EXPECT_OK(t, txt_group_begin(b, &g)))
	{
		txt_location result = {0, 0};
		DD_EXPECT_OK(t, txt_buffer_delete_before(&g, at, &result));
		txt_group_end(&g);
	}
}

/* ---- The instance ------------------------------------------------------------------------------------------- */

static void a_buffer_lives_in_the_callers_block(dd_test* t)
{
	static uint64_t block[2048];
	const txt_buffer_config config = {.alloc = t->alloc};
	const size_t size = txt_buffer_size(&config);
	if (!DD_EXPECT(t, size <= sizeof block))
	{
		return;
	}
	txt_buffer* b = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_buffer_init(dd_slice_u8_make((uint8_t*)block, size - 1), &config, &b));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, txt_buffer_init(dd_slice_u8_make((uint8_t*)block + 4, size), &config, &b));
	const txt_buffer_config none = {.alloc = NULL};
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, txt_buffer_init(dd_slice_u8_make((uint8_t*)block, size), &none, &b));
	DD_EXPECT(t, b == NULL);
	if (!DD_EXPECT_OK(t, txt_buffer_init(dd_slice_u8_make((uint8_t*)block, size), &config, &b)))
	{
		return;
	}
	DD_EXPECT(t, (void*)b == (void*)block);
	DD_EXPECT_EQ_U64(t, 1, txt_buffer_line_count(b));
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("one\ntwo")));
	buffer_insert(t, b, buffer_at(3, 0), "!");
	DD_EXPECT_STR(t, "one!\ntwo", buffer_document(b));
	txt_buffer_fini(b);
}

/* A buffer made, edited, undone, redone and destroyed through alloc. */
static dd_status buffer_life(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	const txt_buffer_config config = {.alloc = alloc};
	txt_buffer* b = NULL;
	dd_status s = txt_buffer_create(&config, alloc, &b);
	if (s != DD_OK)
	{
		return s;
	}
	s = txt_buffer_set_text(b, buffer_cstr("alpha\nbeta\ngamma"));
	for (int32_t i = 0; i < 40 && s == DD_OK; ++i)
	{
		txt_group g;
		s = txt_group_begin(b, &g);
		if (s == DD_OK)
		{
			txt_location end = {0, 0};
			s = txt_buffer_insert_text(&g, buffer_at(0, i % 3), buffer_cstr("text and more text\n"), &end);
			txt_group_end(&g);
		}
	}
	txt_location at = {0, 0};
	for (int32_t i = 0; i < 20 && s == DD_OK; ++i)
	{
		s = txt_buffer_undo(b, &at);
	}
	for (int32_t i = 0; i < 10 && s == DD_OK; ++i)
	{
		s = txt_buffer_redo(b, &at);
	}
	if (s == DD_OK)
	{
		s = txt_buffer_append_line(b, buffer_cstr("appended"));
	}
	txt_buffer_destroy(b, alloc);
	return s;
}

static void every_refused_allocation_fails_cleanly(dd_test* t)
{
	dd_test_refuse_each(t, buffer_life, NULL);
}

/* Nothing per line or per edit: a large document and a long run of edits take a few large pieces. */
static void the_document_grows_in_a_few_large_pieces(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	static uint8_t lines[20000 * 6];
	for (size_t i = 0; i < 20000; ++i)
	{
		memcpy(lines + i * 6, "line\n\n", 6);
		lines[i * 6 + 5] = 'x';
	}
	uint64_t before = t->tally.asked;
	DD_EXPECT_OK(t, txt_buffer_set_text(b, dd_string_make(lines, sizeof lines)));
	DD_EXPECT(t, t->tally.asked - before <= 4);
	DD_EXPECT_EQ_U64(t, 20001, txt_buffer_line_count(b));

	before = t->tally.asked;
	for (int32_t i = 0; i < 2000; ++i)
	{
		buffer_insert(t, b, buffer_at(0, i % 100), "ab");
	}
	DD_EXPECT(t, t->tally.asked - before <= 64);
	buffer_free(t, b);
}

/* Typing into a line of a megabyte grows the line where it lies: its bytes stay put from one keystroke to the next,
   rather than being copied to the end of the pool each time. */
static void typing_into_a_long_line_does_not_copy_it(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	static uint8_t line[1 << 20];
	memset(line, 'a', sizeof line);
	DD_EXPECT_OK(t, txt_buffer_set_text(b, dd_string_make(line, sizeof line)));
	int moves = 0;
	const uint8_t* where = txt_buffer_line(b, 0).p;
	for (int32_t i = 0; i < 1000; ++i)
	{
		buffer_insert(t, b, buffer_at(1000 + i, 0), "b");
		moves += txt_buffer_line(b, 0).p != where;
		where = txt_buffer_line(b, 0).p;
	}
	DD_EXPECT(t, moves <= 4);
	DD_EXPECT_EQ_U64(t, sizeof line + 1000, txt_buffer_line(b, 0).len);
	DD_EXPECT_EQ_I64(t, (int64_t)sizeof line + 1000, txt_buffer_max_line_length(b));
	DD_EXPECT_EQ_U64(t, 'b', txt_buffer_line(b, 0).p[1999]);
	DD_EXPECT_EQ_U64(t, 'a', txt_buffer_line(b, 0).p[2000]);
	buffer_free(t, b);
}

/* Undo reserves what the steps of an item append, not every step's whole window: a group of a hundred keystrokes in a
   line of a megabyte, and a replacement of the whole document, undo and redo in a few megabytes. */
static void undo_and_redo_reserve_what_the_steps_need(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	static uint8_t first[1 << 20];
	static uint8_t second[1 << 20];
	static uint8_t doc[(1 << 20) + 100];
	for (size_t i = 0; i < sizeof first; ++i)
	{
		first[i] = (uint8_t)(i % 64 == 63 ? '\n' : 'a' + i % 26);
		second[i] = (uint8_t)('A' + i % 26);
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, dd_string_make(second, sizeof second)));
	txt_group g;
	DD_EXPECT_OK(t, txt_group_begin(b, &g));
	for (int32_t i = 0; i < 100; ++i)
	{
		txt_location after = {0, 0};
		DD_EXPECT_OK(t, txt_buffer_insert_text(&g, buffer_at(500 + 2 * i, 0), buffer_cstr("x"), &after));
	}
	txt_group_end(&g);

	t->tally.peak_bytes = t->tally.live_bytes;
	uint64_t before = t->tally.live_bytes;
	txt_location at = {0, 0};
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT_OK(t, txt_buffer_redo(b, &at));
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT(t, t->tally.peak_bytes - before <= 8 * sizeof first);
	size_t len = 0;
	DD_EXPECT_OK(t, txt_buffer_document(b, dd_slice_u8_make(doc, sizeof doc), &len));
	DD_EXPECT(t, buffer_same(dd_string_make(doc, len), dd_string_make(second, sizeof second)));

	DD_EXPECT_OK(t, txt_group_begin(b, &g));
	txt_selection replaced = {{0, 0}, {0, 0}};
	DD_EXPECT_OK(t, txt_buffer_replace_text(&g, txt_buffer_all(b), dd_string_make(first, sizeof first), &replaced));
	txt_group_end(&g);
	t->tally.peak_bytes = t->tally.live_bytes;
	before = t->tally.live_bytes;
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT_OK(t, txt_buffer_redo(b, &at));
	DD_EXPECT(t, t->tally.peak_bytes - before <= 8 * sizeof first);
	DD_EXPECT_OK(t, txt_buffer_document(b, dd_slice_u8_make(doc, sizeof doc), &len));
	DD_EXPECT(t, buffer_same(dd_string_make(doc, len), dd_string_make(first, sizeof first)));
	buffer_free(t, b);
}

static void text_too_long_for_the_slice_writes_nothing_and_says_what_it_needs(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("alpha\nbeta")));
	uint8_t small[4] = {0x55, 0x55, 0x55, 0x55};
	size_t len = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_buffer_document(b, dd_slice_u8_make(small, sizeof small), &len));
	DD_EXPECT_EQ_U64(t, 10, len);
	DD_EXPECT_EQ_U64(t, 0x55, small[0]);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_buffer_text(b, txt_buffer_all(b), buffer_cstr("\r\n"), dd_slice_u8_make(NULL, 0), &len));
	DD_EXPECT_EQ_U64(t, 11, len);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 txt_buffer_expand(b, buffer_cstr("a\tb"), 0, 3, dd_slice_u8_make(small, 2), &len));
	DD_EXPECT_EQ_U64(t, 5, len);

	txt_buffer_select(b, buffer_sel(buffer_at(0, 0), buffer_at(4, 1)));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_buffer_edit_cut(b, dd_slice_u8_make(small, sizeof small), &len));
	DD_EXPECT_EQ_U64(t, 11, len);
	DD_EXPECT_STR(t, "alpha\nbeta", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_edit_cut(b, buffer_out(), &len));
	DD_EXPECT_STR(t, "alpha\r\nbeta", dd_string_make(buffer_storage, len));
	DD_EXPECT_EQ_U64(t, 0, txt_buffer_line(b, 0).len);
	buffer_free(t, b);
}

/* A history past its limit drops its oldest groups, but never the newest, however large. */
static void the_history_keeps_to_its_limit(dd_test* t)
{
	const txt_buffer_config config = {.alloc = t->alloc, .undo_limit = 4096};
	txt_buffer* b = NULL;
	if (!DD_EXPECT_OK(t, txt_buffer_create(&config, t->alloc, &b)))
	{
		return;
	}
	static uint8_t text[100];
	memset(text, 'q', sizeof text);
	for (int i = 0; i < 200; ++i)
	{
		txt_location end = {0, 0};
		txt_group g;
		DD_EXPECT_OK(t, txt_group_begin(b, &g));
		DD_EXPECT_OK(t, txt_buffer_insert_text(&g, buffer_at(0, 0), dd_string_make(text, sizeof text), &end));
		txt_group_end(&g);
	}
	int undone = 0;
	txt_location at = {0, 0};
	while (txt_buffer_can_undo(b))
	{
		DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
		++undone;
	}
	DD_EXPECT(t, undone > 10 && undone < 41);
	DD_EXPECT_EQ_U64(t, (200 - (uint64_t)undone) * sizeof text, txt_buffer_line(b, 0).len);
	DD_EXPECT(t, txt_buffer_is_modified(b));
	while (txt_buffer_can_redo(b))
	{
		DD_EXPECT_OK(t, txt_buffer_redo(b, &at));
	}
	DD_EXPECT_EQ_U64(t, 200 * sizeof text, txt_buffer_line(b, 0).len);

	static uint8_t paste[10000];
	memset(paste, 'p', sizeof paste);
	txt_location end = {0, 0};
	txt_group g;
	DD_EXPECT_OK(t, txt_group_begin(b, &g));
	DD_EXPECT_OK(t, txt_buffer_insert_text(&g, buffer_at(0, 0), dd_string_make(paste, sizeof paste), &end));
	txt_group_end(&g);
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT(t, !txt_buffer_can_undo(b));
	DD_EXPECT_EQ_U64(t, 200 * sizeof text, txt_buffer_line(b, 0).len);
	txt_buffer_destroy(b, t->alloc);
}

/* ---- Cases by hand ------------------------------------------------------------------------------------------ */

static void edits_record_the_requests_they_make(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("first\nsecond")));
	txt_buffer_clear_events(b);
	txt_group g;
	txt_location end = {0, 0};
	if (DD_EXPECT_OK(t, txt_group_begin(b, &g)))
	{
		DD_EXPECT_OK(t, txt_buffer_insert_text(&g, buffer_at(5, 0), buffer_cstr("\n"), &end));
		txt_group_end(&g);
	}
	DD_EXPECT_EQ_U64(t, 3, txt_buffer_line_count(b));
	DD_EXPECT(t, end.x == 0 && end.y == 1);
	const txt_event_list events = txt_buffer_events(b);
	bool count_request = false;
	for (size_t i = 0; i < events.len; ++i)
	{
		const txt_event* e = &events.p[i];
		count_request = count_request || (e->kind == TXT_EVENT_LINE_COUNT_CHANGED && e->first == 0 && e->last == 1 &&
		                                  e->line_count == 3);
	}
	DD_EXPECT(t, count_request);
	txt_buffer_clear_events(b);
	DD_EXPECT_EQ_U64(t, 0, txt_buffer_events(b).len);
	buffer_free(t, b);
}

static void a_full_log_reports_overflow(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	for (size_t i = 0; i < 40; ++i)
	{
		txt_buffer_invalidate_line(b, 0);
	}
	txt_event_list events = txt_buffer_events(b);
	DD_EXPECT(t, events.overflow);
	DD_EXPECT(t, events.len > 0 && events.len < 40 && events.p != NULL);
	txt_buffer_clear_events(b);
	events = txt_buffer_events(b);
	DD_EXPECT(t, !events.overflow && events.len == 0);
	buffer_free(t, b);
}

static void text_is_edited_and_undone(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 1, txt_buffer_line_count(b));
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("hello world")));
	buffer_insert(t, b, buffer_at(5, 0), ",");
	DD_EXPECT_STR(t, "hello, world", buffer_document(b));
	DD_EXPECT(t, txt_buffer_can_undo(b));
	txt_location at = {0, 0};
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT_STR(t, "hello world", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_redo(b, &at));
	DD_EXPECT_STR(t, "hello, world", buffer_document(b));

	buffer_delete(t, b, buffer_sel(buffer_at(0, 0), buffer_at(7, 0)));
	DD_EXPECT_STR(t, "world", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT_STR(t, "hello, world", buffer_document(b));

	txt_buffer_set_anchor(b, buffer_at(0, 0));
	txt_buffer_select(b, buffer_sel(buffer_at(0, 0), buffer_at(7, 0)));
	DD_EXPECT_STR(t, "hello, ", buffer_copy(b));
	txt_buffer_set_read_only(b, true);
	DD_EXPECT_OK(t, txt_buffer_edit_paste(b, buffer_cstr("nope")));
	DD_EXPECT_STR(t, "hello, world", buffer_document(b));

	txt_buffer_set_read_only(b, false);
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("clean")));
	txt_buffer_set_modified(b, false);
	buffer_insert(t, b, txt_buffer_end(b), "!");
	DD_EXPECT(t, txt_buffer_is_modified(b));
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT(t, !txt_buffer_is_modified(b));
	buffer_free(t, b);
}

static void undo_tracks_the_saved_branch(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL) return;
	txt_location at = {0};
	buffer_insert(t, b, at, "saved");
	txt_buffer_mark_saved(b);
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT(t, txt_buffer_is_modified(b));
	DD_EXPECT_OK(t, txt_buffer_redo(b, &at));
	DD_EXPECT(t, !txt_buffer_is_modified(b));
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	buffer_insert(t, b, at, "different");
	buffer_insert(t, b, txt_buffer_end(b), "!");
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT_STR(t, "different", buffer_document(b));
	DD_EXPECT(t, txt_buffer_is_modified(b));
	buffer_free(t, b);
}

static void lines_split_and_join_and_the_caret_moves_by_utf8(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("first\nsecond")));
	buffer_insert(t, b, buffer_at(5, 0), "\n");
	DD_EXPECT_EQ_U64(t, 3, txt_buffer_line_count(b));
	txt_location at = {0, 0};
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT_STR(t, "first\nsecond", buffer_document(b));
	buffer_delete_before(t, b, buffer_at(0, 1));
	DD_EXPECT_STR(t, "firstsecond", buffer_document(b));

	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("a\xC3\xA9\xE2\x82\xAC")));
	txt_buffer_set_cursor(b, buffer_at(0, 0));
	txt_buffer_move_char_right(b, false);
	DD_EXPECT_EQ_I64(t, 1, txt_buffer_cursor(b).x);
	txt_buffer_move_char_right(b, false);
	DD_EXPECT_EQ_I64(t, 3, txt_buffer_cursor(b).x);
	txt_buffer_move_char_right(b, false);
	DD_EXPECT_EQ_I64(t, 6, txt_buffer_cursor(b).x);
	txt_buffer_move_char_left(b, false);
	DD_EXPECT_EQ_I64(t, 3, txt_buffer_cursor(b).x);
	buffer_free(t, b);
}

/* Down from column 2 onto "a\xC3\xA9" lands after the whole of the "\xC3\xA9", and typing and deleting there leave the
   text well-formed; a position given inside a character moves back to its start. */
static void the_caret_lands_on_a_character_start(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("xy\na\xC3\xA9z")));
	txt_buffer_move_to(b, buffer_at(2, 0), false);
	txt_buffer_move_lines(b, 1, false);
	DD_EXPECT_EQ_I64(t, 1, txt_buffer_cursor(b).y);
	DD_EXPECT_EQ_I64(t, 3, txt_buffer_cursor(b).x);
	DD_EXPECT_EQ_I64(t, 3, txt_buffer_calc_offset_approx(b, 1, 2));
	buffer_insert(t, b, txt_buffer_cursor(b), "!");
	buffer_delete_before(t, b, buffer_at(4, 1));
	DD_EXPECT_STR(t, "xy\na\xC3\xA9z", buffer_document(b));

	txt_buffer_set_cursor(b, buffer_at(2, 1));
	DD_EXPECT_EQ_I64(t, 1, txt_buffer_cursor(b).x);
	txt_buffer_select(b, buffer_sel(buffer_at(2, 1), buffer_at(9, 7)));
	DD_EXPECT(t, txt_buffer_selection(b).start.x == 1 && txt_buffer_selection(b).end.x == 4);
	txt_buffer_move_to(b, buffer_at(2, 1), false);
	DD_EXPECT_EQ_I64(t, 1, txt_buffer_cursor(b).x);
	buffer_insert(t, b, buffer_at(2, 1), "!");
	DD_EXPECT_STR(t, "xy\na!\xC3\xA9z", buffer_document(b));
	buffer_free(t, b);
}

static void positions_are_clamped_after_a_replacement(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("one\ntwo\nthree")));
	txt_buffer_set_anchor(b, buffer_at(1, 1));
	txt_buffer_set_cursor(b, buffer_at(5, 2));
	txt_buffer_select(b, buffer_sel(buffer_at(1, 1), buffer_at(5, 2)));
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("x")));
	DD_EXPECT_EQ_I64(t, 0, txt_buffer_cursor(b).y);
	DD_EXPECT_EQ_I64(t, 0, txt_buffer_anchor(b).y);
	DD_EXPECT_EQ_I64(t, 0, txt_buffer_selection(b).end.y);

	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("abcdefghij\nnext")));
	txt_buffer_set_cursor(b, buffer_at(9, 0));
	buffer_delete(t, b, buffer_sel(buffer_at(0, 0), buffer_at(8, 0)));
	DD_EXPECT_STR(t, "ij\nnext", buffer_document(b));
	DD_EXPECT(t, txt_buffer_cursor(b).x <= 2);

	static char transcript[512];
	size_t at = 0;
	for (int32_t i = 0; i < 40; ++i)
	{
		at += (size_t)snprintf(transcript + at, sizeof transcript - at, "line %" PRId32 "\n", i);
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, dd_string_make((const uint8_t*)transcript, at)));
	txt_buffer_set_anchor(b, buffer_at(0, 0));
	txt_buffer_set_cursor(b, txt_buffer_end(b));
	const txt_selection all = txt_buffer_all(b);
	txt_buffer_select(b, all);
	txt_group g;
	if (DD_EXPECT_OK(t, txt_group_begin(b, &g)))
	{
		txt_selection result = {{0, 0}, {0, 0}};
		DD_EXPECT_OK(t, txt_buffer_replace_text(&g, all, buffer_cstr("one\ntwo"), &result));
		txt_group_end(&g);
	}
	const int32_t lines = (int32_t)txt_buffer_line_count(b);
	DD_EXPECT_EQ_I64(t, 2, lines);
	DD_EXPECT(t, txt_buffer_selection(b).end.y < lines && txt_buffer_anchor(b).y < lines &&
	                 txt_buffer_cursor(b).y < lines);

	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("ab\ncd")));
	txt_buffer_set_cursor(b, buffer_at(2, 1));
	txt_buffer_set_anchor(b, buffer_at(2, 1));
	buffer_delete_before(t, b, buffer_at(0, 1));
	DD_EXPECT_STR(t, "abcd", buffer_document(b));
	DD_EXPECT_EQ_I64(t, 0, txt_buffer_cursor(b).y);
	DD_EXPECT_EQ_I64(t, 0, txt_buffer_anchor(b).y);
	buffer_free(t, b);
}

static void set_text_splits_lines_and_revalidates_positions(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 1, txt_buffer_line_count(b));
	DD_EXPECT(t, txt_buffer_is_empty(b));
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("one\ntwo\nthree")));
	DD_EXPECT(t, !txt_buffer_is_empty(b));
	DD_EXPECT_EQ_U64(t, 3, txt_buffer_line_count(b));
	DD_EXPECT_STR(t, "one\ntwo\nthree", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("a\r\nb\r\nc")));
	DD_EXPECT_EQ_U64(t, 3, txt_buffer_line_count(b));
	DD_EXPECT_STR(t, "a\nb\nc", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("x\n")));
	DD_EXPECT_EQ_U64(t, 2, txt_buffer_line_count(b));
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("")));
	DD_EXPECT_EQ_U64(t, 1, txt_buffer_line_count(b));
	DD_EXPECT(t, txt_buffer_is_empty(b));

	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("alpha\nbeta")));
	txt_buffer_set_cursor(b, buffer_at(2, 1));
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("alpha\nbetter")));
	DD_EXPECT(t, txt_buffer_cursor(b).y == 1 && txt_buffer_cursor(b).x == 2);
	static uint8_t wide[500];
	memset(wide, 'x', sizeof wide);
	DD_EXPECT_OK(t, txt_buffer_set_text(b, dd_string_make(wide, sizeof wide)));
	DD_EXPECT_EQ_I64(t, 500, txt_buffer_max_line_length(b));
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("short")));
	DD_EXPECT_EQ_I64(t, 5, txt_buffer_max_line_length(b));
	buffer_free(t, b);
}

static void the_buffer_keeps_its_own_copy_of_the_text(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	char source[16] = "kept text";
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr(source)));
	memcpy(source, "overwritten", 12);
	DD_EXPECT_STR(t, "kept text", buffer_document(b));
	buffer_free(t, b);
}

static void appending_a_line_drops_what_was_undone(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("a")));
	buffer_insert(t, b, buffer_at(1, 0), "b");
	txt_location at = {0, 0};
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT(t, txt_buffer_can_redo(b));
	DD_EXPECT_OK(t, txt_buffer_append_line(b, buffer_cstr("x")));
	DD_EXPECT(t, !txt_buffer_can_redo(b));
	DD_EXPECT_STR(t, "a\nx", buffer_document(b));
	buffer_free(t, b);
}

/* A lone CR is recorded as an insertion that adds nothing, so undoing it deletes the character after it, as an earlier
   implementation's buffer did; at the end of a line that position is clamped into the text first. */
static void a_lone_cr_is_undone_with_the_character_after_it(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	txt_location at = {0, 0};
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("abc")));
	buffer_insert(t, b, buffer_at(1, 0), "\r");
	DD_EXPECT_STR(t, "abc", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT_STR(t, "ac", buffer_document(b));

	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("ab")));
	buffer_insert(t, b, buffer_at(2, 0), "\r");
	DD_EXPECT_OK(t, txt_buffer_undo(b, &at));
	DD_EXPECT_EQ_U64(t, 1, txt_buffer_line_count(b));
	DD_EXPECT_STR(t, "a", buffer_document(b));
	buffer_free(t, b);
}

static void offset_approx_handles_negative_and_tabs(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("\xC3\xA9"
	                                                   "a\n\ta")));
	DD_EXPECT_EQ_I64(t, 0, txt_buffer_calc_offset_approx(b, 0, -3));
	DD_EXPECT_EQ_I64(t, 0, txt_buffer_calc_offset_approx(b, 0, 0));

	DD_EXPECT_EQ_I64(t, 0, txt_buffer_calc_offset_approx(b, 1, 1));
	DD_EXPECT_EQ_I64(t, 0, txt_buffer_calc_offset_approx(b, 1, 2));
	DD_EXPECT_EQ_I64(t, 1, txt_buffer_calc_offset_approx(b, 1, 3));
	buffer_free(t, b);
}

static void move_to_and_text_clamp_out_of_range_positions(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("abcdef\n123456")));
	txt_buffer_move_to(b, buffer_at(100, 100), false);
	DD_EXPECT(t, txt_buffer_cursor(b).y == 1 && txt_buffer_cursor(b).x == 6);
	txt_buffer_move_to(b, buffer_at(-5, -5), false);
	DD_EXPECT(t, txt_buffer_cursor(b).y == 0 && txt_buffer_cursor(b).x == 0);

	size_t len = 0;
	DD_EXPECT_OK(t, txt_buffer_text(b, buffer_sel(buffer_at(-2, -1), buffer_at(99, 99)), buffer_cstr("\n"),
	                                buffer_out(), &len));
	DD_EXPECT_STR(t, "abcdef\n123456", dd_string_make(buffer_storage, len));
	buffer_free(t, b);
}

static dd_status buffer_atomic_paste_through(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)ctx;
	const txt_buffer_config config = {.alloc = alloc};
	txt_buffer* b = NULL;
	dd_status s = txt_buffer_create(&config, alloc, &b);
	if (s != DD_OK)
	{
		return s;
	}
	s = txt_buffer_set_text(b, buffer_cstr("alpha\nbeta\ngamma\ndelta"));
	if (s == DD_OK)
	{
		txt_buffer_select(b, buffer_sel(buffer_at(2, 0), buffer_at(2, 2)));
		static uint8_t big[4096];
		memset(big, 'Z', sizeof big);
		s = txt_buffer_edit_paste(b, dd_string_make(big, sizeof big));
		if (s != DD_OK)
		{
			DD_EXPECT_STR(t, "alpha\nbeta\ngamma\ndelta", buffer_document(b));
			DD_EXPECT_EQ_U64(t, 4, txt_buffer_line_count(b));
		}
	}
	if (s == DD_OK)
	{
		txt_buffer_select(b, buffer_sel(buffer_at(0, 0), buffer_at(1, 1)));
		const dd_string before_doc = buffer_document(b);
		static uint8_t saved[8192];
		const size_t saved_len = before_doc.len < sizeof saved ? before_doc.len : sizeof saved;
		memcpy(saved, before_doc.p, saved_len);
		s = txt_buffer_edit_tab(b);
		if (s != DD_OK)
		{
			DD_EXPECT(t, buffer_same(buffer_document(b), dd_string_make(saved, saved_len)));
		}
	}
	txt_buffer_destroy(b, alloc);
	return s;
}

static void composite_edits_are_atomic_on_oom_and_long_line_undo_succeeds(dd_test* t)
{
	dd_test_refuse_each(t, buffer_atomic_paste_through, NULL);

	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	static uint8_t long_line[65536];
	memset(long_line, 'L', sizeof long_line);
	DD_EXPECT_OK(t, txt_buffer_set_text(b, dd_string_make(long_line, sizeof long_line)));
	for (size_t i = 0; i < 40; ++i)
	{
		DD_EXPECT_OK(t, txt_buffer_append_line(b, buffer_cstr("short line")));
	}
	txt_buffer_select(b, buffer_sel(buffer_at(0, 1), buffer_at(1, 40)));
	DD_EXPECT_OK(t, txt_buffer_edit_tab(b));
	DD_EXPECT_STR(t, "\tshort line", txt_buffer_line(b, 1));
	DD_EXPECT_OK(t, txt_buffer_edit_undo(b));
	DD_EXPECT_STR(t, "short line", txt_buffer_line(b, 1));
	DD_EXPECT_OK(t, txt_buffer_edit_redo(b));
	DD_EXPECT_STR(t, "\tshort line", txt_buffer_line(b, 1));
	buffer_free(t, b);
}

static void selected_text_is_copied(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("alpha beta gamma")));
	txt_buffer_set_anchor(b, buffer_at(0, 0));
	txt_buffer_select(b, buffer_sel(buffer_at(0, 0), buffer_at(5, 0)));
	DD_EXPECT(t, txt_buffer_has_selection(b));
	DD_EXPECT_STR(t, "alpha", buffer_copy(b));
	txt_buffer_select(b, txt_buffer_all(b));
	DD_EXPECT_STR(t, "alpha beta gamma", buffer_copy(b));
	buffer_free(t, b);
}

static void the_editing_commands_type_delete_undo_and_redo(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("edit me")));
	txt_buffer_select(b, buffer_sel(buffer_at(7, 0), buffer_at(7, 0)));
	DD_EXPECT_OK(t, txt_buffer_edit_paste(b, buffer_cstr("!")));
	DD_EXPECT_STR(t, "edit me!", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_edit_delete_back(b));
	DD_EXPECT_STR(t, "edit me", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_edit_paste(b, buffer_cstr("!")));
	DD_EXPECT_OK(t, txt_buffer_edit_undo(b));
	DD_EXPECT_STR(t, "edit me", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_edit_redo(b));
	DD_EXPECT_STR(t, "edit me!", buffer_document(b));
	buffer_free(t, b);
}

static void return_breaks_the_line(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("one two")));
	txt_buffer_set_anchor(b, buffer_at(3, 0));
	txt_buffer_select(b, buffer_sel(buffer_at(3, 0), buffer_at(4, 0)));
	DD_EXPECT_OK(t, txt_buffer_edit_paste(b, buffer_cstr("\n")));
	DD_EXPECT_STR(t, "one\ntwo", buffer_document(b));
	DD_EXPECT(t, txt_buffer_cursor(b).y == 1 && txt_buffer_cursor(b).x == 0);
	DD_EXPECT_OK(t, txt_buffer_edit_paste(b, buffer_cstr("\n")));
	DD_EXPECT_STR(t, "one\n\ntwo", buffer_document(b));
	DD_EXPECT_OK(t, txt_buffer_edit_undo(b));
	DD_EXPECT_OK(t, txt_buffer_edit_undo(b));
	DD_EXPECT_STR(t, "one two", buffer_document(b));
	txt_buffer_set_read_only(b, true);
	DD_EXPECT_OK(t, txt_buffer_edit_paste(b, buffer_cstr("\n")));
	DD_EXPECT_STR(t, "one two", buffer_document(b));
	buffer_free(t, b);
}

static void byte_lines_hold_the_bytes_in_order(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	static const dd_string bytes = DD_STR("\n\r\0\xFF"
	                                      "abcdefghijklmnopqrstuvwxyz\r\n01234567");
	DD_EXPECT_OK(t, txt_buffer_set_byte_lines(b, bytes, 16));
	DD_EXPECT_EQ_U64(t, 3, txt_buffer_line_count(b));
	DD_EXPECT_BYTES(t, dd_view_u8_make(bytes.p, 16), dd_string_bytes(txt_buffer_line(b, 0)));
	DD_EXPECT_BYTES(t, dd_view_u8_make(bytes.p + 16, 16), dd_string_bytes(txt_buffer_line(b, 1)));
	DD_EXPECT_BYTES(t, dd_view_u8_make(bytes.p + 32, 8), dd_string_bytes(txt_buffer_line(b, 2)));

	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("kept\nlines")));
	DD_EXPECT_OK(t, txt_buffer_set_byte_lines(b, buffer_cstr(""), 16));
	DD_EXPECT_EQ_U64(t, 1, txt_buffer_line_count(b));
	DD_EXPECT_EQ_U64(t, 0, txt_buffer_line(b, 0).len);
	DD_EXPECT_OK(t, txt_buffer_append_line(b, buffer_cstr("x")));
	DD_EXPECT_STR(t, "\nx", buffer_document(b));

	DD_EXPECT_OK(t, txt_buffer_set_byte_lines(b, buffer_cstr("0123456789abcdef"), 8));
	DD_EXPECT_EQ_U64(t, 2, txt_buffer_line_count(b));
	DD_EXPECT_OK(t, txt_buffer_append_line(b, buffer_cstr("tail")));
	DD_EXPECT_EQ_U64(t, 3, txt_buffer_line_count(b));
	DD_EXPECT_STR(t, "01234567", txt_buffer_line(b, 0));
	DD_EXPECT_STR(t, "89abcdef", txt_buffer_line(b, 1));
	DD_EXPECT_STR(t, "tail", txt_buffer_line(b, 2));
	buffer_free(t, b);
}

static void byte_lines_keep_the_flags_clear_the_history_and_report_nothing(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("one\ntwo\nthree")));
	buffer_insert(t, b, buffer_at(0, 0), "x");
	txt_buffer_set_cursor(b, buffer_at(5, 2));
	DD_EXPECT(t, txt_buffer_can_undo(b));
	txt_buffer_set_read_only(b, true);
	txt_buffer_clear_events(b);

	DD_EXPECT_OK(t, txt_buffer_set_byte_lines(b, buffer_cstr("ab"), 16));
	DD_EXPECT(t, !txt_buffer_can_undo(b) && !txt_buffer_can_redo(b));
	DD_EXPECT(t, txt_buffer_is_modified(b) && txt_buffer_is_read_only(b));
	DD_EXPECT(t, txt_buffer_cursor(b).x == 2 && txt_buffer_cursor(b).y == 0);
	DD_EXPECT_EQ_U64(t, 0, txt_buffer_events(b).len);

	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("keep\nme")));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, txt_buffer_set_byte_lines(b, buffer_cstr("x"), 0));
	DD_EXPECT_STR(t, "keep\nme", buffer_document(b));
	buffer_free(t, b);
}

static void byte_lines_are_measured_as_they_are_read(dd_test* t)
{
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, txt_buffer_set_text(b, buffer_cstr("\t\t\t\t\t\t\t\t")));
	DD_EXPECT_EQ_I64(t, 32, txt_buffer_expanded_line_length(b, 0));
	DD_EXPECT_OK(t, txt_buffer_set_byte_lines(b, buffer_cstr("ab"), 16));
	DD_EXPECT_EQ_I64(t, 2, txt_buffer_expanded_line_length(b, 0));
	DD_EXPECT_OK(t, txt_buffer_set_byte_lines(b, buffer_cstr("\t\tx"), 3));
	DD_EXPECT_EQ_I64(t, 9, txt_buffer_expanded_line_length(b, 0));
	DD_EXPECT_OK(t, txt_buffer_set_byte_lines(b, buffer_cstr("abc"), SIZE_MAX));
	DD_EXPECT_EQ_U64(t, 1, txt_buffer_line_count(b));
	DD_EXPECT_STR(t, "abc", txt_buffer_line(b, 0));
	buffer_free(t, b);
}

/* ---- Scripts: the generator the goldens were made with ------------------------------------------------------ */

/* The generator the goldens were made with, so a seed gives the script the goldens hash. */
typedef struct buffer_rng
{
	uint64_t state;
} buffer_rng;

static uint32_t buffer_rng_next(buffer_rng* r)
{
	r->state ^= r->state << 13;
	r->state ^= r->state >> 7;
	r->state ^= r->state << 17;
	return (uint32_t)(r->state >> 16);
}

static size_t buffer_rng_below(buffer_rng* r, const size_t n)
{
	return n == 0 ? 0 : buffer_rng_next(r) % n;
}

static const char* const buffer_snippets[] = {"a",
                                              "bc",
                                              "x",
                                              " ",
                                              "  ",
                                              "\t",
                                              "\n",
                                              "\n\n",
                                              "\xC3\xA9",
                                              "\xE2\x82\xAC",
                                              "\xE6\xBC\xA2\xE5\xAD\x97",
                                              "\xF0\x9F\x98\x80",
                                              "two words",
                                              "one\ntwo",
                                              "\r\n",
                                              "(x)",
                                              "."};

static dd_string buffer_snippet(buffer_rng* r)
{
	return buffer_cstr(buffer_snippets[buffer_rng_below(r, sizeof buffer_snippets / sizeof buffer_snippets[0])]);
}

/* One to four snippets, into text. */
typedef struct buffer_text
{
	uint8_t bytes[64];
	size_t len;
} buffer_text;

static dd_string buffer_random_text(buffer_rng* r, buffer_text* text)
{
	text->len = 0;
	const size_t pieces = 1 + buffer_rng_below(r, 4);
	for (size_t i = 0; i < pieces; ++i)
	{
		const dd_string s = buffer_snippet(r);
		memcpy(text->bytes + text->len, s.p, s.len);
		text->len += s.len;
	}
	return dd_string_make(text->bytes, text->len);
}

static bool buffer_is_boundary(const dd_string line, const size_t i)
{
	return i == line.len || (line.p[i] & 0xC0) != 0x80;
}

/* A position on a character boundary of a line, chosen as the goldens' generator chooses it. */
static txt_location buffer_random_location(buffer_rng* r, const txt_buffer* b)
{
	const size_t y = buffer_rng_below(r, txt_buffer_line_count(b));
	const dd_string line = txt_buffer_line(b, y);
	size_t stops = 0;
	for (size_t i = 0; i <= line.len; ++i)
	{
		stops += buffer_is_boundary(line, i) ? 1 : 0;
	}
	size_t k = buffer_rng_below(r, stops);
	size_t x = 0;
	for (size_t i = 0; i <= line.len; ++i)
	{
		if (buffer_is_boundary(line, i))
		{
			if (k == 0)
			{
				x = i;
				break;
			}
			--k;
		}
	}
	return buffer_at((int32_t)x, (int32_t)y);
}

static txt_selection buffer_random_selection(buffer_rng* r, const txt_buffer* b)
{
	const txt_location first = buffer_random_location(r, b);
	return buffer_sel(first, buffer_random_location(r, b));
}

static txt_selection buffer_normalize(const txt_selection sel)
{
	const bool backwards = sel.end.y < sel.start.y || (sel.end.y == sel.start.y && sel.end.x < sel.start.x);
	return backwards ? buffer_sel(sel.end, sel.start) : sel;
}

static bool buffer_valid_location(const txt_buffer* b, const txt_location at)
{
	if (at.y < 0 || (size_t)at.y >= txt_buffer_line_count(b) || at.x < 0)
	{
		return false;
	}
	const dd_string line = txt_buffer_line(b, (size_t)at.y);
	return (size_t)at.x <= line.len && buffer_is_boundary(line, (size_t)at.x);
}

/* ---- Scripts: the state of each step ------------------------------------------------------------------------ */

static uint8_t buffer_state_storage[1 << 20];

static void buffer_add(txt_str_out* out, const char* text)
{
	txt_str_out_add(out, buffer_cstr(text));
}

static void buffer_add_int(txt_str_out* out, const int64_t v)
{
	char text[24];
	(void)snprintf(text, sizeof text, "%" PRId64, v);
	buffer_add(out, text);
}

static void buffer_add_loc(txt_str_out* out, const txt_location at)
{
	char text[48];
	(void)snprintf(text, sizeof text, "(%" PRId32 ",%" PRId32 ")", at.x, at.y);
	buffer_add(out, text);
}

static void buffer_add_sel(txt_str_out* out, const txt_selection sel)
{
	buffer_add_loc(out, sel.start);
	txt_str_out_byte(out, '-');
	buffer_add_loc(out, sel.end);
}

static void buffer_add_hex(txt_str_out* out, const dd_string s)
{
	static const char digits[] = "0123456789abcdef";
	for (size_t i = 0; i < s.len; ++i)
	{
		txt_str_out_byte(out, (uint8_t)digits[s.p[i] >> 4]);
		txt_str_out_byte(out, (uint8_t)digits[s.p[i] & 0x0F]);
	}
}

static void buffer_add_flag(txt_str_out* out, const char* name, const bool value)
{
	buffer_add(out, name);
	buffer_add(out, value ? "1;" : "0;");
}

/* Each request in words, joined by ';', then "overflow" when the log overflowed; the log is cleared. */
static void buffer_add_events(txt_str_out* out, txt_buffer* b)
{
	const txt_event_list events = txt_buffer_events(b);
	for (size_t i = 0; i < events.len; ++i)
	{
		const txt_event* e = &events.p[i];
		if (i != 0)
		{
			txt_str_out_byte(out, ';');
		}
		switch (e->kind)
		{
		case TXT_EVENT_INVALIDATE_LINES:
			buffer_add(out, "inv_lines ");
			buffer_add_int(out, e->first);
			txt_str_out_byte(out, ' ');
			buffer_add_int(out, e->last);
			break;
		case TXT_EVENT_LINES_CHANGED:
			buffer_add(out, "lines_changed ");
			buffer_add_int(out, e->first);
			txt_str_out_byte(out, ' ');
			buffer_add_int(out, e->last);
			break;
		case TXT_EVENT_LINE_COUNT_CHANGED:
			buffer_add(out, "line_count ");
			buffer_add_int(out, e->first);
			txt_str_out_byte(out, ' ');
			buffer_add_int(out, e->last);
			txt_str_out_byte(out, ' ');
			buffer_add_int(out, (int64_t)e->line_count);
			break;
		case TXT_EVENT_ENSURE_VISIBLE:
			buffer_add(out, "ensure ");
			buffer_add_int(out, e->at.x);
			txt_str_out_byte(out, ' ');
			buffer_add_int(out, e->at.y);
			break;
		case TXT_EVENT_INVALIDATE_VIEW: buffer_add(out, "view"); break;
		case TXT_EVENT_INVALIDATE_LAYOUT: buffer_add(out, "layout"); break;
		case TXT_EVENT_INVALIDATE_CARET: buffer_add(out, "caret"); break;
		case TXT_EVENT_INVALIDATE_SCROLLBAR: buffer_add(out, "scrollbar"); break;
		case TXT_EVENT_INVALIDATE_STATUS: buffer_add(out, "status"); break;
		}
	}
	if (events.overflow)
	{
		buffer_add(out, events.len != 0 ? ";overflow" : "overflow");
	}
	txt_buffer_clear_events(b);
}

/* Every answer a script compares after a step, as fields joined by ';'. */
static void buffer_add_state(txt_str_out* out, txt_buffer* b)
{
	buffer_add(out, "text=");
	buffer_add_hex(out, buffer_document(b));
	buffer_add(out, ";lines=");
	buffer_add_int(out, (int64_t)txt_buffer_line_count(b));
	buffer_add(out, ";caret=");
	buffer_add_loc(out, txt_buffer_cursor(b));
	buffer_add(out, ";anchor=");
	buffer_add_loc(out, txt_buffer_anchor(b));
	buffer_add(out, ";sel=");
	buffer_add_sel(out, txt_buffer_selection(b));
	buffer_add(out, ";");
	buffer_add_flag(out, "has=", txt_buffer_has_selection(b));
	buffer_add_flag(out, "mod=", txt_buffer_is_modified(b));
	buffer_add_flag(out, "ro=", txt_buffer_is_read_only(b));
	buffer_add_flag(out, "edit=", txt_buffer_query_editable(b));
	buffer_add_flag(out, "spell=", txt_buffer_spell_check(b));
	buffer_add_flag(out, "undo=", txt_buffer_can_undo(b));
	buffer_add_flag(out, "redo=", txt_buffer_can_redo(b));
	buffer_add(out, "max=");
	buffer_add_int(out, txt_buffer_max_line_length(b));
	buffer_add(out, ";tab=");
	buffer_add_int(out, txt_buffer_tab_size(b));

	const txt_location caret = txt_buffer_cursor(b);
	if (!buffer_valid_location(b, caret) || !buffer_valid_location(b, txt_buffer_anchor(b)) ||
	    !buffer_valid_location(b, txt_buffer_selection(b).start) ||
	    !buffer_valid_location(b, txt_buffer_selection(b).end))
	{
		return;
	}
	buffer_add(out, ";copy=");
	buffer_add_hex(out, buffer_copy(b));
	buffer_add(out, ";col=");
	buffer_add_int(out, txt_buffer_calc_offset(b, caret.y, caret.x));
	buffer_add(out, ";width=");
	buffer_add_int(out, txt_buffer_expanded_line_length(b, (size_t)caret.y));
	buffer_add(out, ";wl=");
	buffer_add_loc(out, txt_buffer_word_to_left(b, caret));
	buffer_add(out, ";wr=");
	buffer_add_loc(out, txt_buffer_word_to_right(b, caret));
	buffer_add(out, ";ws=");
	buffer_add_sel(out, txt_buffer_word_selection(b, caret, false));
	buffer_add(out, ";wsc=");
	buffer_add_sel(out, txt_buffer_word_selection_at_caret(b));
	buffer_add(out, ";ls=");
	buffer_add_sel(out, txt_buffer_line_selection(b, caret, true));
	buffer_add(out, ";ps=");
	buffer_add_sel(out, txt_buffer_pos_selection(b, caret, true));
	buffer_add(out, ";");
	buffer_add_flag(out, "in=", txt_buffer_is_inside_selection(b, caret));
}

/* ---- Scripts: the steps ------------------------------------------------------------------------------------- */

/* The results of a step's calls, in order: "end (x,y)", "at (x,y)", "sel (x,y)-(x,y)", "cut <hex>", or "fail" with
   the status's number for a call that failed. */
typedef struct buffer_results
{
	txt_str_out out;
	uint8_t bytes[1 << 15];
} buffer_results;

static void buffer_result_begin(buffer_results* r, const char* word)
{
	if (r->out.len != 0)
	{
		txt_str_out_byte(&r->out, ';');
	}
	buffer_add(&r->out, word);
}

static bool buffer_result_status(buffer_results* r, const dd_status s)
{
	if (s == DD_OK)
	{
		return true;
	}
	buffer_result_begin(r, "fail ");
	buffer_add_int(&r->out, (int64_t)s);
	return false;
}

/* at is read through a pointer, after the call that wrote it: an argument beside the call could be read before it. */
static void buffer_result_loc(buffer_results* r, const char* word, const dd_status s, const txt_location* at)
{
	if (buffer_result_status(r, s))
	{
		buffer_result_begin(r, word);
		buffer_add_loc(&r->out, *at);
	}
}

static void buffer_edit_once(buffer_rng* rng, txt_buffer* b, txt_group* g, buffer_results* r)
{
	buffer_text text;
	txt_location at = {0, 0};
	switch (buffer_rng_below(rng, 5))
	{
	case 0:
	{
		const txt_location where = buffer_random_location(rng, b);
		const dd_string s = buffer_snippet(rng);
		buffer_result_loc(r, "end ", txt_buffer_insert_text(g, where, s, &at), &at);
		break;
	}
	case 1:
	{
		const txt_location where = buffer_random_location(rng, b);
		const uint8_t c = (uint8_t)"abc 1-\n"[buffer_rng_below(rng, 7)];
		buffer_result_loc(r, "end ", txt_buffer_insert_char(g, where, c, &at), &at);
		break;
	}
	case 2:
	{
		const txt_selection sel = buffer_normalize(buffer_random_selection(rng, b));
		buffer_result_loc(r, "at ", txt_buffer_delete_selection(g, sel, &at), &at);
		break;
	}
	case 3:
	{
		const txt_location where = buffer_random_location(rng, b);
		buffer_result_loc(r, "at ", txt_buffer_delete_before(g, where, &at), &at);
		break;
	}
	default:
	{
		const txt_selection sel = buffer_normalize(buffer_random_selection(rng, b));
		const dd_string s = buffer_random_text(rng, &text);
		txt_selection result = {{0, 0}, {0, 0}};
		if (buffer_result_status(r, txt_buffer_replace_text(g, sel, s, &result)))
		{
			buffer_result_begin(r, "sel ");
			buffer_add_sel(&r->out, result);
		}
		break;
	}
	}
}

static void buffer_step_command(buffer_rng* rng, txt_buffer* b, buffer_results* r)
{
	size_t len = 0;
	switch (buffer_rng_below(rng, 8))
	{
	case 0:
	{
		static uint8_t cut[1 << 16];
		if (buffer_result_status(r, txt_buffer_edit_cut(b, dd_slice_u8_make(cut, sizeof cut), &len)))
		{
			buffer_result_begin(r, "cut ");
			buffer_add_hex(&r->out, dd_string_make(cut, len));
		}
		break;
	}
	case 1: (void)buffer_result_status(r, txt_buffer_edit_paste(b, buffer_snippet(rng))); break;
	case 2: (void)buffer_result_status(r, txt_buffer_edit_delete(b)); break;
	case 3: (void)buffer_result_status(r, txt_buffer_edit_delete_back(b)); break;
	case 4: (void)buffer_result_status(r, txt_buffer_edit_tab(b)); break;
	case 5: (void)buffer_result_status(r, txt_buffer_edit_untab(b)); break;
	case 6: (void)buffer_result_status(r, txt_buffer_edit_undo(b)); break;
	default: (void)buffer_result_status(r, txt_buffer_edit_redo(b)); break;
	}
}

static void buffer_step_move(buffer_rng* rng, txt_buffer* b)
{
	const bool selecting = buffer_rng_below(rng, 2) == 0;
	switch (buffer_rng_below(rng, 11))
	{
	case 0: txt_buffer_move_to(b, buffer_random_location(rng, b), selecting); break;
	case 1: txt_buffer_move_char_left(b, selecting); break;
	case 2: txt_buffer_move_char_right(b, selecting); break;
	case 3: txt_buffer_move_word_left(b, selecting); break;
	case 4: txt_buffer_move_word_right(b, selecting); break;
	case 5: txt_buffer_move_line_home(b, selecting); break;
	case 6: txt_buffer_move_line_end(b, selecting); break;
	case 7: txt_buffer_move_doc_home(b, selecting); break;
	case 8: txt_buffer_move_doc_end(b, selecting); break;
	default: txt_buffer_move_lines(b, (int32_t)buffer_rng_below(rng, 7) - 3, selecting); break;
	}
}

static void buffer_step_edits(buffer_rng* rng, txt_buffer* b, buffer_results* r)
{
	txt_group g;
	if (!buffer_result_status(r, txt_group_begin(b, &g)))
	{
		return;
	}
	const size_t edits = 1 + buffer_rng_below(rng, 3);
	for (size_t i = 0; i < edits; ++i)
	{
		buffer_edit_once(rng, b, &g, r);
	}
	txt_group_end(&g);
}

static void buffer_step_history(buffer_rng* rng, txt_buffer* b, buffer_results* r)
{
	const bool undo = buffer_rng_below(rng, 2) == 0;
	txt_location at = {0, 0};
	if (undo && txt_buffer_can_undo(b))
	{
		buffer_result_loc(r, "at ", txt_buffer_undo(b, &at), &at);
	}
	else if (!undo && txt_buffer_can_redo(b))
	{
		buffer_result_loc(r, "at ", txt_buffer_redo(b, &at), &at);
	}
}

static void buffer_step_select(buffer_rng* rng, txt_buffer* b)
{
	const txt_selection sel = buffer_random_selection(rng, b);
	switch (buffer_rng_below(rng, 3))
	{
	case 0: txt_buffer_select(b, sel); break;
	case 1: txt_buffer_set_anchor(b, sel.start); break;
	default: txt_buffer_set_cursor(b, sel.end); break;
	}
}

/* One step of a script, chosen as the goldens' generator chooses it. */
static void buffer_step(buffer_rng* rng, txt_buffer* b, buffer_results* r)
{
	buffer_text text;
	const size_t pick = buffer_rng_below(rng, 100);
	if (pick < 42)
	{
		buffer_step_edits(rng, b, r);
	}
	else if (pick < 52)
	{
		buffer_step_history(rng, b, r);
	}
	else if (pick < 58)
	{
		buffer_step_command(rng, b, r);
	}
	else if (pick < 80)
	{
		buffer_step_move(rng, b);
	}
	else if (pick < 86)
	{
		buffer_step_select(rng, b);
	}
	else if (pick < 89)
	{
		(void)buffer_result_status(r, txt_buffer_set_text(b, buffer_random_text(rng, &text)));
	}
	else if (pick < 91)
	{
		if (buffer_rng_below(rng, 2) == 0)
		{
			(void)buffer_result_status(r, txt_buffer_clear(b));
		}
		else
		{
			txt_buffer_reset(b);
		}
	}
	else if (pick < 93)
	{
		txt_buffer_set_read_only(b, buffer_rng_below(rng, 2) == 0);
	}
	else if (pick < 95)
	{
		txt_buffer_set_modified(b, buffer_rng_below(rng, 2) == 0);
	}
	else if (pick < 96)
	{
		txt_buffer_toggle_spell_check(b);
	}
	else if (pick < 97)
	{
		txt_buffer_invalidate_line(b, buffer_rng_below(rng, txt_buffer_line_count(b)));
	}
	else
	{
		(void)buffer_result_status(r, txt_buffer_edit_delete_back(b));
	}
}

/* A caret, anchor or selection past the text is one a view never leaves: before a step that finds one, all three go
   back to the start, and what that reports is dropped. */
static void buffer_repair(txt_buffer* b)
{
	const txt_selection sel = txt_buffer_selection(b);
	if (buffer_valid_location(b, txt_buffer_cursor(b)) && buffer_valid_location(b, txt_buffer_anchor(b)) &&
	    buffer_valid_location(b, sel.start) && buffer_valid_location(b, sel.end))
	{
		return;
	}
	txt_buffer_set_cursor(b, buffer_at(0, 0));
	txt_buffer_set_anchor(b, buffer_at(0, 0));
	txt_buffer_select(b, buffer_sel(buffer_at(0, 0), buffer_at(0, 0)));
	txt_buffer_clear_events(b);
}

/* FNV-1a 64, continued from h over s. */
static uint64_t buffer_fnv1a(uint64_t h, const dd_string s)
{
	for (size_t i = 0; i < s.len; ++i)
	{
		h ^= s.p[i];
		h *= UINT64_C(0x100000001b3);
	}
	return h;
}

/* Replays the script of seed for steps steps and checks one hash for all of them: FNV-1a 64 run over each step's
   "<requests>|<results>|<state>" and a line feed, in order. */
static void buffer_replay(dd_test* t, txt_diff* diff, const uint64_t seed, const size_t steps, const uint64_t expected)
{
	static buffer_results results;
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	txt_buffer_clear_events(b);
	buffer_rng rng = {seed * UINT64_C(0x9e3779b97f4a7c15) + 1};
	uint64_t hash = UINT64_C(0xcbf29ce484222325);
	bool fits = true;
	dd_string last = {NULL, 0};
	for (size_t step = 0; step < steps; ++step)
	{
		buffer_repair(b);
		results.out = txt_str_out_make(dd_slice_u8_make(results.bytes, sizeof results.bytes));
		buffer_step(&rng, b, &results);
		txt_str_out state = txt_str_out_make(dd_slice_u8_make(buffer_state_storage, sizeof buffer_state_storage));
		buffer_add_events(&state, b);
		txt_str_out_byte(&state, '|');
		txt_str_out_add(&state, txt_str_out_text(&results.out));
		txt_str_out_byte(&state, '|');
		buffer_add_state(&state, b);
		txt_str_out_byte(&state, '\n');
		fits = fits && txt_str_out_fits(&state) && txt_str_out_fits(&results.out);
		last = txt_str_out_text(&state);
		hash = buffer_fnv1a(hash, last);
	}
	if (!fits || hash != expected)
	{
		char what[400];
		(void)snprintf(what, sizeof what, "seed %" PRIu64 " after %zu steps, the last: %.*s", seed, steps,
		               (int)(last.len < 300 ? last.len : 300), (const char*)last.p);
		txt_diff_note(diff, what);
	}
	buffer_free(t, b);
}

/* ---- The golden file ---------------------------------------------------------------------------------------- */

static dd_string buffer_hex_field(dd_string* record, const dd_slice_u8 storage, bool* ok)
{
	size_t len = 0;
	if (!txt_golden_hex(txt_golden_field(record), storage, &len))
	{
		*ok = false;
	}
	return dd_string_make(storage.p, len);
}

static bool buffer_check_expand(txt_buffer* b, dd_string* record, bool* ok)
{
	static uint8_t text[4096];
	static uint8_t expected[8192];
	const dd_string s = buffer_hex_field(record, dd_slice_u8_make(text, sizeof text), ok);
	const size_t offset = (size_t)txt_golden_u64(txt_golden_field(record));
	const size_t count = (size_t)txt_golden_u64(txt_golden_field(record));
	const dd_string want = buffer_hex_field(record, dd_slice_u8_make(expected, sizeof expected), ok);
	size_t len = 0;
	const dd_status st = txt_buffer_expand(b, s, offset, count, buffer_out(), &len);
	return buffer_same(buffer_written(st, len), want);
}

static bool buffer_check_text(txt_buffer* b, dd_string* record, bool* ok)
{
	static uint8_t doc[8192];
	static uint8_t sep[16];
	static uint8_t expected[16384];
	const dd_string text = buffer_hex_field(record, dd_slice_u8_make(doc, sizeof doc), ok);
	txt_selection sel;
	sel.start.x = (int32_t)txt_golden_i64(txt_golden_field(record));
	sel.start.y = (int32_t)txt_golden_i64(txt_golden_field(record));
	sel.end.x = (int32_t)txt_golden_i64(txt_golden_field(record));
	sel.end.y = (int32_t)txt_golden_i64(txt_golden_field(record));
	const dd_string separator = buffer_hex_field(record, dd_slice_u8_make(sep, sizeof sep), ok);
	const dd_string want = buffer_hex_field(record, dd_slice_u8_make(expected, sizeof expected), ok);
	if (txt_buffer_set_text(b, text) != DD_OK)
	{
		return false;
	}
	size_t len = 0;
	const dd_status st = txt_buffer_text(b, sel, separator, buffer_out(), &len);
	return buffer_same(buffer_written(st, len), want);
}

/* An append record: the seed's document is made from its text when the seed changes, and the line appended. */
static bool buffer_check_append(dd_test* t, txt_buffer** appending, uint64_t* seed, dd_string* record, bool* ok)
{
	static uint8_t first[4096];
	static uint8_t line[4096];
	static uint8_t expected[16384];
	const uint64_t this_seed = txt_golden_u64(txt_golden_field(record));
	const dd_string text = buffer_hex_field(record, dd_slice_u8_make(first, sizeof first), ok);
	const dd_string appended = buffer_hex_field(record, dd_slice_u8_make(line, sizeof line), ok);
	const dd_string want = buffer_hex_field(record, dd_slice_u8_make(expected, sizeof expected), ok);
	const uint64_t lines = txt_golden_u64(txt_golden_field(record));
	const int64_t longest = txt_golden_i64(txt_golden_field(record));
	if (*appending == NULL || this_seed != *seed)
	{
		buffer_free(t, *appending);
		*appending = buffer_new(t);
		*seed = this_seed;
		if (*appending == NULL || txt_buffer_set_text(*appending, text) != DD_OK)
		{
			return false;
		}
	}
	return txt_buffer_append_line(*appending, appended) == DD_OK && buffer_same(buffer_document(*appending), want) &&
	       txt_buffer_line_count(*appending) == lines && txt_buffer_max_line_length(*appending) == longest;
}

/* Each record of golden/text_buffer.txt is one answer of an earlier implementation's text buffer, text in hex:
     expand <text> <offset> <count> <the text with its tabs expanded>
     text <document> <start x> <start y> <end x> <end y> <separator> <the selection's text>
     append <seed> <first text> <line> <document after> <line count> <longest line>
     replay <seed> <steps> <the hash of the script's steps, 16 hex digits>
   The replays leave out the scripts where that implementation put the caret inside a character (seeds 14, 48, 61, 64,
   69, 77, 107 and 1004), and a step's state leaves out the approximate offset that did it. */
static void the_corpora_and_scripts_match_the_golden_file(dd_test* t)
{
	txt_golden g;
	if (!txt_golden_open(t, "text_buffer.txt", &g))
	{
		return;
	}
	txt_buffer* b = buffer_new(t);
	if (b == NULL)
	{
		return;
	}
	txt_buffer* appending = NULL;
	uint64_t append_seed = 0;
	txt_diff diff = {0, {0}};
	dd_string record;
	while (txt_golden_next(&g, &record))
	{
		const dd_string line = record;
		const dd_string tag = txt_golden_field(&record);
		bool ok = true;
		bool same = true;
		if (txt_golden_is(tag, "expand"))
		{
			same = buffer_check_expand(b, &record, &ok);
		}
		else if (txt_golden_is(tag, "text"))
		{
			same = buffer_check_text(b, &record, &ok);
		}
		else if (txt_golden_is(tag, "append"))
		{
			same = buffer_check_append(t, &appending, &append_seed, &record, &ok);
		}
		else if (txt_golden_is(tag, "replay"))
		{
			const uint64_t seed = txt_golden_u64(txt_golden_field(&record));
			const size_t steps = (size_t)txt_golden_u64(txt_golden_field(&record));
			buffer_replay(t, &diff, seed, steps, txt_golden_x64(txt_golden_field(&record)));
		}
		else
		{
			ok = false;
		}
		if (!ok || !same)
		{
			char what[300];
			(void)snprintf(what, sizeof what, "%s: %.*s", ok ? "differs" : "malformed",
			               (int)(line.len < 240 ? line.len : 240), (const char*)line.p);
			txt_diff_note(&diff, what);
		}
	}
	buffer_free(t, appending);
	buffer_free(t, b);
	txt_golden_read_some(t, &g);
	txt_diff_none(t, &diff);
}

static const dd_test_case buffer_cases[] = {
	{"a_buffer_lives_in_the_callers_block", a_buffer_lives_in_the_callers_block},
	{"every_refused_allocation_fails_cleanly", every_refused_allocation_fails_cleanly},
	{"the_document_grows_in_a_few_large_pieces", the_document_grows_in_a_few_large_pieces},
	{"typing_into_a_long_line_does_not_copy_it", typing_into_a_long_line_does_not_copy_it},
	{"undo_and_redo_reserve_what_the_steps_need", undo_and_redo_reserve_what_the_steps_need},
	{"the_history_keeps_to_its_limit", the_history_keeps_to_its_limit},
	{"text_too_long_for_the_slice_writes_nothing_and_says_what_it_needs",
     text_too_long_for_the_slice_writes_nothing_and_says_what_it_needs},
	{"edits_record_the_requests_they_make", edits_record_the_requests_they_make},
	{"a_full_log_reports_overflow", a_full_log_reports_overflow},
	{"text_is_edited_and_undone", text_is_edited_and_undone},
	{"undo_tracks_the_saved_branch", undo_tracks_the_saved_branch},
	{"lines_split_and_join_and_the_caret_moves_by_utf8", lines_split_and_join_and_the_caret_moves_by_utf8},
	{"the_caret_lands_on_a_character_start", the_caret_lands_on_a_character_start},
	{"positions_are_clamped_after_a_replacement", positions_are_clamped_after_a_replacement},
	{"set_text_splits_lines_and_revalidates_positions", set_text_splits_lines_and_revalidates_positions},
	{"the_buffer_keeps_its_own_copy_of_the_text", the_buffer_keeps_its_own_copy_of_the_text},
	{"appending_a_line_drops_what_was_undone", appending_a_line_drops_what_was_undone},
	{"a_lone_cr_is_undone_with_the_character_after_it", a_lone_cr_is_undone_with_the_character_after_it},
	{"offset_approx_handles_negative_and_tabs", offset_approx_handles_negative_and_tabs},
	{"move_to_and_text_clamp_out_of_range_positions", move_to_and_text_clamp_out_of_range_positions},
	{"composite_edits_are_atomic_on_oom_and_long_line_undo_succeeds",
     composite_edits_are_atomic_on_oom_and_long_line_undo_succeeds},
	{"selected_text_is_copied", selected_text_is_copied},
	{"the_editing_commands_type_delete_undo_and_redo", the_editing_commands_type_delete_undo_and_redo},
	{"return_breaks_the_line", return_breaks_the_line},
	{"byte_lines_hold_the_bytes_in_order", byte_lines_hold_the_bytes_in_order},
	{"byte_lines_keep_the_flags_clear_the_history_and_report_nothing",
     byte_lines_keep_the_flags_clear_the_history_and_report_nothing},
	{"byte_lines_are_measured_as_they_are_read", byte_lines_are_measured_as_they_are_read},
	{"the_corpora_and_scripts_match_the_golden_file", the_corpora_and_scripts_match_the_golden_file},
};

const dd_test_suite txt_buffer_suite = {"text.buffer", buffer_cases, sizeof buffer_cases / sizeof buffer_cases[0]};

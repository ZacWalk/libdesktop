// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: views - base's checked accessors of typed views and slices, the views of an object's bytes, and the bounded
// text buffer.

#include "base_tests.h"

static const dd_string words[] = {DD_STR("alpha"), DD_STR(""), DD_STR("gamma")};

static void typed_views_take_sub_ranges(dd_test* t)
{
	uint16_t values[4] = {1, 2, 3, 4};
	const uint16_t source[2] = {7, 8};
	const dd_slice_u16 whole = ld_slice_u16_make(values, 4);
	dd_view_u16 tail;
	ld_slice_u16_copy(ld_slice_u16_sub(whole, 2, 2), ld_view_u16_make(source, 2));
	DD_EXPECT_EQ_U64(t, 7, values[2]);
	DD_EXPECT_EQ_U64(t, 8, values[3]);
	ld_slice_u16_fill(ld_slice_u16_sub(whole, 0, 2), 5);
	DD_EXPECT_EQ_U64(t, 5, values[1]);
	tail = ld_view_u16_from(ld_slice_u16_view(whole), 3);
	DD_EXPECT_EQ_U64(t, 1, tail.len);
	DD_EXPECT_EQ_U64(t, 8, ld_view_u16_at(tail, 0));
}

static void float_and_string_views_copy_and_fill(dd_test* t)
{
	float weights[3] = {0.5f, 1.5f, 2.5f};
	dd_string names[2] = {DD_STR("a"), DD_STR("b")};
	ld_slice_f32_fill(ld_slice_f32_sub(ld_slice_f32_make(weights, 3), 1, 2), 4.0f);
	DD_EXPECT(t, weights[0] == 0.5f && weights[1] == 4.0f && weights[2] == 4.0f);
	ld_slice_string_copy(ld_slice_string_make(names, 2), ld_view_string_make(words, 2));
	DD_EXPECT_STR(t, "alpha", ld_view_string_at(ld_slice_string_view(ld_slice_string_make(names, 2)), 0));
	DD_EXPECT_EQ_U64(t, 0, ld_view_string_at(ld_view_string_make(words, 3), 1).len);
	DD_EXPECT_STR(t, "mm", ld_string_sub(dd_string_cstr("gamma"), 2, 2));
}

static void byte_views_sub_and_index(dd_test* t)
{
	static const uint8_t bytes[] = {10, 20, 30, 40};
	dd_view_u8 v = ld_view_u8_make(bytes, sizeof bytes);
	DD_EXPECT_EQ_U64(t, 30, ld_view_u8_at(ld_view_u8_from(v, 2), 0));
	DD_EXPECT_EQ_U64(t, 2, ld_view_u8_sub(v, 1, 2).len);
	DD_EXPECT_EQ_U64(t, 0, ld_view_u8_sub(v, 4, 0).len);
	DD_EXPECT(t, dd_view_u8_make(NULL, 5).len == 0);
	DD_EXPECT(t, dd_view_u8_make(bytes, 0).p == NULL);
}

typedef struct settings
{
	bool show_hidden;
	int32_t volume;
} settings;

static void object_views_cover_the_object(dd_test* t)
{
	settings object = {true, 7};
	const dd_view_u8 bytes = dd_view_of(&object, sizeof object);
	DD_EXPECT(t, bytes.p == (const uint8_t*)&object && bytes.len == sizeof object);
	ld_slice_u8_fill(dd_slice_of(&object, sizeof object), 0);
	DD_EXPECT(t, !object.show_hidden && object.volume == 0);
}

static void text_buffers_cut_and_terminate(dd_test* t)
{
	uint8_t storage[8];
	ld_string_buf buf = ld_string_buf_make(ld_slice_u8_make(storage, sizeof storage));
	ld_string_buf none;
	ld_string_buf_add(&buf, dd_string_cstr("abc"));
	ld_string_buf_add_u64(&buf, 12345);
	DD_EXPECT_STR(t, "abc1234", ld_string_buf_text(&buf));
	DD_EXPECT(t, buf.truncated && storage[7] == 0);
	none = ld_string_buf_make(ld_slice_u8_make(NULL, 0));
	ld_string_buf_add(&none, dd_string_cstr("x"));
	DD_EXPECT(t, none.len == 0 && none.truncated);
}

/* A cut never splits a UTF-8 sequence, and nothing shorter slips in after it. */
static void text_buffers_cut_at_a_code_point(dd_test* t)
{
	uint8_t storage[6];
	ld_string_buf buf = ld_string_buf_make(ld_slice_u8_make(storage, sizeof storage));
	ld_string_buf_add(&buf, dd_string_cstr("ab"));
	ld_string_buf_add(&buf, dd_string_cstr("\xE2\x82\xAC\xE2\x82\xAC")); /* two euro signs: one fits whole */
	DD_EXPECT_STR(t, "ab\xE2\x82\xAC", ld_string_buf_text(&buf));
	DD_EXPECT(t, buf.truncated && storage[5] == 0);
	ld_string_buf_add(&buf, dd_string_cstr("c"));
	DD_EXPECT_EQ_U64(t, 5, buf.len);

	buf = ld_string_buf_make(ld_slice_u8_make(storage, sizeof storage));
	ld_string_buf_add(&buf, dd_string_cstr("abcd\xC3\xA9"));
	DD_EXPECT_STR(t, "abcd", ld_string_buf_text(&buf));
	DD_EXPECT(t, buf.truncated && storage[4] == 0);

	/* Stray continuation bytes are no sequence to keep whole: they are cut where they fall. */
	buf = ld_string_buf_make(ld_slice_u8_make(storage, sizeof storage));
	ld_string_buf_add(&buf, dd_string_cstr("a\x80\x80\x80\x80\x80\x80"));
	DD_EXPECT_EQ_U64(t, 5, buf.len);
}

static const dd_test_case view_cases[] = {
	{"typed_views_take_sub_ranges", typed_views_take_sub_ranges},
	{"float_and_string_views_copy_and_fill", float_and_string_views_copy_and_fill},
	{"byte_views_sub_and_index", byte_views_sub_and_index},
	{"object_views_cover_the_object", object_views_cover_the_object},
	{"text_buffers_cut_and_terminate", text_buffers_cut_and_terminate},
	{"text_buffers_cut_at_a_code_point", text_buffers_cut_at_a_code_point},
};

const dd_test_suite base_view_suite = {"base.views", view_cases, sizeof view_cases / sizeof view_cases[0]};

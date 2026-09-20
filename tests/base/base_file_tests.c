// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: dd.h's files in memory - read-only over a view, read and written over a fixed buffer or growing in an
// arena - and its pictures' layouts and orientations.

#include "base_tests.h"

#include <string.h>

static void view_files_read_by_position(dd_test* t)
{
	static const uint8_t bytes[] = {1, 2, 3, 4, 5};
	dd_view_file f = {{bytes, sizeof bytes}};
	dd_file_reader r = dd_view_file_reader(&f);
	uint8_t out[4] = {0};
	size_t got = 99;
	DD_EXPECT_EQ_U64(t, 5, r.size(r.ctx));
	DD_EXPECT_OK(t, r.read_at(r.ctx, 3, dd_slice_u8_make(out, sizeof out), &got));
	DD_EXPECT_EQ_U64(t, 2, got);
	DD_EXPECT(t, out[0] == 4 && out[1] == 5);
	DD_EXPECT_OK(t, r.read_at(r.ctx, 9, dd_slice_u8_make(out, sizeof out), &got));
	DD_EXPECT_EQ_U64(t, 0, got);
	DD_EXPECT_STATUS(t, DD_TRUNCATED, dd_file_read_exact(&r, 2, dd_slice_u8_make(out, sizeof out)));
	DD_EXPECT_OK(t, dd_file_read_exact(&r, 1, dd_slice_u8_make(out, sizeof out)));
	DD_EXPECT(t, out[0] == 2 && out[3] == 5);
}

static void fixed_memory_files_refuse_to_grow(dd_test* t)
{
	uint8_t buffer[8];
	dd_memory_file m;
	dd_file_writer w;
	static const uint8_t data[] = {9, 8, 7};
	dd_memory_file_fixed(&m, dd_slice_u8_make(buffer, sizeof buffer), 0);
	w = dd_memory_file_writer(&m);
	DD_EXPECT_OK(t, w.write_at(w.ctx, 2, dd_view_u8_make(data, sizeof data)));
	DD_EXPECT_EQ_U64(t, 5, dd_memory_file_bytes(&m).len);
	DD_EXPECT(t, buffer[0] == 0 && buffer[1] == 0 && buffer[2] == 9 && buffer[4] == 7);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, w.write_at(w.ctx, 7, dd_view_u8_make(data, sizeof data)));
	DD_EXPECT_OK(t, w.resize(w.ctx, 3));
	DD_EXPECT_EQ_U64(t, 3, dd_memory_file_bytes(&m).len);
}

static void growable_memory_files_grow_in_their_arena(dd_test* t)
{
	dd_arena a;
	dd_memory_file m;
	dd_file_writer w;
	dd_file_reader r;
	uint8_t chunk[1000];
	uint8_t back[4];
	size_t got = 0;
	size_t i;
	dd_arena_init_growable(&a, t->alloc, 0);
	dd_memory_file_growable(&m, &a);
	w = dd_memory_file_writer(&m);
	r = dd_memory_file_reader(&m);
	memset(chunk, 0x5A, sizeof chunk);
	for (i = 0; i < 10; ++i)
	{
		DD_EXPECT_OK(t, w.write_at(w.ctx, (uint64_t)i * sizeof chunk, dd_view_u8_make(chunk, sizeof chunk)));
	}
	DD_EXPECT_EQ_U64(t, 10000, r.size(r.ctx));
	DD_EXPECT_OK(t, r.read_at(r.ctx, 9998, dd_slice_u8_make(back, sizeof back), &got));
	DD_EXPECT(t, got == 2 && back[0] == 0x5A && back[1] == 0x5A);
	dd_arena_free(&a);
}

static void a_fixed_budget_refuses_as_a_limit(dd_test* t)
{
	uint64_t budget[16];
	uint8_t chunk[300];
	dd_arena a;
	dd_memory_file m;
	dd_file_writer w;
	memset(chunk, 1, sizeof chunk);
	dd_arena_init(&a, dd_slice_of(budget, sizeof budget));
	dd_memory_file_growable(&m, &a);
	w = dd_memory_file_writer(&m);
	DD_EXPECT_STATUS(t, DD_LIMIT, w.write_at(w.ctx, 0, dd_view_u8_make(chunk, sizeof chunk)));
	DD_EXPECT_EQ_U64(t, 0, dd_memory_file_bytes(&m).len);
}

static void picture_layouts_are_sized_and_checked(dd_test* t)
{
	size_t stride = 0;
	size_t size = 0;
	DD_EXPECT(t, dd_image_layout(DD_PIXEL_BGRA8, 3, 2, &stride, &size));
	DD_EXPECT_EQ_U64(t, 12, stride);
	DD_EXPECT_EQ_U64(t, 24, size);
	DD_EXPECT(t, dd_image_layout(DD_PIXEL_NV12, 5, 3, &stride, &size));
	DD_EXPECT_EQ_U64(t, 6, stride);
	DD_EXPECT_EQ_U64(t, 6 * (3 + 2), size);
	DD_EXPECT(t, dd_image_layout(DD_PIXEL_P010, 4, 4, &stride, &size));
	DD_EXPECT_EQ_U64(t, 8, stride);
	DD_EXPECT_EQ_U64(t, 8 * 6, size);
	DD_EXPECT(t, dd_image_layout(DD_PIXEL_RGBA16, 1, 1, &stride, &size) && size == 8);
	DD_EXPECT(t, !dd_image_layout(DD_PIXEL_GRAY8, 0, 4, &stride, &size));
	DD_EXPECT(t, !dd_image_layout((dd_pixel_format)99, 1, 1, &stride, &size));
	DD_EXPECT(t, !dd_image_layout(DD_PIXEL_BGRX8, INT32_MAX, INT32_MAX, &stride, &size) || sizeof(size_t) > 4);
}

static void orientations_come_from_numbers(dd_test* t)
{
	dd_image_slice s;
	dd_image_view v;
	uint8_t pixel[4] = {1, 2, 3, 4};
	DD_EXPECT(t, dd_orientation_from_u32(6) == DD_ORIENTATION_RIGHT_TOP);
	DD_EXPECT(t, dd_orientation_from_u32(0) == DD_ORIENTATION_NONE);
	DD_EXPECT(t, dd_orientation_from_u32(9) == DD_ORIENTATION_NONE);
	DD_EXPECT(t, dd_orientation_swaps_axes(DD_ORIENTATION_LEFT_BOTTOM));
	DD_EXPECT(t, !dd_orientation_swaps_axes(DD_ORIENTATION_BOTTOM_RIGHT));
	memset(&s, 0, sizeof s);
	s.pixels = pixel;
	s.stride = 4;
	s.width = 1;
	s.height = 1;
	s.format = DD_PIXEL_BGRA8;
	v = dd_image_slice_view(s);
	DD_EXPECT(t, v.pixels == pixel && v.orientation == DD_ORIENTATION_NONE && !v.limited_range);
	DD_EXPECT_EQ_U64(t, 4, dd_pixel_bytes(v.format));
}

static const dd_test_case file_cases[] = {
	{"view_files_read_by_position", view_files_read_by_position},
	{"fixed_memory_files_refuse_to_grow", fixed_memory_files_refuse_to_grow},
	{"growable_memory_files_grow_in_their_arena", growable_memory_files_grow_in_their_arena},
	{"a_fixed_budget_refuses_as_a_limit", a_fixed_budget_refuses_as_a_limit},
	{"picture_layouts_are_sized_and_checked", picture_layouts_are_sized_and_checked},
	{"orientations_come_from_numbers", orientations_come_from_numbers},
};

const dd_test_suite base_file_suite = {"base.files", file_cases, sizeof file_cases / sizeof file_cases[0]};

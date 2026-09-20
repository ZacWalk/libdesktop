// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: base's points, sizes and rectangles: the integer set over edges, the float set over an origin and an extent,
// with inputs on quarter steps so every float answer is exact.

#include "base_tests.h"

#include <math.h>

static ld_rect rect(int32_t l, int32_t t, int32_t r, int32_t b)
{
	ld_rect x;
	x.left = l;
	x.top = t;
	x.right = r;
	x.bottom = b;
	return x;
}

static ld_rectf rectf(float x, float y, float w, float h)
{
	ld_rectf r;
	r.x = x;
	r.y = y;
	r.width = w;
	r.height = h;
	return r;
}

static bool same(ld_rect a, ld_rect b)
{
	return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

static bool same_f(ld_rectf a, ld_rectf b)
{
	return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

static void integer_rectangles_meet_and_join(dd_test* t)
{
	const ld_rect a = rect(0, 0, 10, 10);
	const ld_rect overlapping = rect(5, 5, 15, 15);
	const ld_rect touching = rect(10, 0, 20, 10);
	const ld_rect nested = rect(2, 2, 8, 8);
	const ld_rect empty = rect(4, 4, 4, 9);
	const ld_rect inside_out = rect(7, 3, 3, 7);
	DD_EXPECT(t, ld_rect_intersects(a, overlapping));
	DD_EXPECT(t, same(rect(5, 5, 10, 10), ld_rect_intersect(a, overlapping)));
	DD_EXPECT(t, !ld_rect_intersects(a, touching));
	DD_EXPECT(t, same(rect(0, 0, 0, 0), ld_rect_intersect(a, touching)));
	DD_EXPECT(t, same(nested, ld_rect_intersect(a, nested)));
	DD_EXPECT(t, same(rect(0, 0, 15, 15), ld_rect_union(a, overlapping)));
	DD_EXPECT(t, same(rect(0, 0, 20, 10), ld_rect_union(a, touching)));
	DD_EXPECT(t, same(a, ld_rect_union(a, empty)));
	DD_EXPECT(t, same(a, ld_rect_union(inside_out, a)));
	DD_EXPECT(t, ld_rect_is_empty(empty) && ld_rect_is_empty(inside_out) && !ld_rect_is_empty(a));
}

static void integer_points_lie_in_rectangles_far_edges_excluded(dd_test* t)
{
	const ld_rect a = rect(0, 0, 10, 10);
	ld_point p = {10, 10};
	ld_point outside = {-1, 4};
	ld_size by = {-3, 4};
	DD_EXPECT(t, !ld_rect_contains(a, p));
	DD_EXPECT(t, ld_rect_contains(a, (ld_point){0, 0}) && ld_rect_contains(a, (ld_point){9, 9}));
	DD_EXPECT(t, !ld_rect_contains(a, (ld_point){10, 5}) && !ld_rect_contains(a, (ld_point){5, 10}));
	DD_EXPECT(t, !ld_rect_contains(rect(5, 5, 5, 9), (ld_point){5, 6}));
	DD_EXPECT(t, !ld_rect_contains(a, outside));
	DD_EXPECT(t, same(rect(10, 10, 20, 20), ld_rect_offset(a, p)));
	DD_EXPECT(t, same(rect(3, -4, 7, 14), ld_rect_inflate(a, by)));
	p = ld_point_offset(p, by);
	DD_EXPECT(t, p.x == 7 && p.y == 14);
	DD_EXPECT(t, ld_size_is_empty((ld_size){5, 0}) && !ld_size_is_empty((ld_size){1, 2}));
	DD_EXPECT(t, ld_size_is_empty((ld_size){-1, 5}) && ld_size_is_empty((ld_size){5, -1}));
	DD_EXPECT(t, ld_size_inflate((ld_size){1, 2}, 2).width == 3 && ld_size_inflate((ld_size){1, 2}, 2).height == 4);
}

/* Moving and growing hold at the ends of int32 rather than wrap. */
static void integer_operations_saturate(dd_test* t)
{
	const ld_rect wide = rect(INT32_MIN + 1, -5, INT32_MAX - 1, 5);
	DD_EXPECT(t, same(rect(INT32_MIN, -15, INT32_MAX, 15), ld_rect_inflate(wide, (ld_size){10, 10})));
	DD_EXPECT(t, same(rect(INT32_MAX, 0, INT32_MAX, 10),
	                  ld_rect_offset(rect(INT32_MAX - 3, 0, INT32_MAX, 10), (ld_point){5, 0})));
	DD_EXPECT(t, same(rect(INT32_MIN, 0, INT32_MIN, 10),
	                  ld_rect_offset(rect(INT32_MIN + 3, 0, INT32_MIN + 4, 10), (ld_point){-5, 0})));
	const ld_point p = ld_point_offset((ld_point){INT32_MAX, INT32_MIN}, (ld_size){1, -1});
	DD_EXPECT(t, p.x == INT32_MAX && p.y == INT32_MIN);
	const ld_size s = ld_size_inflate((ld_size){INT32_MAX, 3}, 7);
	DD_EXPECT(t, s.width == INT32_MAX && s.height == 10);
	DD_EXPECT(t, same(rect(INT32_MAX, 0, INT32_MIN, 0), ld_rect_inflate(rect(0, 0, 0, 0), (ld_size){INT32_MIN, 0})));
}

static void float_rectangles_meet_exactly(dd_test* t)
{
	const ld_rectf a = rectf(0.0f, 0.0f, 10.0f, 10.0f);
	const ld_rectf b = rectf(1.25f, 2.5f, 4.0f, 3.5f);
	const ld_rectf beside = rectf(10.0f, 0.0f, 5.0f, 2.0f);
	const ld_rectf flat = rectf(2.0f, 2.0f, 0.0f, 6.0f);
	const ld_rectf apart = rectf(-2.5f, 0.5f, 1.0f, 1.0f);
	DD_EXPECT(t, ld_rectf_intersects(a, b));
	DD_EXPECT(t, same_f(b, ld_rectf_intersect(a, b)));
	DD_EXPECT(t, ld_rectf_contains_rect(a, b) && !ld_rectf_contains_rect(b, a));
	DD_EXPECT(t, !ld_rectf_intersects(a, beside));
	DD_EXPECT(t, same_f(rectf(0.0f, 0.0f, 0.0f, 0.0f), ld_rectf_intersect(a, apart)));
	DD_EXPECT(t, ld_rectf_is_empty(flat) && !ld_rectf_is_empty(b));
	DD_EXPECT(t, !ld_rectf_is_empty(rectf(0.0f, 0.0f, 1e-9f, 1e-9f)));
	DD_EXPECT(t, ld_rectf_is_empty(rectf(0.0f, 0.0f, NAN, 1.0f)) && ld_rectf_is_empty(rectf(0.0f, 0.0f, 1.0f, -1.0f)));
	DD_EXPECT(t, same_f(rectf(1.25f, 2.5f, 4.0f, 3.5f), ld_rectf_intersect(b, a)));
}

static void float_points_lie_in_rectangles_far_edges_excluded(dd_test* t)
{
	const ld_rectf a = rectf(0.0f, 0.0f, 10.0f, 10.0f);
	const ld_pointf corner = {10.0f, 10.0f};
	const ld_pointf in = {1.25f, 2.5f};
	const ld_sizef by = {1.5f, 0.25f};
	ld_pointf moved;
	DD_EXPECT(t, ld_rectf_contains(a, in) && !ld_rectf_contains(a, corner));
	DD_EXPECT(t, same_f(rectf(1.25f, 2.5f, 10.0f, 10.0f), ld_rectf_offset(a, in)));
	DD_EXPECT(t, same_f(rectf(-1.5f, -0.25f, 13.0f, 10.5f), ld_rectf_inflate(a, by)));
	moved = ld_pointf_offset(in, by);
	DD_EXPECT(t, moved.x == 2.75f && moved.y == 2.75f);
	DD_EXPECT(t, ld_sizef_is_empty((ld_sizef){0.0f, 0.0f}) && ld_sizef_is_empty((ld_sizef){5.0f, 0.0f}));
	DD_EXPECT(t, ld_sizef_is_empty((ld_sizef){NAN, 5.0f}) && !ld_sizef_is_empty((ld_sizef){5.0f, 0.5f}));
}

static const dd_test_case geometry_cases[] = {
	{"integer_rectangles_meet_and_join", integer_rectangles_meet_and_join},
	{"integer_points_lie_in_rectangles_far_edges_excluded", integer_points_lie_in_rectangles_far_edges_excluded},
	{"integer_operations_saturate", integer_operations_saturate},
	{"float_rectangles_meet_exactly", float_rectangles_meet_exactly},
	{"float_points_lie_in_rectangles_far_edges_excluded", float_points_lie_in_rectangles_far_edges_excluded},
};

const dd_test_suite base_geometry_suite = {"base.geometry", geometry_cases,
                                           sizeof geometry_cases / sizeof geometry_cases[0]};

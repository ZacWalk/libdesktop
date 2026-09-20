// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the suites of the canvas primitives. Each draw_paint_* is held, over one pattern, to the digest of what an
// earlier implementation's software canvas drew of the same call, and the polygon geometry to that implementation's
// outlines, in the golden suite; a clipped painter is held to the whole canvas inside its clip, and the rounded stroke,
// the image radius and the planar refusal are held by hand, in the plain one.

#include "draw_tests.h"

#include "canvas.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	CANVAS_W = 64,
	CANVAS_H = 48
};

/* ---- Patterns --------------------------------------------------------------------------------------------------- */

/* The fixed sequence of bytes the deleted comparisons painted over, so the digests are of the same canvases. */
typedef struct canvas_pattern
{
	uint32_t state;
} canvas_pattern;

static canvas_pattern pattern_make(uint32_t seed)
{
	canvas_pattern p;
	p.state = (seed * 2654435761u) | 1u;
	return p;
}

static uint8_t pattern_byte(canvas_pattern* p)
{
	p->state ^= p->state << 13;
	p->state ^= p->state >> 17;
	p->state ^= p->state << 5;
	return (uint8_t)(p->state >> 11);
}

static uint16_t pattern_word(canvas_pattern* p)
{
	const uint16_t low = pattern_byte(p);
	const uint16_t high = pattern_byte(p);
	return (uint16_t)(low | high << 8);
}

/* A picture of the format, every visible byte of every row from the pattern of seed. */
static bool pattern_picture(dd_test* t, int32_t w, int32_t h, dd_pixel_format format, uint32_t seed,
                            draw_test_picture* out)
{
	canvas_pattern p = pattern_make(seed);
	const size_t row = (size_t)w * draw_pixel_size(format);
	if (!draw_test_picture_make(t, format, w, h, out))
	{
		return false;
	}
	for (int32_t y = 0; y < h; ++y)
	{
		uint8_t* line = out->slice.pixels + (ptrdiff_t)y * out->slice.stride;
		for (size_t i = 0; i < row; ++i)
		{
			line[i] = pattern_byte(&p);
		}
	}
	return true;
}

/* A wide picture, each sixteen-bit channel a full-range value from the pattern. */
static bool wide_pattern_picture(dd_test* t, int32_t w, int32_t h, dd_pixel_format format, uint32_t seed,
                                 draw_test_picture* out)
{
	canvas_pattern p = pattern_make(seed);
	if (!draw_test_picture_make(t, format, w, h, out))
	{
		return false;
	}
	for (int32_t y = 0; y < h; ++y)
	{
		uint8_t* line = out->slice.pixels + (ptrdiff_t)y * out->slice.stride;
		for (int32_t x = 0; x < w * 4; ++x)
		{
			const uint16_t v = pattern_word(&p);
			line[(size_t)x * 2] = (uint8_t)(v & 0xffu);
			line[(size_t)x * 2 + 1] = (uint8_t)(v >> 8);
		}
	}
	return true;
}

static ld_rect rect(int32_t left, int32_t top, int32_t right, int32_t bottom)
{
	return draw_test_rect(left, top, right, bottom);
}

static ld_pointf point(float x, float y)
{
	return draw_test_pointf(x, y);
}

static draw_color colour(float r, float g, float b, float a)
{
	return draw_test_color(r, g, b, a);
}

static ld_rect whole_picture(void)
{
	return rect(0, 0, 0, 0);
}

static draw_quad quad_of(ld_pointf a, ld_pointf b, ld_pointf c, ld_pointf d)
{
	draw_quad q;
	q.a = a;
	q.b = b;
	q.c = c;
	q.d = d;
	return q;
}

static draw_polygon_style polygon_style_of(draw_paint fill, draw_color border, float border_width, bool crisp)
{
	draw_polygon_style s;
	memset(&s, 0, sizeof s);
	s.fill = fill;
	s.border = border;
	s.border_width = border_width;
	s.crisp = crisp;
	return s;
}

/* ---- One primitive call ----------------------------------------------------------------------------------------- */

typedef enum canvas_kind
{
	OP_FILL_RECT = 0,
	OP_CLEAR = 1,
	OP_ROUNDED = 2,
	OP_STROKE_ROUNDED = 3,
	OP_GRADIENT = 4,
	OP_BORDER = 5,
	OP_SHADOW = 6,
	OP_FILL_ELLIPSE = 7,
	OP_STROKE_ELLIPSE = 8,
	OP_LINE = 9,
	OP_POLYLINE = 10,
	OP_TRIANGLE = 11,
	OP_POLYGON = 12,
	OP_GLYPH_COVERAGE = 13,
	OP_GLYPH_COLOUR = 14,
	OP_IMAGE = 15,
	OP_IMAGE_QUAD = 16
} canvas_kind;

/* A call of one primitive, the fields its kind reads set. */
typedef struct canvas_op
{
	canvas_kind kind;
	ld_rect r;
	ld_rect r2;
	draw_color c;
	draw_color c2;
	int32_t n;
	float f;
	ld_pointf a;
	ld_pointf b;
	ld_pointf p3;
	draw_pointf_view points;
	const draw_polygon_style* style;
	const dd_image_view* view;
	const draw_quad* quad;
	const draw_transform* transform;
	draw_sampler sampler;
	dd_status status; /* what a call that answers one answered */
} canvas_op;

static canvas_op op_make(canvas_kind kind)
{
	canvas_op op;
	memset(&op, 0, sizeof op);
	op.kind = kind;
	op.sampler = DRAW_SAMPLER_POINT;
	return op;
}

static void op_apply(const draw_painter* p, canvas_op* op)
{
	op->status = DD_OK;
	switch (op->kind)
	{
	case OP_FILL_RECT: draw_paint_fill_rect(p, op->r, op->c); break;
	case OP_CLEAR: draw_paint_clear(p, op->r, op->c); break;
	case OP_ROUNDED: draw_paint_fill_rounded_rect(p, op->r, op->n, op->c); break;
	case OP_STROKE_ROUNDED: draw_paint_stroke_rounded_rect(p, op->r, op->n, op->f, op->c); break;
	case OP_GRADIENT: draw_paint_fill_rect_gradient(p, op->r, op->c, op->c2); break;
	case OP_BORDER: draw_paint_fill_border(p, op->r, op->r2, op->c, op->c2); break;
	case OP_SHADOW: draw_paint_fill_shadow(p, op->r, op->n, op->f); break;
	case OP_FILL_ELLIPSE: draw_paint_fill_ellipse(p, op->r, op->c); break;
	case OP_STROKE_ELLIPSE: draw_paint_stroke_ellipse(p, op->r, op->f, op->c); break;
	case OP_LINE: draw_paint_line(p, op->a, op->b, op->f, op->c); break;
	case OP_POLYLINE: op->status = draw_paint_polyline(p, op->points, op->f, op->c); break;
	case OP_TRIANGLE: draw_paint_fill_triangle(p, op->a, op->b, op->p3, op->c); break;
	case OP_POLYGON: op->status = draw_paint_polygon(p, op->points, op->style); break;
	case OP_GLYPH_COVERAGE: draw_paint_glyph_coverage(p, op->view, op->r, op->r2, op->c); break;
	case OP_GLYPH_COLOUR: draw_paint_glyph_colour(p, op->view, op->r, op->r2); break;
	case OP_IMAGE: op->status = draw_paint_image(p, op->view, op->r, op->r2, op->n, op->f, op->sampler); break;
	case OP_IMAGE_QUAD:
		op->status = draw_paint_image_quad(p, op->view, op->r, op->quad, op->f, op->sampler, op->transform);
		break;
	}
}

/* Runs ops over a canvas on picture, with the clip given, from a scratch arena of its own. */
static void run_draw(dd_test* t, const draw_test_picture* picture, bool opaque, ld_rect clip, canvas_op* ops,
                     size_t count)
{
	dd_arena scratch;
	draw_painter p;
	memset(&p, 0, sizeof p);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	p.canvas = draw_canvas_of(picture->slice);
	p.canvas.opaque = opaque;
	p.clip = clip;
	p.k = draw_kernels_select(draw_test_cpu(), DRAW_KERNELS_BEST);
	p.scratch = &scratch;
	for (size_t i = 0; i < count; ++i)
	{
		op_apply(&p, &ops[i]);
	}
	dd_arena_free(&scratch);
}

/* ---- Against an earlier implementation's software canvas -------------------------------------------------------- */

/* The comparisons of one test, numbered in the order they ran, as the goldens number them. */
typedef struct canvas_run
{
	dd_test* t;
	const char* key;
	int seq;
} canvas_run;

static canvas_run run_begin(dd_test* t, const char* key)
{
	canvas_run run;
	run.t = t;
	run.key = key;
	run.seq = 0;
	return run;
}

/* Draws op over the pattern of seed and holds the canvas to the digest of what the earlier implementation drew; a
   primitive that should paint must change the canvas. */
static void same_pixels(canvas_run* run, bool opaque, uint32_t seed, canvas_op op, bool expect_change)
{
	dd_test* t = run->t;
	char label[160];
	char name[160];
	draw_test_picture drawn;
	draw_test_picture base;
	(void)snprintf(label, sizeof label, "%s %d", run->key, run->seq);
	run->seq += 1;
	draw_test_slug(label, name, sizeof name);
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, seed, &drawn))
	{
		return;
	}
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, seed, &base))
	{
		draw_test_picture_free(&drawn);
		return;
	}
	run_draw(t, &drawn, opaque, rect(0, 0, CANVAS_W, CANVAS_H), &op, 1);
	draw_test_expect_golden_digest(t, "canvas.digest", name, draw_test_digest_picture(draw_test_picture_view(&drawn)));
	if (expect_change)
	{
		char words[200];
		(void)snprintf(words, sizeof words, "%s drew nothing", label);
		dd_test_expect(t, !draw_test_same_pixels(draw_test_picture_view(&drawn), draw_test_picture_view(&base)), words,
		               __FILE__, __LINE__);
	}
	draw_test_picture_free(&base);
	draw_test_picture_free(&drawn);
}

static void fills_and_clears(dd_test* t)
{
	static const ld_rect rects[6] = {{2, 3, 40, 30}, {-5, -3, 20, 12}, {10, 20, 70, 60},
	                                 {0, 0, 64, 48}, {5, 5, 15, 9},    {30, 10, 31, 40}};
	const draw_color colours[6] = {colour(0.2f, 0.4f, 0.6f, 0.5f),    colour(1.0f, 0.0f, 0.0f, 1.0f),
	                               colour(0.5f, 0.5f, 0.5f, 0.0005f), colour(0.3f, 0.6f, 0.9f, 0.999f),
	                               colour(0.7f, 0.1f, 0.4f, 0.0f),    colour(0.9f, 0.8f, 0.1f, 0.25f)};
	const draw_color clears[2] = {colour(0.2f, 0.6f, 0.9f, 0.4f), colour(0.8f, 0.3f, 0.1f, 1.0f)};
	canvas_run run = run_begin(t, "test_fills_and_clears");
	for (int o = 0; o < 2; ++o)
	{
		for (size_t i = 0; i < 6; ++i)
		{
			canvas_op op = op_make(OP_FILL_RECT);
			op.r = rects[i];
			op.c = colours[i];
			same_pixels(&run, o != 0, 1, op, colours[i].a > 0.0f);
		}
		for (size_t i = 0; i < 2; ++i)
		{
			canvas_op op = op_make(OP_CLEAR);
			op.r = rect(0, 0, CANVAS_W, CANVAS_H);
			op.c = clears[i];
			same_pixels(&run, o != 0, 2, op, true);
		}
	}
}

static void rounded_rects(dd_test* t)
{
	static const int32_t radii[6] = {0, 1, 3, 6, 9, 40};
	static const ld_rect bounds[3] = {{3, 4, 40, 30}, {0, 0, 64, 48}, {8, 6, 20, 14}};
	static const float alphas[2] = {1.0f, 0.6f};
	canvas_run run = run_begin(t, "test_rounded_rects");
	for (int o = 0; o < 2; ++o)
	{
		for (size_t r = 0; r < 6; ++r)
		{
			for (size_t b = 0; b < 3; ++b)
			{
				for (size_t a = 0; a < 2; ++a)
				{
					canvas_op op = op_make(OP_ROUNDED);
					op.r = bounds[b];
					op.n = radii[r];
					op.c = colour(0.3f, 0.7f, 0.2f, alphas[a]);
					same_pixels(&run, o != 0, 3, op, true);
				}
			}
		}
	}
}

static void gradients_and_borders(dd_test* t)
{
	const draw_color stops[2][2] = {{colour(1.0f, 0.0f, 0.0f, 1.0f), colour(0.0f, 0.0f, 1.0f, 1.0f)},
	                                {colour(0.2f, 0.5f, 0.7f, 0.5f), colour(0.9f, 0.1f, 0.2f, 0.3f)}};
	static const ld_rect bars[4] = {{2, 2, 50, 20}, {10, 30, 11, 40}, {0, 0, 64, 48}, {7, 9, 8, 40}};
	static const ld_rect rings[4][2] = {{{10, 10, 50, 40}, {6, 6, 54, 44}},
	                                    {{20, 4, 40, 44}, {18, 2, 44, 46}},
	                                    {{30, 12, 31, 40}, {28, 10, 33, 45}},
	                                    {{8, 9, 52, 41}, {4, 5, 56, 45}}};
	canvas_run run = run_begin(t, "test_gradients_and_borders");
	for (int o = 0; o < 2; ++o)
	{
		for (size_t s = 0; s < 2; ++s)
		{
			for (size_t b = 0; b < 4; ++b)
			{
				canvas_op op = op_make(OP_GRADIENT);
				op.r = bars[b];
				op.c = stops[s][0];
				op.c2 = stops[s][1];
				same_pixels(&run, o != 0, 4, op, true);
			}
		}
		for (size_t r = 0; r < 4; ++r)
		{
			for (size_t s = 0; s < 2; ++s)
			{
				canvas_op op = op_make(OP_BORDER);
				op.r = rings[r][0];
				op.r2 = rings[r][1];
				op.c = stops[s][0];
				op.c2 = stops[s][1];
				same_pixels(&run, o != 0, 5, op, true);
			}
		}
	}
}

static void shadows(dd_test* t)
{
	static const ld_rect rects[5] = {{10, 8, 40, 30},
	                                 {4, 4, 60, 40},
	                                 {10, 10, 14, 14},
	                                 {0, 0, 64, 48},
	                                 {20, 20, 22, 22}};
	static const int32_t widths[5] = {6, 3, 8, 1, 4};
	static const float alphas[5] = {0.5f, 1.0f, 0.7f, 0.35f, 0.9f};
	canvas_run run = run_begin(t, "test_shadows");
	for (int o = 0; o < 2; ++o)
	{
		for (size_t i = 0; i < 5; ++i)
		{
			canvas_op op = op_make(OP_SHADOW);
			op.r = rects[i];
			op.n = widths[i];
			op.f = alphas[i];
			same_pixels(&run, o != 0, 6, op, true);
		}
	}
}

static void ellipses(dd_test* t)
{
	static const ld_rect bounds[4] = {{2, 3, 40, 30}, {5, 5, 11, 50}, {0, 0, 64, 48}, {30, 2, 33, 40}};
	static const ld_rect stroke_rects[6] = {{2, 3, 40, 30}, {2, 3, 40, 30},   {5, 4, 50, 44},
	                                        {0, 0, 64, 48}, {10, 10, 30, 20}, {12, 12, 52, 36}};
	static const float stroke_widths[6] = {1.5f, 0.5f, 2.0f, 4.0f, 20.0f, 1.0f};
	static const float alphas[2] = {1.0f, 0.7f};
	canvas_run run = run_begin(t, "test_ellipses");
	for (int o = 0; o < 2; ++o)
	{
		for (size_t a = 0; a < 2; ++a)
		{
			const draw_color c = colour(0.9f, 0.5f, 0.1f, alphas[a]);
			for (size_t b = 0; b < 4; ++b)
			{
				canvas_op op = op_make(OP_FILL_ELLIPSE);
				op.r = bounds[b];
				op.c = c;
				same_pixels(&run, o != 0, 7, op, true);
			}
			for (size_t s = 0; s < 6; ++s)
			{
				canvas_op op = op_make(OP_STROKE_ELLIPSE);
				op.r = stroke_rects[s];
				op.f = stroke_widths[s];
				op.c = c;
				same_pixels(&run, o != 0, 8, op, true);
			}
		}
	}
}

static draw_color colour_of_line(void)
{
	return colour(0.2f, 0.7f, 0.9f, 0.8f);
}

static void lines_and_polylines(dd_test* t)
{
	const ld_pointf ends[6][2] = {{{4.25f, 4.5f}, {58.75f, 12.0f}}, {{0.5f, 40.5f}, {63.5f, 2.25f}},
	                              {{10.1f, 5.2f}, {12.9f, 46.8f}},  {{20.5f, 20.5f}, {20.5f, 20.5f}},
	                              {{-4.0f, 8.0f}, {70.0f, 30.0f}},  {{30.2f, 4.7f}, {33.3f, 44.9f}}};
	static const float line_widths[6] = {2.0f, 0.5f, 1.0f, 3.0f, 4.0f, 2.25f};
	static const ld_pointf first[4] = {{8, 30}, {22, 18}, {38, 34}, {50, 10}};
	static const ld_pointf second[5] = {{3, 3}, {6, 40}, {9, 4}, {12, 44}, {15, 2}};
	static const ld_pointf third[3] = {{10.25f, 10.75f}, {30.5f, 12.125f}, {25.75f, 40.5f}};
	const draw_pointf_view polylines[3] = {{first, 4}, {second, 5}, {third, 3}};
	static const float widths[3] = {1.0f, 2.5f, 0.75f};
	canvas_run run = run_begin(t, "test_lines_and_polylines");
	for (int o = 0; o < 2; ++o)
	{
		for (size_t i = 0; i < 6; ++i)
		{
			canvas_op op = op_make(OP_LINE);
			op.a = ends[i][0];
			op.b = ends[i][1];
			op.f = line_widths[i];
			op.c = colour_of_line();
			same_pixels(&run, o != 0, 9, op, true);
		}
		for (size_t i = 0; i < 3; ++i)
		{
			for (size_t w = 0; w < 3; ++w)
			{
				canvas_op op = op_make(OP_POLYLINE);
				op.points = polylines[i];
				op.f = widths[w];
				op.c = colour_of_line();
				same_pixels(&run, o != 0, 10, op, true);
			}
		}
	}
}

/* A long zigzag across the canvas: many segments reach the same rows, at the widths the scenes use. */
static void thick_polylines(dd_test* t)
{
	static const float widths[4] = {2.0f, 3.0f, 4.0f, 6.0f};
	ld_pointf zigzag[24];
	canvas_run run = run_begin(t, "test_thick_polylines");
	for (int i = 0; i < 24; ++i)
	{
		zigzag[i] = point(2.0f + (float)i * 2.5f, (i % 2) != 0 ? 4.0f : 44.0f);
	}
	for (int o = 0; o < 2; ++o)
	{
		for (size_t w = 0; w < 4; ++w)
		{
			canvas_op op = op_make(OP_POLYLINE);
			op.points.p = zigzag;
			op.points.len = 24;
			op.f = widths[w];
			op.c = colour_of_line();
			same_pixels(&run, o != 0, 10, op, true);
		}
	}
}

static void triangles(dd_test* t)
{
	const ld_pointf corners[5][3] = {{{2, 3}, {40, 5}, {12, 40}},
	                                 {{12, 40}, {40, 5}, {2, 3}},
	                                 {{10.3f, 2.7f}, {55.9f, 20.25f}, {21.4f, 46.6f}},
	                                 {{1, 1}, {5, 5}, {9, 9}},
	                                 {{-10, -10}, {80, 20}, {20, 70}}};
	const draw_color colours[5] = {colour(0.2f, 0.9f, 0.4f, 1.0f), colour(0.2f, 0.9f, 0.4f, 0.5f),
	                               colour(0.6f, 0.2f, 0.8f, 1.0f), colour(1.0f, 1.0f, 1.0f, 1.0f),
	                               colour(0.1f, 0.3f, 0.7f, 0.6f)};
	canvas_run run = run_begin(t, "test_triangles");
	for (int o = 0; o < 2; ++o)
	{
		for (size_t i = 0; i < 5; ++i)
		{
			canvas_op op = op_make(OP_TRIANGLE);
			op.a = corners[i][0];
			op.b = corners[i][1];
			op.p3 = corners[i][2];
			op.c = colours[i];
			/* The collinear one draws nothing. */
			same_pixels(&run, o != 0, 11, op, i != 3);
		}
	}
}

/* ---- Polygons ----------------------------------------------------------------------------------------------- */

enum
{
	POLYGON_STYLES = 8
};

static void polygon_styles(draw_polygon_style* out)
{
	const draw_color edge = colour(0.1f, 0.1f, 0.1f, 1.0f);
	const draw_color none = colour(0.0f, 0.0f, 0.0f, 0.0f);
	const draw_paint translucent = draw_paint_solid(colour(0.2f, 0.6f, 0.9f, 0.8f));
	const draw_paint opaque = draw_paint_solid(colour(0.9f, 0.4f, 0.1f, 1.0f));
	const draw_paint linear = draw_paint_linear(point(4.0f, 4.0f), colour(1.0f, 0.0f, 0.0f, 1.0f), point(60.0f, 40.0f),
	                                            colour(0.0f, 0.0f, 1.0f, 0.5f));
	const draw_paint radial = draw_paint_radial(point(30.0f, 20.0f), 25.0f, colour(1.0f, 1.0f, 0.0f, 1.0f),
	                                            colour(0.0f, 0.5f, 0.0f, 0.0f));
	out[0] = polygon_style_of(translucent, none, 0.0f, false);
	out[1] = polygon_style_of(opaque, edge, 1.5f, false);
	out[2] = polygon_style_of(linear, edge, 0.6f, false);
	out[3] = polygon_style_of(radial, edge, 4.0f, false);
	out[4] = polygon_style_of(opaque, edge, 1.5f, true);
	out[5] = polygon_style_of(translucent, edge, 2.0f, true);
	out[6] = polygon_style_of(linear, none, 0.0f, true);
	out[7] = polygon_style_of(radial, edge, 1.0f, false);
}

static const ld_pointf square_outline[4] = {{4, 4}, {60, 4}, {60, 44}, {4, 44}};
static const ld_pointf l_outline[6] = {{4, 4}, {30, 4}, {30, 20}, {50, 20}, {50, 44}, {4, 44}};
static const ld_pointf star_outline[10] = {{32, 2},  {38, 20}, {58, 20}, {42, 32}, {48, 46},
                                           {32, 36}, {16, 46}, {22, 32}, {6, 20},  {26, 20}};
static const ld_pointf triangle_outline[3] = {{3.5f, 5.25f}, {50.75f, 9.5f}, {20.125f, 44.875f}};
/* A self-crossing star with a non-zero area: its middle winds twice, so the non-zero rule fills it. */
static const ld_pointf pentagram_outline[5] = {{32, 3}, {44, 44}, {6, 18}, {58, 18}, {20, 44}};
static const ld_pointf bowtie_outline[4] = {{4, 4}, {60, 44}, {60, 4}, {4, 44}};

static draw_pointf_view outline_view(const ld_pointf* p, size_t n)
{
	draw_pointf_view v;
	v.p = p;
	v.len = n;
	return v;
}

static void polygons(dd_test* t)
{
	const draw_pointf_view outlines[5] = {outline_view(square_outline, 4), outline_view(l_outline, 6),
	                                      outline_view(star_outline, 10), outline_view(triangle_outline, 3),
	                                      outline_view(pentagram_outline, 5)};
	draw_polygon_style styles[POLYGON_STYLES];
	canvas_run run = run_begin(t, "test_polygons");
	polygon_styles(styles);
	for (int o = 0; o < 2; ++o)
	{
		for (size_t i = 0; i < 5; ++i)
		{
			for (size_t s = 0; s < POLYGON_STYLES; ++s)
			{
				canvas_op op = op_make(OP_POLYGON);
				op.points = outlines[i];
				op.style = &styles[s];
				same_pixels(&run, o != 0, 12, op, true);
			}
		}
	}
}

/* A degenerate outline may draw nothing, so the canvas need not change. */
static void degenerate_polygons(dd_test* t)
{
	const ld_pointf repeats[6] = {{4, 4}, {4, 4}, {40, 4}, {40, 4}, {40, 30}, {4, 30}};
	const ld_pointf two[2] = {{4, 4}, {40, 30}};
	const ld_pointf collinear[3] = {{1, 1}, {20, 20}, {40, 40}};
	const ld_pointf with_nan[4] = {{4, 4}, {NAN, 5}, {40, 4}, {40, 30}};
	const ld_pointf closing[4] = {{4, 4}, {40, 4}, {40, 30}, {4, 4}};
	const draw_pointf_view outlines[6] = {outline_view(repeats, 6),   outline_view(two, 2),
	                                      outline_view(collinear, 3), outline_view(with_nan, 4),
	                                      outline_view(closing, 4),   outline_view(bowtie_outline, 4)};
	const draw_polygon_style style = polygon_style_of(draw_paint_solid(colour(0.4f, 0.4f, 0.8f, 1.0f)),
	                                                  colour(0.0f, 0.0f, 0.0f, 1.0f), 1.0f, false);
	canvas_run run = run_begin(t, "test_degenerate_polygons");
	for (size_t i = 0; i < 6; ++i)
	{
		canvas_op op = op_make(OP_POLYGON);
		op.points = outlines[i];
		op.style = &style;
		same_pixels(&run, false, 13, op, false);
	}
}

/* ---- Glyphs, images and quads ------------------------------------------------------------------------------- */

static dd_image_view grey_view(const uint8_t* pixels, int32_t w, int32_t h)
{
	dd_image_view v;
	memset(&v, 0, sizeof v);
	v.pixels = pixels;
	v.stride = w;
	v.width = w;
	v.height = h;
	v.format = DD_PIXEL_GRAY8;
	return v;
}

static void glyphs(dd_test* t)
{
	static const ld_point places[3] = {{5, 4}, {-3, -2}, {58, 40}};
	static const float alphas[2] = {1.0f, 0.5f};
	static uint8_t packed[12 * 10];
	static uint8_t sheet[20 * 16];
	canvas_pattern p = pattern_make(22);
	draw_test_picture colour_page;
	dd_image_view page;
	dd_image_view atlas;
	dd_image_view colour_view;
	canvas_run run = run_begin(t, "test_glyphs");
	for (size_t i = 0; i < sizeof packed; ++i)
	{
		packed[i] = pattern_byte(&p);
	}
	for (size_t i = 0; i < sizeof sheet; ++i)
	{
		sheet[i] = pattern_byte(&p);
	}
	page = grey_view(packed, 12, 10);
	atlas = grey_view(sheet, 20, 16);
	for (int o = 0; o < 2; ++o)
	{
		for (size_t a = 0; a < 2; ++a)
		{
			const draw_color c = colour(0.9f, 0.6f, 0.2f, alphas[a]);
			canvas_op crop = op_make(OP_GLYPH_COVERAGE);
			for (size_t i = 0; i < 3; ++i)
			{
				canvas_op op = op_make(OP_GLYPH_COVERAGE);
				op.view = &page;
				op.r = rect(0, 0, 12, 10);
				op.r2 = rect(places[i].x, places[i].y, places[i].x + 12, places[i].y + 10);
				op.c = c;
				same_pixels(&run, o != 0, 14, op, true);
			}
			/* A crop of the sheet: the glyph's rect in it, drawn where the glyph's box lands. */
			crop.view = &atlas;
			crop.r = rect(3, 2, 15, 12);
			crop.r2 = rect(5, 4, 17, 14);
			crop.c = c;
			same_pixels(&run, o != 0, 15, crop, true);
		}
	}
	/* A colour glyph: a crop of its page's BGRA, blended with the page's own alpha. */
	if (!pattern_picture(t, 9, 7, DD_PIXEL_BGRA8, 23, &colour_page))
	{
		return;
	}
	colour_view = draw_test_picture_view(&colour_page);
	for (int o = 0; o < 2; ++o)
	{
		canvas_op op = op_make(OP_GLYPH_COLOUR);
		op.view = &colour_view;
		op.r = rect(1, 1, 7, 6);
		op.r2 = rect(3, 4, 9, 9);
		same_pixels(&run, o != 0, 16, op, true);
	}
	draw_test_picture_free(&colour_page);
}

static const draw_sampler samplers[3] = {DRAW_SAMPLER_POINT, DRAW_SAMPLER_BILINEAR, DRAW_SAMPLER_BICUBIC};

static void images(dd_test* t)
{
	static const ld_rect srcs[6] = {{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0},
	                                {1, 1, 6, 5}, {2, 1, 8, 6}, {-1, 0, 5, 5}};
	static const ld_rect dsts[6] = {{2, 3, 40, 30}, {5, 5, 8, 6},   {-10, -4, 30, 20},
	                                {3, 3, 9, 8},   {4, 5, 10, 10}, {0, 0, 6, 5}};
	static const float alphas[3] = {1.0f, 0.5f, 0.9995f};
	draw_test_picture sources[2];
	canvas_run run = run_begin(t, "test_images");
	if (!pattern_picture(t, 13, 9, DD_PIXEL_BGRA8, 31, &sources[0]))
	{
		return;
	}
	if (!pattern_picture(t, 11, 7, DD_PIXEL_BGRX8, 32, &sources[1]))
	{
		draw_test_picture_free(&sources[0]);
		return;
	}
	for (size_t k = 0; k < 2; ++k)
	{
		const dd_image_view view = draw_test_picture_view(&sources[k]);
		for (int o = 0; o < 2; ++o)
		{
			for (size_t s = 0; s < 3; ++s)
			{
				for (size_t i = 0; i < 6; ++i)
				{
					for (size_t a = 0; a < 3; ++a)
					{
						canvas_op op = op_make(OP_IMAGE);
						op.view = &view;
						op.r = srcs[i];
						op.r2 = dsts[i];
						op.f = alphas[a];
						op.sampler = samplers[s];
						same_pixels(&run, o != 0, 33, op, true);
					}
				}
			}
		}
	}
	/* The radius is accepted and not applied: the picture is the one drawn with no radius at all. */
	{
		const dd_image_view view = draw_test_picture_view(&sources[0]);
		canvas_op op = op_make(OP_IMAGE);
		op.view = &view;
		op.r = whole_picture();
		op.r2 = rect(4, 4, 30, 24);
		op.n = 7;
		op.f = 1.0f;
		op.sampler = DRAW_SAMPLER_BILINEAR;
		same_pixels(&run, false, 34, op, true);
	}
	draw_test_picture_free(&sources[1]);
	draw_test_picture_free(&sources[0]);
}

/* Wide pictures, read as their byte copy is where no transform grades them. */
static void wide_pictures(dd_test* t)
{
	static const ld_rect srcs[2] = {{1, 1, 7, 5}, {0, 0, 0, 0}};
	static const float alphas[2] = {1.0f, 0.6f};
	draw_test_picture wides[2];
	canvas_run run = run_begin(t, "test_wide_pictures");
	if (!wide_pattern_picture(t, 9, 6, DD_PIXEL_RGBA16, 41, &wides[0]))
	{
		return;
	}
	if (!wide_pattern_picture(t, 9, 6, DD_PIXEL_RGBX16, 42, &wides[1]))
	{
		draw_test_picture_free(&wides[0]);
		return;
	}
	for (size_t k = 0; k < 2; ++k)
	{
		const dd_image_view view = draw_test_picture_view(&wides[k]);
		for (int o = 0; o < 2; ++o)
		{
			for (size_t s = 0; s < 3; ++s)
			{
				for (size_t i = 0; i < 2; ++i)
				{
					for (size_t a = 0; a < 2; ++a)
					{
						canvas_op op = op_make(OP_IMAGE);
						op.view = &view;
						op.r = srcs[i];
						op.r2 = rect(2, 2, 40, 30);
						op.f = alphas[a];
						op.sampler = samplers[s];
						same_pixels(&run, o != 0, 43, op, true);
					}
				}
			}
		}
	}
	draw_test_picture_free(&wides[1]);
	draw_test_picture_free(&wides[0]);
}

/* A transform that grades and optionally warps the picture. */
static void make_transform(bool grade, bool warp, draw_transform* d)
{
	draw_transform_identity(d);
	for (int32_t i = 0; i < DRAW_TRANSFORM_CURVE_LEN; ++i)
	{
		d->curve[i] = (float)pow((double)i / 255.0, 0.8);
	}
	d->has_color_changes = grade;
	d->saturation = 0.6f;
	d->vibrance = 0.3f;
	d->red_gain = 1.1f;
	d->green_gain = 0.9f;
	d->blue_gain = 1.05f;
	d->has_perspective = warp;
	d->perspective_horizontal = 0.25f;
	d->perspective_vertical = -0.15f;
}

static void quads(dd_test* t)
{
	static const float alphas[2] = {1.0f, 0.6f};
	static draw_transform graded;
	static draw_transform warped;
	static draw_transform both;
	const draw_transform* transforms[3] = {&graded, &warped, &both};
	const draw_quad shapes[3] = {
		quad_of(point(5.2f, 4.7f), point(40.4f, 4.7f), point(40.4f, 30.9f), point(5.2f, 30.9f)),
		quad_of(point(10, 5), point(50, 12), point(44, 40), point(4, 33)),
		quad_of(point(-6, 8), point(60, -4), point(70, 44), point(2, 50)),
	};
	draw_test_picture sources[2];
	draw_test_picture wide;
	canvas_run run = run_begin(t, "test_quads");
	make_transform(true, false, &graded);
	make_transform(false, true, &warped);
	make_transform(true, true, &both);
	if (!pattern_picture(t, 13, 9, DD_PIXEL_BGRA8, 51, &sources[0]))
	{
		return;
	}
	if (!pattern_picture(t, 11, 7, DD_PIXEL_BGRX8, 52, &sources[1]))
	{
		draw_test_picture_free(&sources[0]);
		return;
	}
	if (!wide_pattern_picture(t, 13, 9, DD_PIXEL_RGBA16, 53, &wide))
	{
		draw_test_picture_free(&sources[1]);
		draw_test_picture_free(&sources[0]);
		return;
	}
	for (size_t k = 0; k < 2; ++k)
	{
		const dd_image_view view = draw_test_picture_view(&sources[k]);
		for (int o = 0; o < 2; ++o)
		{
			for (size_t s = 0; s < 3; ++s)
			{
				for (size_t q = 0; q < 3; ++q)
				{
					for (size_t a = 0; a < 2; ++a)
					{
						canvas_op op = op_make(OP_IMAGE_QUAD);
						op.view = &view;
						op.r = whole_picture();
						op.quad = &shapes[q];
						op.f = alphas[a];
						op.sampler = samplers[s];
						same_pixels(&run, o != 0, 54, op, true);
						for (size_t g = 0; g < 3; ++g)
						{
							op.transform = transforms[g];
							same_pixels(&run, o != 0, 55, op, true);
						}
					}
				}
			}
		}
	}
	/* A wide picture: graded from its sixteen bits, and read as its byte copy without a transform. */
	{
		const dd_image_view wide_view = draw_test_picture_view(&wide);
		for (int o = 0; o < 2; ++o)
		{
			for (size_t q = 0; q < 3; ++q)
			{
				canvas_op op = op_make(OP_IMAGE_QUAD);
				op.view = &wide_view;
				op.r = whole_picture();
				op.quad = &shapes[q];
				op.f = 1.0f;
				op.sampler = DRAW_SAMPLER_BICUBIC;
				op.transform = &both;
				same_pixels(&run, o != 0, 56, op, true);
				op.sampler = DRAW_SAMPLER_BILINEAR;
				op.transform = NULL;
				same_pixels(&run, o != 0, 57, op, true);
			}
		}
	}
	draw_test_picture_free(&wide);
	draw_test_picture_free(&sources[1]);
	draw_test_picture_free(&sources[0]);
}

/* ---- Polygon geometry against an earlier implementation's outlines ------------------------------------------ */

typedef struct geometry_digest
{
	uint64_t value;
} geometry_digest;

static void put_bytes(geometry_digest* d, const void* p, size_t n)
{
	d->value = draw_test_digest(d->value, dd_view_u8_make((const uint8_t*)p, n));
}

static void put_u8(geometry_digest* d, bool v)
{
	const uint8_t b = (uint8_t)(v ? 1u : 0u);
	put_bytes(d, &b, 1);
}

static void put_u32(geometry_digest* d, size_t v)
{
	uint8_t b[4];
	const uint32_t w = (uint32_t)v;
	b[0] = (uint8_t)(w & 0xffu);
	b[1] = (uint8_t)(w >> 8 & 0xffu);
	b[2] = (uint8_t)(w >> 16 & 0xffu);
	b[3] = (uint8_t)(w >> 24 & 0xffu);
	put_bytes(d, b, 4);
}

static void put_i32(geometry_digest* d, int32_t v)
{
	put_u32(d, (size_t)(uint32_t)v);
}

static void put_f64(geometry_digest* d, double v)
{
	put_bytes(d, &v, sizeof v);
}

static void put_f32(geometry_digest* d, float v)
{
	put_bytes(d, &v, sizeof v);
}

/* One outline's geometry, in the order the goldens hold it: the clean outline, its cut, its corners, and for each style
   the border's pieces, the bounds and the mesh. */
static bool outline_geometry(dd_test* t, const ld_pointf* outline, size_t n, const draw_polygon_style* styles,
                             uint64_t* out)
{
	enum
	{
		MAX_POINTS = 16
	};
	draw_polygon_point points[MAX_POINTS];
	draw_polygon_point clean[MAX_POINTS];
	draw_polygon_corner corners[MAX_POINTS];
	draw_polygon_point pieces[8 * MAX_POINTS];
	uint32_t cut[3 * MAX_POINTS];
	static draw_polygon_vertex vertices[33 * MAX_POINTS];
	static uint32_t indices[51 * MAX_POINTS];
	geometry_digest d;
	dd_arena scratch;
	size_t clean_count = 0;
	size_t triangle_count = 0;
	bool clean_ok;
	bool tri_ok = false;
	bool ok = true;
	d.value = draw_test_digest_start();
	if (!DD_EXPECT(t, n <= MAX_POINTS))
	{
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		points[i].x = (double)outline[i].x;
		points[i].y = (double)outline[i].y;
	}
	clean_ok = draw_polygon_clean(points, n, clean, &clean_count);
	put_u8(&d, clean_ok);
	put_u32(&d, clean_count);
	for (size_t i = 0; i < clean_count; ++i)
	{
		put_f64(&d, clean[i].x);
		put_f64(&d, clean[i].y);
	}
	if (clean_count < 3)
	{
		*out = d.value;
		return true;
	}
	dd_arena_init_growable(&scratch, t->alloc, 0);
	ok = DD_EXPECT_OK(t, draw_polygon_triangulate(&scratch, clean, clean_count, cut, &triangle_count, &tri_ok)) && ok;
	put_u8(&d, tri_ok);
	put_u32(&d, 3 * triangle_count);
	for (size_t i = 0; i < 3 * triangle_count; ++i)
	{
		put_u32(&d, cut[i]);
	}
	draw_polygon_corners(clean, clean_count, corners);
	for (size_t i = 0; i < clean_count; ++i)
	{
		put_f64(&d, corners[i].point.x);
		put_f64(&d, corners[i].miter.y);
		put_f64(&d, corners[i].miter.x);
		put_i32(&d, corners[i].bevel_side);
	}
	for (size_t s = 0; s < POLYGON_STYLES; ++s)
	{
		const draw_polygon_style* style = &styles[s];
		const bool has_border = style->border.a > 0.0f && (double)style->border_width > 0.0;
		size_t piece_count = 0;
		draw_polygon_mesh mesh;
		ld_rect bounds;
		put_u8(&d, has_border);
		if (has_border)
		{
			ok = DD_EXPECT_OK(t, draw_polygon_border_pieces(&scratch, corners, clean_count, (double)style->border_width,
			                                                pieces, &piece_count)) &&
			     ok;
		}
		put_u32(&d, piece_count);
		for (size_t i = 0; i < piece_count; ++i)
		{
			put_f64(&d, pieces[i].x);
			put_f64(&d, pieces[i].y);
		}
		bounds = draw_polygon_bounds(clean, clean_count, style);
		put_i32(&d, bounds.left);
		put_i32(&d, bounds.top);
		put_i32(&d, bounds.right);
		put_i32(&d, bounds.bottom);
		memset(&mesh, 0, sizeof mesh);
		mesh.vertices = vertices;
		mesh.vertex_cap = 33 * n;
		mesh.indices = indices;
		mesh.index_cap = 51 * n;
		ok = DD_EXPECT_OK(t, draw_polygon_build_mesh(&scratch, points, n, style, &mesh)) && ok;
		put_u32(&d, mesh.vertex_count);
		put_u32(&d, mesh.index_count);
		put_u32(&d, mesh.border_vertex);
		put_u32(&d, mesh.border_index);
		for (size_t i = 0; i < mesh.vertex_count; ++i)
		{
			put_f64(&d, vertices[i].position.x);
			put_f64(&d, vertices[i].position.y);
			put_f32(&d, vertices[i].coverage);
		}
		for (size_t i = 0; i < mesh.index_count; ++i)
		{
			put_u32(&d, indices[i]);
		}
	}
	dd_arena_free(&scratch);
	*out = d.value;
	return ok;
}

static void polygon_geometry(dd_test* t)
{
	const draw_pointf_view outlines[4] = {outline_view(square_outline, 4), outline_view(l_outline, 6),
	                                      outline_view(star_outline, 10), outline_view(bowtie_outline, 4)};
	draw_polygon_style styles[POLYGON_STYLES];
	polygon_styles(styles);
	for (size_t o = 0; o < 4; ++o)
	{
		uint64_t digest = 0;
		char name[48];
		if (!outline_geometry(t, outlines[o].p, outlines[o].len, styles, &digest))
		{
			continue;
		}
		(void)snprintf(name, sizeof name, "geometry.outline%d", (int)o);
		draw_test_expect_golden_digest(t, "canvas.digest", name, digest);
	}
}

/* ---- By hand ------------------------------------------------------------------------------------------------ */

/* A clipped painter draws inside its clip what the whole canvas does, and nothing outside it. */
static void clipped_matches_whole(dd_test* t, const char* name, bool opaque, ld_rect clip, canvas_op* ops, size_t count)
{
	draw_test_picture whole;
	draw_test_picture clipped;
	draw_test_picture base;
	uint64_t inside_bad = 0;
	uint64_t outside_bad = 0;
	uint64_t inside_changed = 0;
	char words[200];
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 62, &whole))
	{
		return;
	}
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 62, &clipped) ||
	    !pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 62, &base))
	{
		draw_test_picture_free(&clipped);
		draw_test_picture_free(&whole);
		return;
	}
	run_draw(t, &whole, opaque, rect(0, 0, CANVAS_W, CANVAS_H), ops, count);
	run_draw(t, &clipped, opaque, clip, ops, count);
	for (int32_t y = 0; y < CANVAS_H; ++y)
	{
		for (int32_t x = 0; x < CANVAS_W; ++x)
		{
			const bool inside = x >= clip.left && x < clip.right && y >= clip.top && y < clip.bottom;
			const uint32_t w = draw_test_pixel(draw_test_picture_view(&whole), x, y);
			const uint32_t c = draw_test_pixel(draw_test_picture_view(&clipped), x, y);
			const uint32_t b = draw_test_pixel(draw_test_picture_view(&base), x, y);
			if (inside)
			{
				inside_changed += w != b ? 1u : 0u;
				inside_bad += w != c ? 1u : 0u;
			}
			else
			{
				outside_bad += c != b ? 1u : 0u;
			}
		}
	}
	(void)snprintf(words, sizeof words, "%s: %" PRIu64 " pixels inside the clip differ, %" PRIu64 " outside it changed",
	               name, inside_bad, outside_bad);
	dd_test_expect(t, inside_bad == 0 && outside_bad == 0, words, __FILE__, __LINE__);
	(void)snprintf(words, sizeof words, "%s drew nothing inside the clip", name);
	dd_test_expect(t, inside_changed > 0, words, __FILE__, __LINE__);
	draw_test_picture_free(&base);
	draw_test_picture_free(&clipped);
	draw_test_picture_free(&whole);
}

static void clipped_painters(dd_test* t)
{
	static const ld_rect clips[2] = {{9, 7, 37, 31}, {3, 3, 30, 20}};
	static const uint8_t row[12] = {0, 40, 90, 150, 255, 255, 150, 90, 40, 0, 255, 128};
	static uint8_t glyph_page[12 * 10];
	static draw_transform graded;
	const draw_polygon_style style = polygon_style_of(draw_paint_radial(point(30.0f, 20.0f), 25.0f,
	                                                                    colour(1.0f, 1.0f, 0.0f, 1.0f),
	                                                                    colour(0.0f, 0.5f, 0.0f, 0.0f)),
	                                                  colour(0.1f, 0.1f, 0.1f, 1.0f), 2.5f, false);
	const draw_quad skewed = quad_of(point(-6, 8), point(60, -4), point(70, 44), point(2, 50));
	draw_test_picture source;
	dd_image_view view;
	dd_image_view page;
	make_transform(true, true, &graded);
	for (size_t i = 0; i < sizeof glyph_page; ++i)
	{
		glyph_page[i] = row[i % 12];
	}
	page = grey_view(glyph_page, 12, 10);
	if (!pattern_picture(t, 13, 9, DD_PIXEL_BGRA8, 61, &source))
	{
		return;
	}
	view = draw_test_picture_view(&source);
	for (int o = 0; o < 2; ++o)
	{
		for (size_t k = 0; k < 2; ++k)
		{
			const bool opaque = o != 0;
			canvas_op ops[2];
			ops[0] = op_make(OP_GRADIENT);
			ops[0].r = rect(3, 2, 60, 44);
			ops[0].c = colour(1.0f, 0.2f, 0.2f, 1.0f);
			ops[0].c2 = colour(0.1f, 0.2f, 1.0f, 0.5f);
			clipped_matches_whole(t, "bar gradient", opaque, clips[k], ops, 1);
			ops[0] = op_make(OP_ROUNDED);
			ops[0].r = rect(3, 2, 60, 44);
			ops[0].n = 9;
			ops[0].c = colour(0.3f, 0.8f, 0.2f, 0.7f);
			clipped_matches_whole(t, "rounded rect", opaque, clips[k], ops, 1);
			ops[0] = op_make(OP_STROKE_ROUNDED);
			/* Inset from the others' rectangle, so the first clip cuts the arc of its corner, as the second cuts its
			   sides: the stroke lies inside its bounds, and from (3, 2) it would miss the first clip whole. */
			ops[0].r = rect(5, 4, 60, 44);
			ops[0].n = 9;
			ops[0].f = 2.5f;
			ops[0].c = colour(0.3f, 0.8f, 0.2f, 0.7f);
			clipped_matches_whole(t, "rounded stroke", opaque, clips[k], ops, 1);
			ops[0] = op_make(OP_BORDER);
			ops[0].r = rect(10, 10, 50, 40);
			ops[0].r2 = rect(6, 6, 54, 44);
			ops[0].c = colour(1.0f, 1.0f, 1.0f, 1.0f);
			ops[0].c2 = colour(0.0f, 0.0f, 0.0f, 1.0f);
			clipped_matches_whole(t, "ring border", opaque, clips[k], ops, 1);
			ops[0] = op_make(OP_SHADOW);
			ops[0].r = rect(10, 8, 40, 30);
			ops[0].n = 6;
			ops[0].f = 0.5f;
			clipped_matches_whole(t, "shadow", opaque, clips[k], ops, 1);
			ops[0] = op_make(OP_STROKE_ELLIPSE);
			ops[0].r = rect(2, 3, 50, 40);
			ops[0].f = 2.5f;
			ops[0].c = colour(0.9f, 0.5f, 0.1f, 0.8f);
			ops[1] = op_make(OP_FILL_ELLIPSE);
			ops[1].r = rect(30, 2, 40, 20);
			ops[1].c = colour(0.1f, 0.5f, 0.9f, 1.0f);
			clipped_matches_whole(t, "stroke ellipse", opaque, clips[k], ops, 2);
			ops[0] = op_make(OP_LINE);
			ops[0].a = point(1.5f, 2.5f);
			ops[0].b = point(60.5f, 44.25f);
			ops[0].f = 3.0f;
			ops[0].c = colour(0.5f, 0.5f, 0.0f, 1.0f);
			clipped_matches_whole(t, "line", opaque, clips[k], ops, 1);
			ops[0] = op_make(OP_POLYGON);
			ops[0].points = outline_view(star_outline, 10);
			ops[0].style = &style;
			clipped_matches_whole(t, "polygon", opaque, clips[k], ops, 1);
			ops[0] = op_make(OP_IMAGE);
			ops[0].view = &view;
			ops[0].r = whole_picture();
			ops[0].r2 = rect(4, 3, 40, 30);
			ops[0].f = 1.0f;
			ops[0].sampler = DRAW_SAMPLER_BICUBIC;
			clipped_matches_whole(t, "image", opaque, clips[k], ops, 1);
			ops[0] = op_make(OP_IMAGE_QUAD);
			ops[0].view = &view;
			ops[0].r = whole_picture();
			ops[0].quad = &skewed;
			ops[0].f = 1.0f;
			ops[0].sampler = DRAW_SAMPLER_BILINEAR;
			ops[0].transform = &graded;
			clipped_matches_whole(t, "graded quad", opaque, clips[k], ops, 1);
			ops[0] = op_make(OP_GLYPH_COVERAGE);
			ops[0].view = &page;
			ops[0].r = rect(0, 0, 12, 10);
			ops[0].r2 = rect(8, 6, 20, 16);
			ops[0].c = colour(0.9f, 0.1f, 0.1f, 1.0f);
			clipped_matches_whole(t, "glyph coverage", opaque, clips[k], ops, 1);
		}
	}
	draw_test_picture_free(&source);
}

/* A rounded stroke of an opaque colour: its ring of the width inside the rect takes the colour along the straight
   edges, and nothing inside the ring or outside the rect changes. */
static void rounded_stroke_paints_its_ring(dd_test* t)
{
	draw_test_picture drawn;
	draw_test_picture base;
	canvas_op op = op_make(OP_STROKE_ROUNDED);
	const uint32_t ink = 0xff336699u;
	bool outside_kept = true;
	bool inside_kept = true;
	bool edges_inked = true;
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 71, &drawn))
	{
		return;
	}
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 71, &base))
	{
		draw_test_picture_free(&drawn);
		return;
	}
	op.r = rect(8, 6, 40, 30);
	op.n = 6;
	op.f = 2.0f;
	op.c = colour(0.2f, 0.4f, 0.6f, 1.0f);
	run_draw(t, &drawn, false, rect(0, 0, CANVAS_W, CANVAS_H), &op, 1);
	for (int32_t y = 0; y < CANVAS_H; ++y)
	{
		for (int32_t x = 0; x < CANVAS_W; ++x)
		{
			const uint32_t d = draw_test_pixel(draw_test_picture_view(&drawn), x, y);
			const uint32_t b = draw_test_pixel(draw_test_picture_view(&base), x, y);
			const bool in_rect = x >= 8 && x < 40 && y >= 6 && y < 30;
			const bool in_hole = x >= 10 && x < 38 && y >= 8 + 4 && y < 28 - 4;
			const bool straight = (x >= 8 + 6 && x < 40 - 6) || (y >= 6 + 6 && y < 30 - 6);
			const bool on_edge = in_rect && !(x >= 10 && x < 38 && y >= 8 && y < 28);
			outside_kept = outside_kept && (in_rect || d == b);
			inside_kept = inside_kept && (!in_hole || d == b);
			edges_inked = edges_inked && (!(on_edge && straight) || d == ink);
		}
	}
	DD_EXPECT(t, outside_kept);
	DD_EXPECT(t, inside_kept);
	DD_EXPECT(t, edges_inked);

	/* No width and no alpha draw nothing. */
	op.f = 0.0f;
	run_draw(t, &base, false, rect(0, 0, CANVAS_W, CANVAS_H), &op, 1);
	op.f = 2.0f;
	op.c.a = 0.0f;
	run_draw(t, &base, true, rect(0, 0, CANVAS_W, CANVAS_H), &op, 1);
	draw_test_picture_free(&drawn);
	if (pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 71, &drawn))
	{
		DD_EXPECT(t, draw_test_same_pixels(draw_test_picture_view(&drawn), draw_test_picture_view(&base)));
		draw_test_picture_free(&drawn);
	}
	draw_test_picture_free(&base);
}

/* A stroke as wide as half the rect leaves no inside: every pixel the rounded fill covers whole, it covers whole
   too. */
static void rounded_stroke_past_half_is_the_fill(dd_test* t)
{
	draw_test_picture stroke;
	draw_test_picture fill;
	canvas_op ops[1];
	bool same_whole = true;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, CANVAS_W, CANVAS_H, &stroke))
	{
		return;
	}
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, CANVAS_W, CANVAS_H, &fill))
	{
		draw_test_picture_free(&stroke);
		return;
	}
	ops[0] = op_make(OP_STROKE_ROUNDED);
	ops[0].r = rect(4, 4, 44, 24);
	ops[0].n = 5;
	ops[0].f = 30.0f;
	ops[0].c = colour(1.0f, 1.0f, 1.0f, 1.0f);
	run_draw(t, &stroke, false, rect(0, 0, CANVAS_W, CANVAS_H), ops, 1);
	ops[0] = op_make(OP_ROUNDED);
	ops[0].r = rect(4, 4, 44, 24);
	ops[0].n = 5;
	ops[0].c = colour(1.0f, 1.0f, 1.0f, 1.0f);
	run_draw(t, &fill, false, rect(0, 0, CANVAS_W, CANVAS_H), ops, 1);
	for (int32_t y = 0; y < CANVAS_H; ++y)
	{
		for (int32_t x = 0; x < CANVAS_W; ++x)
		{
			const uint32_t f = draw_test_pixel(draw_test_picture_view(&fill), x, y);
			const uint32_t s = draw_test_pixel(draw_test_picture_view(&stroke), x, y);
			same_whole = same_whole && (f != 0xffffffffu || s == 0xffffffffu) && (f != 0u || s == 0u);
		}
	}
	DD_EXPECT(t, same_whole);
	draw_test_picture_free(&fill);
	draw_test_picture_free(&stroke);
}

/* The radius of an image is accepted and not applied: the picture is the one drawn with none. */
static void image_radius_is_not_applied(dd_test* t)
{
	draw_test_picture source;
	draw_test_picture rounded;
	draw_test_picture square;
	dd_image_view view;
	canvas_op op = op_make(OP_IMAGE);
	if (!pattern_picture(t, 13, 9, DD_PIXEL_BGRA8, 31, &source))
	{
		return;
	}
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 34, &rounded) ||
	    !pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 34, &square))
	{
		draw_test_picture_free(&rounded);
		draw_test_picture_free(&source);
		return;
	}
	view = draw_test_picture_view(&source);
	op.view = &view;
	op.r = whole_picture();
	op.r2 = rect(4, 4, 30, 24);
	op.f = 1.0f;
	op.sampler = DRAW_SAMPLER_BILINEAR;
	op.n = 7;
	run_draw(t, &rounded, false, rect(0, 0, CANVAS_W, CANVAS_H), &op, 1);
	op.n = 0;
	run_draw(t, &square, false, rect(0, 0, CANVAS_W, CANVAS_H), &op, 1);
	DD_EXPECT(t, draw_test_same_pixels(draw_test_picture_view(&rounded), draw_test_picture_view(&square)));
	draw_test_picture_free(&square);
	draw_test_picture_free(&rounded);
	draw_test_picture_free(&source);
}

/* Planar pictures are not read: the call says so, and the canvas keeps its pattern. */
static void planar_pictures_are_refused(dd_test* t)
{
	static uint8_t luma[64];
	static uint8_t chroma[32];
	dd_image_view planar;
	draw_test_picture canvas;
	draw_test_picture base;
	canvas_op op = op_make(OP_IMAGE);
	memset(luma, 128, sizeof luma);
	memset(chroma, 128, sizeof chroma);
	memset(&planar, 0, sizeof planar);
	planar.pixels = luma;
	planar.stride = 8;
	planar.width = 8;
	planar.height = 8;
	planar.format = DD_PIXEL_NV12;
	planar.chroma = chroma;
	planar.chroma_stride = 8;
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 35, &canvas))
	{
		return;
	}
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 35, &base))
	{
		draw_test_picture_free(&canvas);
		return;
	}
	op.view = &planar;
	op.r = whole_picture();
	op.r2 = rect(4, 4, 20, 20);
	op.f = 1.0f;
	op.sampler = DRAW_SAMPLER_BILINEAR;
	run_draw(t, &canvas, false, rect(0, 0, CANVAS_W, CANVAS_H), &op, 1);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, op.status);
	DD_EXPECT(t, draw_test_same_pixels(draw_test_picture_view(&canvas), draw_test_picture_view(&base)));
	draw_test_picture_free(&base);
	draw_test_picture_free(&canvas);
}

/* An opaque fill replaces each pixel inside its rect with the colour, and leaves the rest. */
static void opaque_fill_replaces_its_rect(dd_test* t)
{
	draw_test_picture drawn;
	draw_test_picture base;
	canvas_op op = op_make(OP_FILL_RECT);
	bool placed = true;
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 72, &drawn))
	{
		return;
	}
	if (!pattern_picture(t, CANVAS_W, CANVAS_H, DD_PIXEL_BGRA8, 72, &base))
	{
		draw_test_picture_free(&drawn);
		return;
	}
	op.r = rect(-5, 10, 20, 70);
	op.c = colour(0.2f, 0.4f, 0.6f, 1.0f);
	run_draw(t, &drawn, false, rect(0, 0, CANVAS_W, CANVAS_H), &op, 1);
	for (int32_t y = 0; y < CANVAS_H; ++y)
	{
		for (int32_t x = 0; x < CANVAS_W; ++x)
		{
			const bool inside = x < 20 && y >= 10;
			const uint32_t want = inside ? 0xff336699u : draw_test_pixel(draw_test_picture_view(&base), x, y);
			placed = placed && draw_test_pixel(draw_test_picture_view(&drawn), x, y) == want;
		}
	}
	DD_EXPECT(t, placed);
	draw_test_picture_free(&base);
	draw_test_picture_free(&drawn);
}

static const dd_test_case canvas_cases[] = {
	{"clipped_painters", clipped_painters},
	{"rounded_stroke_paints_its_ring", rounded_stroke_paints_its_ring},
	{"rounded_stroke_past_half_is_the_fill", rounded_stroke_past_half_is_the_fill},
	{"image_radius_is_not_applied", image_radius_is_not_applied},
	{"planar_pictures_are_refused", planar_pictures_are_refused},
	{"opaque_fill_replaces_its_rect", opaque_fill_replaces_its_rect},
};

const dd_test_suite draw_canvas_suite = {"draw.canvas", canvas_cases, sizeof canvas_cases / sizeof canvas_cases[0]};

static const dd_test_case canvas_golden_cases[] = {
	{"fills_and_clears", fills_and_clears},
	{"rounded_rects", rounded_rects},
	{"gradients_and_borders", gradients_and_borders},
	{"shadows", shadows},
	{"ellipses", ellipses},
	{"lines_and_polylines", lines_and_polylines},
	{"thick_polylines", thick_polylines},
	{"triangles", triangles},
	{"polygons", polygons},
	{"degenerate_polygons", degenerate_polygons},
	{"glyphs", glyphs},
	{"images", images},
	{"wide_pictures", wide_pictures},
	{"quads", quads},
	{"polygon_geometry", polygon_geometry},
};

const dd_test_suite draw_canvas_golden_suite = {"golden.draw.canvas", canvas_golden_cases,
                                                sizeof canvas_golden_cases / sizeof canvas_golden_cases[0]};

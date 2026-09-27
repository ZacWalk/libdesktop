// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the suites of the rasteriser. Scenes recorded into a list are held to the pictures an earlier
// implementation's surface context drew of the same calls, in the golden suite; in the plain one, a frame is the same
// pixels on any dispatch, band height and kernels, damage repaints its rect alone, text and images draw as their
// primitives do, layers composite as groups, a bad frame is refused, and the scratch and the workers' arenas are given
// back, allocating nothing in a steady frame.

#include "draw_tests.h"

#include "canvas.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
	GOLDEN_W = 160,
	GOLDEN_H = 120,
	MAX_WORKERS = 8
};

/* ---- Recordings, canvases and frames ---------------------------------------------------------------------------- */

/* A draw list recorded into an arena of the test's own. */
typedef struct recording
{
	dd_arena arena;
	draw_list list;
	draw_recorder rec;
} recording;

static void recording_begin(dd_test* t, recording* r)
{
	memset(r, 0, sizeof *r);
	dd_arena_init_growable(&r->arena, t->alloc, 0);
	r->rec = draw_list_begin(&r->list, &r->arena);
}

static void recording_end(dd_test* t, recording* r)
{
	DD_EXPECT_OK(t, draw_list_end(&r->rec));
}

static void recording_free(recording* r)
{
	dd_arena_free(&r->arena);
}

static draw_textures* make_textures(dd_test* t)
{
	draw_textures_config config;
	draw_textures* textures = NULL;
	config.slots = 16;
	config.alloc = t->alloc;
	(void)DD_EXPECT_OK(t, draw_textures_create(&config, t->alloc, &textures));
	return textures;
}

/* A BGRA8 canvas, zeroed as a blank surface is. */
static bool canvas_make(dd_test* t, int32_t w, int32_t h, draw_test_picture* out)
{
	return draw_test_picture_make(t, DD_PIXEL_BGRA8, w, h, out);
}

/* A canvas filled with bytes no draw writes, so a pixel left alone shows. */
static bool sentinel_make(dd_test* t, int32_t w, int32_t h, draw_test_picture* out)
{
	if (!canvas_make(t, w, h, out))
	{
		return false;
	}
	for (size_t i = 0; i < out->memory.len; ++i)
	{
		out->memory.p[i] = (uint8_t)(0xa5u ^ (uint32_t)(i * 31u));
	}
	return true;
}

static dd_image_view view_of(const draw_test_picture* p)
{
	return draw_test_picture_view(p);
}

static ld_rect whole_rect(const draw_test_picture* p)
{
	return draw_test_rect(0, 0, p->slice.width, p->slice.height);
}

static size_t painted_bytes(const draw_test_picture* p)
{
	size_t n = 0;
	for (int32_t y = 0; y < p->slice.height; ++y)
	{
		for (int32_t x = 0; x < p->slice.width * 4; ++x)
		{
			n += p->slice.pixels[(ptrdiff_t)y * p->slice.stride + x] != 0 ? 1u : 0u;
		}
	}
	return n;
}

/* How a frame is replayed: its dispatch's width and order, with no dispatch at all for a width of zero, the bands'
   rows, the kernels and the threshold for spreading. */
typedef struct replay_how
{
	uint32_t width;
	draw_test_order order;
	uint32_t band_rows;
	draw_kernels_level kernels;
	uint32_t cpu;
	uint64_t shared_pixels;
	uint32_t worker_arenas; /* how many arenas the frame is given: the width, when zero */
} replay_how;

static replay_how how_plain(void)
{
	replay_how h;
	memset(&h, 0, sizeof h);
	h.kernels = DRAW_KERNELS_BEST;
	h.cpu = draw_test_cpu();
	return h;
}

/* What a replay did: its stats and its dispatch's counts. */
typedef struct replay_result
{
	draw_stats stats;
	draw_test_dispatch dispatch;
	dd_status status;
} replay_result;

static replay_result replay_with(dd_test* t, draw_test_picture* canvas, const draw_list* list,
                                 const draw_textures* textures, draw_atlas* atlas, ld_rect damage, replay_how how)
{
	replay_result result;
	dd_arena scratch;
	dd_arena workers[MAX_WORKERS];
	draw_frame frame;
	uint32_t arenas = how.worker_arenas != 0 ? how.worker_arenas : how.width;
	memset(&result, 0, sizeof result);
	memset(&frame, 0, sizeof frame);
	if (arenas > MAX_WORKERS)
	{
		arenas = MAX_WORKERS;
	}
	dd_arena_init_growable(&scratch, t->alloc, 0);
	for (uint32_t w = 0; w < arenas; ++w)
	{
		dd_arena_init_growable(&workers[w], t->alloc, 0);
	}
	draw_test_dispatch_init(&result.dispatch, how.width, how.order);
	frame.target = canvas->slice;
	frame.damage = damage;
	frame.list = list;
	frame.textures = textures;
	frame.atlas = atlas;
	frame.dispatch = how.width != 0 ? &result.dispatch.dispatch : NULL;
	frame.workers.p = arenas != 0 ? workers : NULL;
	frame.workers.len = arenas;
	frame.cpu = how.cpu;
	frame.kernels = how.kernels;
	frame.shared_pixels = how.shared_pixels;
	frame.band_rows = how.band_rows;
	result.status = draw_raster(&frame, &scratch, &result.stats);
	(void)DD_EXPECT_OK(t, result.status);
	for (uint32_t w = 0; w < arenas; ++w)
	{
		dd_arena_free(&workers[w]);
	}
	dd_arena_free(&scratch);
	return result;
}

static draw_stats replay_whole(dd_test* t, draw_test_picture* canvas, const draw_list* list,
                               const draw_textures* textures, draw_atlas* atlas)
{
	return replay_with(t, canvas, list, textures, atlas, whole_rect(canvas), how_plain()).stats;
}

static void expect_canvas_equal(dd_test* t, const char* name, const draw_test_picture* expected,
                                const draw_test_picture* actual)
{
	draw_test_expect_same_pixels(t, view_of(expected), view_of(actual), name);
}

/* Every pixel inside region matches inside, and every pixel outside it matches outside. */
static void expect_region(dd_test* t, const char* name, const draw_test_picture* inside,
                          const draw_test_picture* outside, const draw_test_picture* actual, ld_rect region)
{
	char words[300];
	for (int32_t y = 0; y < actual->slice.height; ++y)
	{
		for (int32_t x = 0; x < actual->slice.width; ++x)
		{
			const bool in = x >= region.left && x < region.right && y >= region.top && y < region.bottom;
			const draw_test_picture* want = in ? inside : outside;
			if (draw_test_pixel(view_of(want), x, y) != draw_test_pixel(view_of(actual), x, y))
			{
				(void)snprintf(words, sizeof words, "%s: the pixel at x %d y %d, %s the damage, differs", name, (int)x,
				               (int)y, in ? "inside" : "outside");
				dd_test_expect(t, false, words, __FILE__, __LINE__);
				return;
			}
		}
	}
	dd_test_expect(t, true, name, __FILE__, __LINE__);
}

/* The blue, green and red bytes at (x, y) held to want, each within tolerance: the kernels round a level either way. */
static void expect_pixel(dd_test* t, const char* name, const draw_test_picture* c, int32_t x, int32_t y, int b, int g,
                         int r, int tolerance)
{
	char words[300];
	const uint32_t p = draw_test_pixel(view_of(c), x, y);
	const int gb = (int)(p & 0xffu);
	const int gg = (int)(p >> 8 & 0xffu);
	const int gr = (int)(p >> 16 & 0xffu);
	const bool same = abs(gb - b) <= tolerance && abs(gg - g) <= tolerance && abs(gr - r) <= tolerance;
	(void)snprintf(words, sizeof words, "%s: pixel %d,%d is r %d g %d b %d, want r %d g %d b %d", name, (int)x, (int)y,
	               gr, gg, gb, r, g, b);
	dd_test_expect(t, same, words, __FILE__, __LINE__);
}

/* ---- The scenes, as the deleted comparisons recorded their list side --------------------------------------------- */

static ld_rect rect(int32_t l, int32_t t, int32_t r, int32_t b)
{
	return draw_test_rect(l, t, r, b);
}

static ld_rect inflate(ld_rect r, int32_t n)
{
	return rect(r.left - n, r.top - n, r.right + n, r.bottom + n);
}

static ld_pointf pt(double x, double y)
{
	return draw_test_pointf((float)x, (float)y);
}

static draw_color rgba(float r, float g, float b, float a)
{
	return draw_test_color(r, g, b, a);
}

/* The goldens' rounding: halves away from zero, and zero for a value that is not normal. */
static int32_t core_round(float d)
{
	if (!isnormal(d))
	{
		return 0;
	}
	return (int32_t)roundf(d);
}

/* A scene's recorder and the textures its images name. */
typedef struct scene
{
	dd_test* t;
	draw_recorder* rec;
	draw_textures* textures;
} scene;

static void scene_clear(scene* s, draw_color c)
{
	draw_list_clear(s->rec, rect(0, 0, GOLDEN_W, GOLDEN_H), c);
}

/* The surface context recorded a rounded rect's highlight grown by its soft edge, at the radius it worked out, in the
   emphasized colour: the same numbers, from the same arithmetic. */
static void scene_rounded_rect(scene* s, ld_rect r, draw_color c, int32_t radius)
{
	const float edge = 0.83333f * (float)(radius + 2);
	const int32_t grow_by = core_round(edge - (float)radius);
	const int32_t corner = core_round(edge);
	draw_list_fill_rounded_rect(s->rec, inflate(r, grow_by > 0 ? grow_by : 0), corner > 0 ? corner : 0,
	                            draw_bar_emphasized(c));
}

static void scene_polyline(scene* s, const ld_pointf* points, size_t n, draw_color c, double width)
{
	draw_pointf_view v;
	v.p = points;
	v.len = n;
	draw_list_polyline(s->rec, v, (float)width, c);
}

static void scene_polygon(scene* s, const ld_pointf* points, size_t n, const draw_polygon_style* style)
{
	draw_pointf_view v;
	v.p = points;
	v.len = n;
	draw_list_polygon(s->rec, v, style);
}

static draw_polygon_style style_make(draw_paint fill, draw_color border, double border_width, bool smooth)
{
	draw_polygon_style st;
	memset(&st, 0, sizeof st);
	st.fill = fill;
	st.border = border;
	st.border_width = (float)border_width;
	st.crisp = !smooth;
	return st;
}

static void background(scene* s)
{
	scene_clear(s, rgba(0.10f, 0.12f, 0.16f, 1.0f));
}

static void scene_fills(scene* s)
{
	draw_list_fill_rect(s->rec, rect(8, 8, 72, 40), rgba(0.9f, 0.2f, 0.2f, 1.0f));
	draw_list_fill_rect(s->rec, rect(40, 24, 120, 60), rgba(0.2f, 0.9f, 0.3f, 0.5f));
	draw_list_fill_rect(s->rec, rect(100, 80, 150, 110), rgba(0.0f, 0.0f, 1.0f, 0.25f));
	draw_list_fill_rect(s->rec, rect(-10, 100, 20, 130), rgba(1.0f, 1.0f, 1.0f, 0.75f));
	draw_list_fill_rect(s->rec, rect(60, 90, 60, 100), rgba(1.0f, 0.0f, 0.0f, 1.0f));
	draw_list_fill_rect(s->rec, rect(120, 8, 150, 30), rgba(0.5f, 0.5f, 0.5f, 0.0f));
	draw_list_fill_rect(s->rec, rect(44, 44, 52, 52), rgba(0.3f, 0.6f, 0.9f, 0.9f));
}

static void scene_rounded(scene* s)
{
	scene_rounded_rect(s, rect(10, 60, 70, 100), rgba(0.3f, 0.7f, 0.4f, 0.8f), 12);
	scene_rounded_rect(s, rect(80, 60, 150, 100), rgba(0.9f, 0.5f, 0.1f, 1.0f), 0);
	scene_rounded_rect(s, rect(10, 105, 40, 115), rgba(0.2f, 0.2f, 0.9f, 1.0f), 30);
	scene_rounded_rect(s, rect(50, 105, 120, 118), rgba(0.5f, 0.5f, 1.0f, 0.6f), 6);
	scene_rounded_rect(s, rect(100, 20, 140, 50), rgba(1.0f, 1.0f, 0.0f, 0.5f), 40);
}

static void scene_borders(scene* s)
{
	draw_list_fill_border(s->rec, rect(30, 20, 60, 35), rect(26, 16, 64, 39), rgba(0.95f, 0.35f, 0.15f, 0.9f),
	                      rgba(0.05f, 0.55f, 0.85f, 0.4f));
	draw_list_fill_border(s->rec, inflate(rect(100, 10, 150, 40), -3), rect(100, 10, 150, 40),
	                      rgba(1.0f, 1.0f, 0.0f, 1.0f), rgba(1.0f, 1.0f, 0.0f, 1.0f));
	draw_list_fill_border(s->rec, rect(10, 60, 60, 80), rect(8, 58, 62, 82), rgba(0.0f, 1.0f, 0.0f, 1.0f),
	                      rgba(0.0f, 0.0f, 0.0f, 0.0f));
	draw_list_fill_border(s->rec, rect(100, 60, 130, 100), rect(96, 56, 134, 104), rgba(0.9f, 0.2f, 0.8f, 1.0f),
	                      rgba(0.2f, 0.8f, 0.9f, 0.5f));
}

static void scene_lines(scene* s)
{
	draw_list_line(s->rec, pt(4.5, 4.5), pt(100.25, 30.75), 1.0f, rgba(1.0f, 1.0f, 1.0f, 1.0f));
	draw_list_line(s->rec, pt(10.25, 60.5), pt(14.75, 110.5), 1.5f, rgba(1.0f, 0.5f, 0.0f, 1.0f));
	draw_list_line(s->rec, pt(120.5, 60.25), pt(150.75, 62.0), 2.25f, rgba(0.0f, 1.0f, 1.0f, 0.8f));
	draw_list_line(s->rec, pt(20.0, 80.0), pt(60.0, 100.0), 3.0f, rgba(1.0f, 0.0f, 1.0f, 1.0f));
	draw_list_line(s->rec, pt(100.0, 100.0), pt(100.5, 100.5), 2.0f, rgba(1.0f, 1.0f, 1.0f, 1.0f));
	draw_list_line(s->rec, pt(70.0, 20.0), pt(90.0, 40.0), 0.5f, rgba(1.0f, 1.0f, 0.0f, 0.5f));
	draw_list_line(s->rec, pt(0.0, 0.5), pt(160.0, 0.75), 1.0f, rgba(0.6f, 0.6f, 0.6f, 1.0f));
}

static void scene_polylines(scene* s)
{
	const ld_pointf first[4] = {pt(5.0, 115.0), pt(30.0, 95.0), pt(55.0, 118.0), pt(80.0, 96.0)};
	const ld_pointf second[2] = {pt(100.5, 5.5), pt(140.25, 50.75)};
	const ld_pointf third[1] = {pt(20.0, 40.0)};
	const ld_pointf fourth[4] = {pt(110.0, 60.0), pt(130.0, 60.0), pt(110.0, 80.0), pt(130.0, 80.0)};
	scene_polyline(s, first, 4, rgba(0.9f, 0.9f, 0.2f, 1.0f), 2.0);
	scene_polyline(s, second, 2, rgba(0.2f, 0.8f, 0.9f, 0.9f), 1.25);
	scene_polyline(s, third, 1, rgba(1.0f, 1.0f, 1.0f, 1.0f), 2.0);
	scene_polyline(s, fourth, 4, rgba(1.0f, 0.4f, 0.4f, 1.0f), 4.0);
}

static void scene_ellipses(scene* s)
{
	draw_list_fill_ellipse(s->rec, rect(10, 10, 60, 50), rgba(0.2f, 0.6f, 0.9f, 0.9f));
	draw_list_ellipse(s->rec, rect(70, 10, 130, 50), 3.0f, rgba(1.0f, 0.5f, 0.0f, 1.0f));
	draw_list_ellipse(s->rec, rect(100, 60, 150, 110), 1.5f, rgba(0.7f, 0.2f, 0.9f, 1.0f));
	draw_list_fill_ellipse(s->rec, rect(80, 60, 95, 75), rgba(0.1f, 0.9f, 0.4f, 1.0f));
	draw_list_ellipse(s->rec, rect(10, 70, 40, 100), 10.0f, rgba(1.0f, 1.0f, 1.0f, 1.0f));
	draw_list_fill_ellipse(s->rec, rect(44, 70, 64, 84), rgba(0.5f, 0.2f, 0.2f, 0.7f));
}

static void scene_polygons(scene* s)
{
	const draw_color none = rgba(0.0f, 0.0f, 0.0f, 0.0f);
	const ld_pointf a[4] = {pt(10.0, 10.0), pt(60.0, 20.0), pt(40.0, 50.0), pt(12.0, 44.0)};
	const ld_pointf b[5] = {pt(70.0, 10.0), pt(110.0, 14.0), pt(96.0, 40.0), pt(72.0, 36.0), pt(80.0, 24.0)};
	const ld_pointf c[4] = {pt(100.0, 60.0), pt(150.0, 62.0), pt(130.0, 110.0), pt(102.0, 100.0)};
	const ld_pointf d[4] = {pt(10.0, 70.0), pt(60.0, 72.0), pt(62.0, 112.0), pt(8.0, 110.0)};
	const ld_pointf e[3] = {pt(70.0, 60.0), pt(95.0, 100.0), pt(50.0, 100.0)};
	const draw_polygon_style bordered = style_make(draw_paint_solid(rgba(0.3f, 0.3f, 0.8f, 1.0f)),
	                                               rgba(1.0f, 1.0f, 1.0f, 1.0f), 2.0, true);
	const draw_polygon_style crisp = style_make(draw_paint_solid(rgba(0.8f, 0.3f, 0.3f, 0.9f)), none, 0.0, false);
	const draw_polygon_style linear = style_make(draw_paint_linear(pt(100.0, 60.0), rgba(1.0f, 0.0f, 0.0f, 1.0f),
	                                                               pt(150.0, 60.0), rgba(0.0f, 0.0f, 1.0f, 1.0f)),
	                                             rgba(1.0f, 1.0f, 0.0f, 1.0f), 1.5, true);
	const draw_polygon_style radial = style_make(draw_paint_radial(pt(35.0, 90.0), (float)25.0,
	                                                               rgba(1.0f, 1.0f, 1.0f, 1.0f),
	                                                               rgba(0.0f, 0.5f, 0.0f, 0.5f)),
	                                             rgba(0.0f, 0.0f, 0.0f, 1.0f), 3.0, true);
	const draw_polygon_style triangle = style_make(draw_paint_solid(rgba(0.5f, 0.5f, 0.5f, 0.5f)),
	                                               rgba(0.2f, 0.9f, 0.9f, 1.0f), 2.0, false);
	scene_polygon(s, a, 4, &bordered);
	scene_polygon(s, b, 5, &crisp);
	scene_polygon(s, c, 4, &linear);
	scene_polygon(s, d, 4, &radial);
	scene_polygon(s, e, 3, &triangle);
}

static void scene_clips(scene* s)
{
	draw_list_fill_rect(s->rec, rect(0, 0, 160, 120), rgba(0.2f, 0.2f, 0.3f, 1.0f));
	draw_list_clip_push(s->rec, rect(20, 20, 100, 90));
	draw_list_fill_rect(s->rec, rect(0, 0, 160, 120), rgba(0.9f, 0.1f, 0.1f, 1.0f));
	draw_list_clip_push(s->rec, rect(60, 40, 140, 110));
	scene_rounded_rect(s, rect(50, 30, 120, 100), rgba(0.2f, 0.9f, 0.2f, 0.8f), 10);
	draw_list_line(s->rec, pt(0.0, 0.0), pt(160.0, 120.0), 2.0f, rgba(1.0f, 1.0f, 1.0f, 1.0f));
	draw_list_clip_pop(s->rec);
	draw_list_ellipse(s->rec, rect(10, 10, 150, 110), 2.0f, rgba(1.0f, 1.0f, 0.0f, 1.0f));
	draw_list_clip_pop(s->rec);
	draw_list_fill_rect(s->rec, rect(120, 80, 160, 120), rgba(0.0f, 1.0f, 1.0f, 0.5f));
}

/* A picture with a ramp in each channel and a fading alpha, so every sample a draw takes reads something different. */
static void gradient_pixels(uint8_t* bgra, int32_t width, int32_t height)
{
	for (int32_t y = 0; y < height; ++y)
	{
		for (int32_t x = 0; x < width; ++x)
		{
			uint8_t* px = bgra + ((size_t)y * (size_t)width + (size_t)x) * 4;
			px[0] = (uint8_t)(x * 255 / (width - 1 > 1 ? width - 1 : 1));
			px[1] = (uint8_t)(y * 255 / (height - 1 > 1 ? height - 1 : 1));
			px[2] = (uint8_t)((x * 37 + y * 53) & 0xff);
			px[3] = (uint8_t)(255 - ((x + y) * 9) % 200);
		}
	}
}

static draw_texture_ref put_picture(dd_test* t, draw_textures* textures, const uint8_t* bgra, int32_t width,
                                    int32_t height)
{
	dd_image_view view;
	draw_texture_ref ref;
	memset(&view, 0, sizeof view);
	memset(&ref, 0, sizeof ref);
	view.pixels = bgra;
	view.stride = (ptrdiff_t)width * 4;
	view.width = width;
	view.height = height;
	view.format = DD_PIXEL_BGRA8;
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	(void)DD_EXPECT_OK(t, draw_textures_put(textures, view, &ref));
	return ref;
}

static draw_quad quad_make(ld_pointf a, ld_pointf b, ld_pointf c, ld_pointf d)
{
	draw_quad q;
	q.a = a;
	q.b = b;
	q.c = c;
	q.d = d;
	return q;
}

/* The grade the image golden draws through: a curve, gains and saturation, so the transform changes every colour. */
static void golden_transform(draw_transform* t)
{
	draw_transform_identity(t);
	for (int i = 0; i < DRAW_TRANSFORM_CURVE_LEN; ++i)
	{
		const float f = (float)i / 255.0f;
		t->curve[i] = f * f * (3.0f - 2.0f * f);
	}
	t->saturation = 1.25f;
	t->vibrance = 0.2f;
	t->red_gain = 1.1f;
	t->green_gain = 0.95f;
	t->blue_gain = 1.05f;
	t->has_color_changes = true;
}

static void scene_images(scene* s)
{
	static uint8_t picture[16 * 12 * 4];
	static draw_transform grade;
	const ld_rect whole = rect(0, 0, 0, 0);
	const draw_quad rotated = quad_make(pt(70.0, 60.0), pt(130.0, 64.25), pt(124.5, 110.0), pt(66.0, 104.0));
	const draw_quad graded = quad_make(pt(80.25, 10.5), pt(110.75, 20.25), pt(100.5, 50.75), pt(70.5, 40.25));
	draw_texture_ref ref;
	gradient_pixels(picture, 16, 12);
	golden_transform(&grade);
	ref = put_picture(s->t, s->textures, picture, 16, 12);
	draw_list_image(s->rec, ref, rect(4, 4, 36, 28), whole, 0, 1.0f, DRAW_SAMPLER_POINT);
	draw_list_image(s->rec, ref, rect(40, 4, 100, 40), whole, 0, 0.75f, DRAW_SAMPLER_BILINEAR);
	draw_list_image(s->rec, ref, rect(104, 4, 150, 50), whole, 0, 0.6f, DRAW_SAMPLER_BICUBIC);
	draw_list_image(s->rec, ref, rect(10, 60, 60, 110), rect(4, 2, 12, 9), 0, 1.0f, DRAW_SAMPLER_BILINEAR);
	draw_list_image_quad(s->rec, ref, &rotated, rect(0, 0, 16, 12), 0.9f, DRAW_SAMPLER_BILINEAR);
	draw_list_image_graded(s->rec, ref, &graded, rect(0, 0, 16, 12), 1.0f, DRAW_SAMPLER_BICUBIC, &grade);
}

/* Every section at once, after the background. */
static void scene_all(scene* s)
{
	scene_fills(s);
	scene_rounded(s);
	scene_borders(s);
	scene_lines(s);
	scene_polylines(s);
	scene_ellipses(s);
	scene_polygons(s);
	scene_clips(s);
	scene_images(s);
}

static void scene_visualiser(scene* s)
{
	draw_coloured_rect bars[3];
	draw_coloured_rect flat[1];
	draw_coloured_rect_view view;
	bars[0].rect = rect(20, 80, 30, 120);
	bars[0].colour = rgba(0.9f, 0.4f, 0.2f, 1.0f);
	bars[1].rect = rect(40, 96, 50, 97);
	bars[1].colour = rgba(0.2f, 0.6f, 0.9f, 0.5f);
	bars[2].rect = rect(60, 40, 70, 120);
	bars[2].colour = rgba(0.7f, 0.7f, 0.2f, 0.8f);
	flat[0].rect = rect(90, 20, 140, 60);
	flat[0].colour = rgba(0.3f, 0.8f, 0.3f, 0.7f);
	view.p = bars;
	view.len = 3;
	draw_list_bars(s->rec, view);
	view.p = flat;
	view.len = 1;
	draw_list_fill_rects(s->rec, view);
}

/* A clip group that misses most bands, and the content inside it. */
static void scene_bands(scene* s)
{
	draw_list_clip_push(s->rec, rect(10, 40, 90, 70));
	for (int32_t i = 0; i < 6; ++i)
	{
		const double step = (double)i * 4.0;
		draw_list_line(s->rec, pt(12.5, 42.5 + step), pt(88.5, 44.5 + step), 1.5f, rgba(1.0f, 0.8f, 0.2f, 1.0f));
		draw_list_fill_rect(s->rec, rect(14 + 10 * i, 44, 24 + 10 * i, 66), rgba(0.2f, 0.6f, 1.0f, 0.5f));
	}
	draw_list_clip_pop(s->rec);
	draw_list_fill_rect(s->rec, rect(0, 100, 160, 120), rgba(0.3f, 0.9f, 0.3f, 1.0f));
}

typedef enum scene_kind
{
	SCENE_FILLS = 0,
	SCENE_ROUNDED = 1,
	SCENE_BORDERS = 2,
	SCENE_LINES = 3,
	SCENE_POLYLINES = 4,
	SCENE_ELLIPSES = 5,
	SCENE_POLYGONS = 6,
	SCENE_CLIPS = 7,
	SCENE_IMAGES = 8,
	SCENE_ALL = 9,
	SCENE_VISUALISER = 10,
	SCENE_BANDS = 11
} scene_kind;

/* Records the background and a scene into r, its images into textures. */
static void record_scene(dd_test* t, recording* r, draw_textures* textures, scene_kind kind)
{
	scene s;
	s.t = t;
	s.rec = &r->rec;
	s.textures = textures;
	background(&s);
	switch (kind)
	{
	case SCENE_FILLS: scene_fills(&s); break;
	case SCENE_ROUNDED: scene_rounded(&s); break;
	case SCENE_BORDERS: scene_borders(&s); break;
	case SCENE_LINES: scene_lines(&s); break;
	case SCENE_POLYLINES: scene_polylines(&s); break;
	case SCENE_ELLIPSES: scene_ellipses(&s); break;
	case SCENE_POLYGONS: scene_polygons(&s); break;
	case SCENE_CLIPS: scene_clips(&s); break;
	case SCENE_IMAGES: scene_images(&s); break;
	case SCENE_ALL: scene_all(&s); break;
	case SCENE_VISUALISER: scene_visualiser(&s); break;
	case SCENE_BANDS: scene_bands(&s); break;
	}
	recording_end(t, r);
}

/* ---- Against an earlier implementation's surface context -------------------------------------------------------- */

/* The raster's frame of a scene, held byte for byte to the picture the surface context drew of the same calls. */
static void expect_golden(dd_test* t, const char* name, scene_kind kind)
{
	recording r;
	draw_textures* textures = make_textures(t);
	draw_test_picture canvas;
	if (textures == NULL)
	{
		return;
	}
	recording_begin(t, &r);
	record_scene(t, &r, textures, kind);
	if (canvas_make(t, GOLDEN_W, GOLDEN_H, &canvas))
	{
		(void)replay_whole(t, &canvas, &r.list, textures, NULL);
		DD_EXPECT(t, painted_bytes(&canvas) > 0);
		draw_test_expect_golden(t, "raster", name, view_of(&canvas));
		draw_test_picture_free(&canvas);
	}
	recording_free(&r);
	draw_textures_destroy(textures, t->alloc);
}

static void golden_fills(dd_test* t)
{
	expect_golden(t, "fills and clears", SCENE_FILLS);
}

static void golden_rounded(dd_test* t)
{
	expect_golden(t, "rounded rects", SCENE_ROUNDED);
}

static void golden_borders(dd_test* t)
{
	expect_golden(t, "borders, ring gradients and strokes", SCENE_BORDERS);
}

static void golden_lines(dd_test* t)
{
	expect_golden(t, "lines of several widths, steep and sub-pixel", SCENE_LINES);
}

static void golden_polylines(dd_test* t)
{
	expect_golden(t, "polylines", SCENE_POLYLINES);
}

static void golden_ellipses(dd_test* t)
{
	expect_golden(t, "ellipses, filled and stroked", SCENE_ELLIPSES);
}

static void golden_polygons(dd_test* t)
{
	expect_golden(t, "polygons, smooth and crisp, bordered and with gradients", SCENE_POLYGONS);
}

static void golden_clips(dd_test* t)
{
	expect_golden(t, "clipped groups nested two deep", SCENE_CLIPS);
}

static void golden_images(dd_test* t)
{
	expect_golden(t, "images: each sampler, a source crop, a rotated quad and a graded quad", SCENE_IMAGES);
}

static void golden_whole_scene(dd_test* t)
{
	expect_golden(t, "a whole scene", SCENE_ALL);
}

static void golden_visualiser(dd_test* t)
{
	expect_golden(t, "the visualiser's bars and rects", SCENE_VISUALISER);
}

typedef enum primitive_kind
{
	PRIMITIVE_SHADOW = 0,
	PRIMITIVE_BAR = 1,
	PRIMITIVE_TRIANGLE = 2
} primitive_kind;

/* One primitive on a blank 96 by 72 canvas, held to software_canvas's picture of it. */
static void expect_primitive(dd_test* t, const char* name, primitive_kind kind)
{
	recording r;
	draw_test_picture canvas;
	recording_begin(t, &r);
	switch (kind)
	{
	case PRIMITIVE_SHADOW: draw_list_fill_shadow(&r.rec, rect(20, 14, 70, 56), 9, 0.6f); break;
	case PRIMITIVE_BAR:
		draw_list_fill_rect_gradient(&r.rec, rect(8, 10, 88, 40), rgba(0.9f, 0.8f, 0.2f, 1.0f),
		                             rgba(0.1f, 0.2f, 0.6f, 0.7f));
		break;
	case PRIMITIVE_TRIANGLE:
		draw_list_fill_triangle(&r.rec, pt(13.5, 9.25), pt(71.75, 40.5), pt(27.25, 61.75),
		                        rgba(0.6f, 0.2f, 0.8f, 0.55f));
		break;
	}
	recording_end(t, &r);
	if (canvas_make(t, 96, 72, &canvas))
	{
		(void)replay_whole(t, &canvas, &r.list, NULL, NULL);
		DD_EXPECT(t, painted_bytes(&canvas) > 0);
		draw_test_expect_golden(t, "raster", name, view_of(&canvas));
		draw_test_picture_free(&canvas);
	}
	recording_free(&r);
}

static void primitive_shadow(dd_test* t)
{
	expect_primitive(t, "a shadow matches software_canvas", PRIMITIVE_SHADOW);
}

static void primitive_bar(dd_test* t)
{
	expect_primitive(t, "a bar's gradient matches software_canvas", PRIMITIVE_BAR);
}

static void primitive_triangle(dd_test* t)
{
	expect_primitive(t, "a triangle matches software_canvas", PRIMITIVE_TRIANGLE);
}

/* ---- Dispatch, bands and kernels -------------------------------------------------------------------------------- */

/* A whole scene, recorded once, with its reference frame replayed on this thread alone. */
typedef struct whole_scene
{
	recording r;
	draw_textures* textures;
	draw_test_picture reference;
	bool ok;
} whole_scene;

static void whole_scene_make(dd_test* t, whole_scene* w)
{
	memset(w, 0, sizeof *w);
	w->textures = make_textures(t);
	if (w->textures == NULL)
	{
		return;
	}
	recording_begin(t, &w->r);
	record_scene(t, &w->r, w->textures, SCENE_ALL);
	w->ok = canvas_make(t, GOLDEN_W, GOLDEN_H, &w->reference);
	if (w->ok)
	{
		(void)replay_whole(t, &w->reference, &w->r.list, w->textures, NULL);
	}
}

static void whole_scene_free(dd_test* t, whole_scene* w)
{
	draw_test_picture_free(&w->reference);
	recording_free(&w->r);
	draw_textures_destroy(w->textures, t->alloc);
}

/* The same pixels on dispatches 1, 2, 3 and 8 wide, each running its bands out of order, with bands of 1, 7, 64 and
   the full height; a spread frame dispatches once, a task a band, and reports the dispatch's width. */
static void same_pixels_on_any_dispatch_and_bands(dd_test* t)
{
	static const uint32_t widths[4] = {1, 2, 3, 8};
	static const uint32_t rows[5] = {0, 1, 7, 64, 120};
	whole_scene w;
	whole_scene_make(t, &w);
	if (!w.ok)
	{
		whole_scene_free(t, &w);
		return;
	}
	for (size_t i = 0; i < 4; ++i)
	{
		for (size_t j = 0; j < 5; ++j)
		{
			draw_test_picture canvas;
			replay_how how = how_plain();
			replay_result result;
			char name[96];
			bool spread;
			how.width = widths[i];
			how.order = (draw_test_order)(j % 3);
			how.band_rows = rows[j];
			/* The golden is under the default threshold, so one spreads it: this test is about the dispatch. */
			how.shared_pixels = 1;
			if (!canvas_make(t, GOLDEN_W, GOLDEN_H, &canvas))
			{
				continue;
			}
			result = replay_with(t, &canvas, &w.r.list, w.textures, NULL, whole_rect(&canvas), how);
			(void)snprintf(name, sizeof name, "%" PRIu32 " wide, bands of %" PRIu32 " rows", widths[i], rows[j]);
			expect_canvas_equal(t, name, &w.reference, &canvas);
			if (rows[j] != 0)
			{
				DD_EXPECT_EQ_U64(t, ((uint64_t)GOLDEN_H + rows[j] - 1) / rows[j], result.stats.bands);
			}
			spread = widths[i] > 1 && result.stats.bands > 1;
			DD_EXPECT_EQ_U64(t, spread ? widths[i] : 1u, result.stats.workers_used);
			DD_EXPECT_EQ_U64(t, spread ? 1u : 0u, result.dispatch.runs);
			DD_EXPECT_EQ_U64(t, spread ? result.stats.bands : 0u, result.dispatch.tasks);
			draw_test_picture_free(&canvas);
		}
	}
	whole_scene_free(t, &w);
}

/* With no dispatch, or one arena however wide the dispatch, the bands run in order on this thread. With fewer arenas
   than the dispatch is wide, but more than one, they are spread over a lane for each arena. */
static void no_dispatch_runs_in_order(dd_test* t)
{
	whole_scene w;
	draw_test_picture canvas;
	replay_how how = how_plain();
	replay_result result;
	whole_scene_make(t, &w);
	if (!w.ok || !canvas_make(t, GOLDEN_W, GOLDEN_H, &canvas))
	{
		whole_scene_free(t, &w);
		return;
	}
	how.band_rows = 7;
	how.worker_arenas = 8;
	how.shared_pixels = 1;
	result = replay_with(t, &canvas, &w.r.list, w.textures, NULL, whole_rect(&canvas), how);
	expect_canvas_equal(t, "no dispatch, bands of 7 rows", &w.reference, &canvas);
	DD_EXPECT_EQ_U64(t, 1, result.stats.workers_used);
	how.width = 8;
	how.worker_arenas = 1;
	result = replay_with(t, &canvas, &w.r.list, w.textures, NULL, whole_rect(&canvas), how);
	expect_canvas_equal(t, "a dispatch 8 wide with 1 arena", &w.reference, &canvas);
	DD_EXPECT_EQ_U64(t, 1, result.stats.workers_used);
	DD_EXPECT_EQ_U64(t, 0, result.dispatch.runs);
	how.worker_arenas = 3;
	for (int order = 0; order < 3; ++order)
	{
		how.order = (draw_test_order)order;
		result = replay_with(t, &canvas, &w.r.list, w.textures, NULL, whole_rect(&canvas), how);
		expect_canvas_equal(t, "a dispatch 8 wide with 3 arenas", &w.reference, &canvas);
		DD_EXPECT_EQ_U64(t, 3, result.stats.workers_used);
		DD_EXPECT_EQ_U64(t, 1, result.dispatch.runs);
		DD_EXPECT_EQ_U64(t, 3, result.dispatch.tasks);
	}
	draw_test_picture_free(&canvas);
	whole_scene_free(t, &w);
}

/* Damage under 512 by 512 stays on the calling thread however wide the dispatch; damage of that size, with bands to
   spare, is spread over it. */
static void small_damage_stays_on_the_calling_thread(dd_test* t)
{
	recording r;
	draw_test_picture canvas;
	replay_how how = how_plain();
	replay_result result;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 512, 512), rgba(0.0f, 0.0f, 0.0f, 1.0f));
	recording_end(t, &r);
	if (!canvas_make(t, 512, 512, &canvas))
	{
		recording_free(&r);
		return;
	}
	how.width = 8;
	result = replay_with(t, &canvas, &r.list, NULL, NULL, rect(0, 0, 511, 512), how);
	DD_EXPECT_EQ_U64(t, 0, result.dispatch.runs);
	DD_EXPECT_EQ_U64(t, 1, result.stats.workers_used);
	result = replay_with(t, &canvas, &r.list, NULL, NULL, rect(0, 0, 512, 512), how);
	DD_EXPECT_EQ_U64(t, 1, result.dispatch.runs);
	DD_EXPECT(t, result.stats.bands > 1);
	DD_EXPECT_EQ_U64(t, result.stats.bands, result.dispatch.tasks);
	DD_EXPECT_EQ_U64(t, 8, result.stats.workers_used);
	/* Every worker the dispatch names takes a band. */
	DD_EXPECT_EQ_U64(t, 0xffu, result.dispatch.workers_seen);
	draw_test_picture_free(&canvas);
	recording_free(&r);
}

/* The kernels level does not change a pixel: the plain set, each SIMD set the build and the processor have, and the
   best. */
static void kernels_do_not_change_a_pixel(dd_test* t)
{
	whole_scene w;
	draw_test_picture plain;
	replay_how how = how_plain();
	whole_scene_make(t, &w);
	if (!w.ok || !canvas_make(t, GOLDEN_W, GOLDEN_H, &plain))
	{
		whole_scene_free(t, &w);
		return;
	}
	how.kernels = DRAW_KERNELS_PLAIN;
	(void)replay_with(t, &plain, &w.r.list, w.textures, NULL, whole_rect(&plain), how);
	expect_canvas_equal(t, "the best kernels", &w.reference, &plain);
	{
		static const draw_kernels_level levels[3] = {DRAW_KERNELS_SSE2, DRAW_KERNELS_AVX2, DRAW_KERNELS_NEON};
		static const uint32_t bits[3] = {DRAW_CPU_SSE2, DRAW_CPU_AVX2 | DRAW_CPU_SSE2, DRAW_CPU_NEON};
		for (size_t i = 0; i < 3; ++i)
		{
			draw_test_picture forced;
			char name[64];
			if ((draw_test_cpu() & bits[i]) != bits[i] || !canvas_make(t, GOLDEN_W, GOLDEN_H, &forced))
			{
				continue;
			}
			how.kernels = levels[i];
			how.cpu = bits[i];
			(void)replay_with(t, &forced, &w.r.list, w.textures, NULL, whole_rect(&forced), how);
			(void)snprintf(name, sizeof name, "kernels level %d", (int)levels[i]);
			expect_canvas_equal(t, name, &plain, &forced);
			draw_test_picture_free(&forced);
		}
	}
	draw_test_picture_free(&plain);
	whole_scene_free(t, &w);
}

/* ---- Damage and stats ------------------------------------------------------------------------------------------- */

static void damage_repaints_its_rect_only(dd_test* t)
{
	whole_scene w;
	draw_test_picture sentinel;
	draw_test_picture partial;
	replay_result result;
	whole_scene_make(t, &w);
	if (!w.ok || !sentinel_make(t, GOLDEN_W, GOLDEN_H, &sentinel))
	{
		whole_scene_free(t, &w);
		return;
	}
	if (!sentinel_make(t, GOLDEN_W, GOLDEN_H, &partial))
	{
		draw_test_picture_free(&sentinel);
		whole_scene_free(t, &w);
		return;
	}
	result = replay_with(t, &partial, &w.r.list, w.textures, NULL, rect(20, 10, 90, 70), how_plain());
	expect_region(t, "a damage rect repaints inside itself, and only there", &w.reference, &sentinel, &partial,
	              rect(20, 10, 90, 70));
	DD_EXPECT_EQ_U64(t, 1, result.stats.frames);
	DD_EXPECT_EQ_U64(t, 70 * 60, result.stats.pixels);

	draw_test_picture_free(&partial);
	if (sentinel_make(t, GOLDEN_W, GOLDEN_H, &partial))
	{
		result = replay_with(t, &partial, &w.r.list, w.textures, NULL, rect(30, 30, 30, 60), how_plain());
		expect_canvas_equal(t, "an empty damage rect draws nothing", &sentinel, &partial);
		DD_EXPECT_EQ_U64(t, 0, result.stats.frames);
		DD_EXPECT_EQ_U64(t, w.r.list.commands.len, result.stats.commands);
		result = replay_with(t, &partial, &w.r.list, w.textures, NULL, rect(500, 500, 600, 600), how_plain());
		expect_canvas_equal(t, "a damage rect outside the canvas draws nothing", &sentinel, &partial);
		DD_EXPECT_EQ_U64(t, 0, result.stats.frames);
		(void)replay_with(t, &partial, &w.r.list, w.textures, NULL, rect(-50, 100, 30, 300), how_plain());
		expect_region(t, "a damage rect partly outside repaints what it shares with the canvas", &w.reference,
		              &sentinel, &partial, rect(0, 100, 30, 120));
		draw_test_picture_free(&partial);
	}
	draw_test_picture_free(&sentinel);
	whole_scene_free(t, &w);
}

static void stats_count_the_work(dd_test* t)
{
	recording r;
	draw_test_picture canvas;
	replay_how how = how_plain();
	replay_result result;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 160, 120), rgba(0.0f, 0.0f, 0.0f, 1.0f));
	draw_list_fill_rect(&r.rec, rect(0, 10, 160, 20), rgba(1.0f, 0.0f, 0.0f, 1.0f));
	recording_end(t, &r);
	if (!canvas_make(t, 160, 120, &canvas))
	{
		recording_free(&r);
		return;
	}
	how.band_rows = 1;
	result = replay_with(t, &canvas, &r.list, NULL, NULL, rect(0, 0, 160, 120), how);
	DD_EXPECT_EQ_U64(t, 1, result.stats.frames);
	DD_EXPECT_EQ_U64(t, 160 * 120, result.stats.pixels);
	DD_EXPECT_EQ_U64(t, 120, result.stats.bands);
	DD_EXPECT_EQ_U64(t, 2, result.stats.commands);
	/* The clear reaches every band; the fill reaches the ten bands of its rows. */
	DD_EXPECT_EQ_U64(t, 130, result.stats.commands_replayed);
	how.band_rows = 64;
	result = replay_with(t, &canvas, &r.list, NULL, NULL, rect(0, 0, 160, 120), how);
	DD_EXPECT_EQ_U64(t, 2, result.stats.bands);
	DD_EXPECT_EQ_U64(t, 3, result.stats.commands_replayed);
	DD_EXPECT_EQ_U64(t, 1, result.stats.workers_used);
	draw_test_picture_free(&canvas);
	recording_free(&r);
}

static void clip_group_skipping_changes_nothing(dd_test* t)
{
	recording r;
	draw_textures* textures = make_textures(t);
	draw_test_picture whole;
	draw_test_picture rows;
	replay_how how = how_plain();
	replay_result one;
	replay_result each;
	if (textures == NULL)
	{
		return;
	}
	recording_begin(t, &r);
	record_scene(t, &r, textures, SCENE_BANDS);
	if (canvas_make(t, GOLDEN_W, GOLDEN_H, &whole) && canvas_make(t, GOLDEN_W, GOLDEN_H, &rows))
	{
		how.band_rows = GOLDEN_H;
		one = replay_with(t, &whole, &r.list, textures, NULL, whole_rect(&whole), how);
		how.band_rows = 1;
		each = replay_with(t, &rows, &r.list, textures, NULL, whole_rect(&rows), how);
		expect_canvas_equal(t, "bands of one row, passing over the clip's group", &whole, &rows);
		DD_EXPECT(t, each.stats.commands_replayed < each.stats.bands * each.stats.commands);
		DD_EXPECT_EQ_U64(t, 1, one.stats.bands);
		draw_test_picture_free(&rows);
	}
	draw_test_picture_free(&whole);
	recording_free(&r);
	draw_textures_destroy(textures, t->alloc);
}

/* Records one frame of height rows: a clear, tall fills reaching every row, rows-one-row fills spread down it, and a
   clip around a fill. */
static void record_many_bands(dd_test* t, recording* r, const int32_t height, const int tall)
{
	recording_begin(t, r);
	draw_list_clear(&r->rec, rect(0, 0, 8, height), rgba(0.0f, 0.0f, 0.0f, 1.0f));
	for (int i = 0; i < tall; ++i)
	{
		draw_list_fill_rect(&r->rec, rect(i % 8, 0, i % 8 + 1, height), rgba(0.0f, 0.0f, (float)(i % 5) / 4.0f, 1.0f));
	}
	for (int32_t y = 3; y < height; y += 97)
	{
		draw_list_fill_rect(&r->rec, rect(1, y, 7, y + 1), rgba(1.0f, (float)(y % 7) / 6.0f, 0.0f, 1.0f));
	}
	draw_list_clip_push(&r->rec, rect(2, 101, 6, 110));
	draw_list_fill_rect(&r->rec, rect(0, 90, 8, 130), rgba(0.0f, 1.0f, 0.0f, 1.0f));
	draw_list_clip_pop(&r->rec);
	recording_end(t, r);
}

static void binning_scales_past_its_bin_caps(dd_test* t)
{
	/* Bands past the bins allowed, then binned indices past their cap: either once fell back to every band looking at
	   every command. */
	static const struct
	{
		int32_t height;
		int tall;
	} cases[] = {{6000, 0}, {2000, 140}};
	for (size_t c = 0; c < sizeof cases / sizeof cases[0]; ++c)
	{
		recording r;
		draw_test_picture whole;
		draw_test_picture rows;
		replay_how how = how_plain();
		replay_result each;
		uint64_t short_fills;
		record_many_bands(t, &r, cases[c].height, cases[c].tall);
		short_fills = (uint64_t)r.list.commands.len - 4 - (uint64_t)cases[c].tall;
		if (canvas_make(t, 8, cases[c].height, &whole) && canvas_make(t, 8, cases[c].height, &rows))
		{
			how.band_rows = (uint32_t)cases[c].height;
			(void)replay_with(t, &whole, &r.list, NULL, NULL, whole_rect(&whole), how);
			how.band_rows = 1;
			each = replay_with(t, &rows, &r.list, NULL, NULL, whole_rect(&rows), how);
			expect_canvas_equal(t, "bands of one row in shared bins draw as one band", &whole, &rows);
			DD_EXPECT_EQ_U64(t, (uint64_t)cases[c].height, each.stats.bands);
			/* The clear and the tall fills meet every band; a bin covers few enough bands that the rest are looked at
			   a few times each, not once a band. */
			DD_EXPECT(t, each.stats.commands_scanned <=
			                 (uint64_t)(1 + cases[c].tall) * each.stats.bands + 8 * (short_fills + 3) * 4);
			draw_test_picture_free(&rows);
		}
		draw_test_picture_free(&whole);
		recording_free(&r);
	}
}

/* ---- Text ------------------------------------------------------------------------------------------------------- */

/* A text cache and an atlas over the fixed test host, with one font, and an arena for layouts. */
typedef struct text_fixture
{
	draw_text_host host;
	draw_text_cache* cache;
	draw_atlas* atlas;
	draw_font font;
	dd_arena arena;
	bool ok;
} text_fixture;

static void text_fixture_make(dd_test* t, text_fixture* f)
{
	draw_text_cache_config config;
	draw_atlas_config atlas_config;
	draw_font_desc desc;
	memset(f, 0, sizeof *f);
	memset(&config, 0, sizeof config);
	memset(&atlas_config, 0, sizeof atlas_config);
	memset(&desc, 0, sizeof desc);
	f->host = draw_test_host();
	dd_arena_init_growable(&f->arena, t->alloc, 0);
	config.fonts = 4;
	config.entries = 64;
	config.arena_bytes = 64 * 1024;
	config.scratch_glyphs = 256;
	config.scratch_lines = 16;
	atlas_config.initial_side = 256;
	atlas_config.max_side = 512;
	atlas_config.colour_max_side = 256;
	atlas_config.max_glyph_side = 128;
	atlas_config.entries = 512;
	desc.family = dd_string_cstr("Test Sans");
	desc.size = 16.0f;
	desc.weight = 400;
	f->ok = DD_EXPECT_OK(t, draw_text_cache_create(&f->host, &config, t->alloc, &f->cache)) &&
	        DD_EXPECT_OK(t, draw_atlas_create(&f->host, &atlas_config, t->alloc, &f->atlas)) &&
	        DD_EXPECT_OK(t, draw_font_make(f->cache, &desc, &f->font));
}

static void text_fixture_free(dd_test* t, text_fixture* f)
{
	dd_arena_free(&f->arena);
	draw_atlas_destroy(f->atlas, t->alloc);
	draw_text_cache_destroy(f->cache, t->alloc);
}

static const draw_text_layout* layout_of(dd_test* t, text_fixture* f, draw_text_style style, const char* text,
                                         int32_t width)
{
	const draw_text_layout* layout = NULL;
	(void)DD_EXPECT_OK(t, draw_text_layout_build(f->cache, &f->arena, f->font, style, dd_string_cstr(text), width, 0,
	                                             &layout));
	return layout;
}

static draw_highlight_view no_highlights(void)
{
	draw_highlight_view v;
	v.p = NULL;
	v.len = 0;
	return v;
}

/* The quads of a text drawn by hand onto canvas: what the raster's text must be. The number that reach the clip. */
static size_t draw_quads_by_hand(dd_test* t, text_fixture* f, const draw_text_layout* layout, draw_test_picture* canvas,
                                 ld_point origin, draw_color colour, draw_highlight_view highlights, ld_rect clip)
{
	static draw_glyph_quad quads[512];
	dd_arena scratch;
	draw_painter painter;
	size_t count = 0;
	size_t reached = 0;
	memset(&painter, 0, sizeof painter);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	painter.canvas = draw_canvas_of(canvas->slice);
	painter.clip = clip;
	painter.k = draw_kernels_plain();
	painter.scratch = &scratch;
	(void)DD_EXPECT_OK(t, draw_text_resolve(f->atlas, layout));
	(void)DD_EXPECT_OK(t, draw_text_glyph_quads(layout, f->atlas, origin, colour, highlights,
	                                            (draw_glyph_quad_slice){quads, 512}, &count));
	for (size_t i = 0; i < count; ++i)
	{
		dd_image_view page;
		const draw_glyph_quad* q = &quads[i];
		if (!DD_EXPECT_OK(t, draw_atlas_page(f->atlas, q->format, q->page, &page)))
		{
			continue;
		}
		reached += ld_rect_intersects(q->dst, clip) ? 1u : 0u;
		if (q->format == DRAW_GLYPH_COLOUR)
		{
			draw_paint_glyph_colour(&painter, &page, q->src, q->dst);
		}
		else
		{
			draw_paint_glyph_coverage(&painter, &page, q->src, q->dst, q->colour);
		}
	}
	dd_arena_free(&scratch);
	return reached;
}

static void text_matches_quads_drawn_by_hand(dd_test* t)
{
	text_fixture f;
	recording r;
	draw_test_picture actual;
	draw_test_picture expected;
	const draw_text_layout* layout;
	draw_text_highlight highlight;
	draw_highlight_view highlighted;
	const draw_color colour = rgba(0.9f, 0.9f, 0.95f, 1.0f);
	replay_how how = how_plain();
	replay_result result;
	size_t drawn = 0;
	text_fixture_make(t, &f);
	layout = f.ok ? layout_of(t, &f, DRAW_TEXT_MULTILINE, "Raster draws text, line by line", 90) : NULL;
	if (layout == NULL || !canvas_make(t, 160, 70, &actual))
	{
		text_fixture_free(t, &f);
		return;
	}
	if (!canvas_make(t, 160, 70, &expected))
	{
		draw_test_picture_free(&actual);
		text_fixture_free(t, &f);
		return;
	}
	highlight.offset = 0;
	highlight.length = 6;
	highlight.colour = rgba(1.0f, 0.2f, 0.2f, 1.0f);
	highlighted.p = &highlight;
	highlighted.len = 1;
	recording_begin(t, &r);
	draw_list_text(&r.rec, layout, draw_test_point(4, 4), colour, highlighted);
	draw_list_text(&r.rec, layout, draw_test_point(4, 40), colour, no_highlights());
	recording_end(t, &r);
	how.band_rows = 70;
	result = replay_with(t, &actual, &r.list, NULL, f.atlas, rect(0, 0, 160, 70), how);
	drawn += draw_quads_by_hand(t, &f, layout, &expected, draw_test_point(4, 4), colour, highlighted,
	                            rect(0, 0, 160, 70));
	drawn += draw_quads_by_hand(t, &f, layout, &expected, draw_test_point(4, 40), colour, no_highlights(),
	                            rect(0, 0, 160, 70));
	DD_EXPECT(t, drawn > 0);
	expect_canvas_equal(t, "text drawn by the raster is the quads drawn by hand", &expected, &actual);
	DD_EXPECT_EQ_U64(t, 2, result.stats.text_draws);
	DD_EXPECT_EQ_U64(t, drawn, result.stats.glyphs);
	recording_free(&r);
	draw_test_picture_free(&expected);
	draw_test_picture_free(&actual);
	text_fixture_free(t, &f);
}

/* A text drawn over damage that cuts one glyph's box by a pixel, on a warm atlas and a cold one, repaints what the
   whole frame does inside the damage, and replays only the glyphs that reach it. */
static void text_cut_by_the_damage_matches_the_whole_frame(dd_test* t)
{
	static draw_glyph_quad quads[512];
	text_fixture f;
	recording r;
	draw_test_picture sentinel;
	draw_test_picture full;
	const draw_text_layout* layout;
	size_t count = 0;
	text_fixture_make(t, &f);
	layout = f.ok ? layout_of(t, &f, DRAW_TEXT_MULTILINE, "Raster draws text, line by line", 90) : NULL;
	if (layout == NULL || !sentinel_make(t, 160, 70, &sentinel))
	{
		text_fixture_free(t, &f);
		return;
	}
	if (!sentinel_make(t, 160, 70, &full))
	{
		draw_test_picture_free(&sentinel);
		text_fixture_free(t, &f);
		return;
	}
	recording_begin(t, &r);
	draw_list_text(&r.rec, layout, draw_test_point(4, 4), rgba(0.9f, 0.9f, 0.95f, 1.0f), no_highlights());
	recording_end(t, &r);
	(void)replay_with(t, &full, &r.list, NULL, f.atlas, whole_rect(&full), how_plain());
	(void)DD_EXPECT_OK(t, draw_text_resolve(f.atlas, layout));
	(void)DD_EXPECT_OK(t, draw_text_glyph_quads(layout, f.atlas, draw_test_point(4, 4), rgba(1, 1, 1, 1),
	                                            no_highlights(), (draw_glyph_quad_slice){quads, 512}, &count));
	for (size_t i = 0; i < count; ++i)
	{
		const ld_rect box = quads[i].dst;
		const ld_rect damages[4] = {rect(box.right - 1, box.top - 40, box.right + 40, box.bottom + 40),
		                            rect(box.left - 40, box.top - 40, box.left + 1, box.bottom + 40),
		                            rect(box.left - 40, box.bottom - 1, box.right + 40, box.bottom + 40),
		                            rect(box.left - 40, box.top - 40, box.right + 40, box.top + 1)};
		for (size_t d = 0; d < 4; ++d)
		{
			for (int cold = 0; cold < 2; ++cold)
			{
				draw_test_picture partial;
				if (cold != 0)
				{
					draw_atlas_forget(f.atlas);
				}
				if (!sentinel_make(t, 160, 70, &partial))
				{
					continue;
				}
				const ld_rect inside = ld_rect_intersect(damages[d], whole_rect(&full));
				uint64_t reached = 0;
				for (size_t k = 0; k < count; ++k)
				{
					reached += ld_rect_intersects(quads[k].dst, inside) ? 1u : 0u;
				}
				replay_how how = how_plain();
				how.band_rows = 70;
				const replay_result result = replay_with(t, &partial, &r.list, NULL, f.atlas, damages[d], how);
				DD_EXPECT_EQ_U64(t, reached, result.stats.glyphs);
				expect_region(t, "a damage that cuts a glyph's box by a pixel repaints what the whole frame does",
				              &full, &sentinel, &partial, inside);
				draw_test_picture_free(&partial);
			}
		}
	}
	recording_free(&r);
	draw_test_picture_free(&full);
	draw_test_picture_free(&sentinel);
	text_fixture_free(t, &f);
}

/* Text the damage misses is not placed: a repaint of the top draws the line there and no other, cold or warm, and
   counts only that line's glyphs. */
static void text_the_damage_misses_is_not_drawn(dd_test* t)
{
	static draw_glyph_quad quads[64];
	text_fixture f;
	recording r;
	draw_test_picture sentinel;
	draw_test_picture full;
	const draw_text_layout* layout;
	const draw_color colour = rgba(0.9f, 0.9f, 0.95f, 1.0f);
	size_t top_glyphs = 0;
	text_fixture_make(t, &f);
	layout = f.ok ? layout_of(t, &f, DRAW_TEXT_SINGLE_LINE, "Raster", 0) : NULL;
	if (layout == NULL || !sentinel_make(t, 160, 70, &sentinel))
	{
		text_fixture_free(t, &f);
		return;
	}
	if (!sentinel_make(t, 160, 70, &full))
	{
		draw_test_picture_free(&sentinel);
		text_fixture_free(t, &f);
		return;
	}
	recording_begin(t, &r);
	draw_list_text(&r.rec, layout, draw_test_point(4, 4), colour, no_highlights());
	draw_list_text(&r.rec, layout, draw_test_point(4, 50), colour, no_highlights());
	recording_end(t, &r);
	(void)DD_EXPECT_OK(t, draw_text_resolve(f.atlas, layout));
	(void)DD_EXPECT_OK(t, draw_text_glyph_quads(layout, f.atlas, draw_test_point(4, 4), colour, no_highlights(),
	                                            (draw_glyph_quad_slice){quads, 64}, &top_glyphs));
	(void)replay_with(t, &full, &r.list, NULL, f.atlas, whole_rect(&full), how_plain());
	for (int cold = 1; cold >= 0; --cold)
	{
		draw_test_picture partial;
		replay_result result;
		if (cold != 0)
		{
			draw_atlas_forget(f.atlas);
		}
		if (!sentinel_make(t, 160, 70, &partial))
		{
			continue;
		}
		result = replay_with(t, &partial, &r.list, NULL, f.atlas, rect(0, 0, 160, 30), how_plain());
		expect_region(t, "text the damage misses is not drawn", &full, &sentinel, &partial, rect(0, 0, 160, 30));
		DD_EXPECT_EQ_U64(t, 1, result.stats.text_draws);
		DD_EXPECT_EQ_U64(t, top_glyphs, result.stats.glyphs);
		draw_test_picture_free(&partial);
	}
	recording_free(&r);
	draw_test_picture_free(&full);
	draw_test_picture_free(&sentinel);
	text_fixture_free(t, &f);
}

/* Text far from the damage is culled before the atlas is asked: on a cold atlas its glyphs are never rasterised, and a
   layer elsewhere in the list, with text of its own, does not stop the frame's text being culled. */
static void text_far_from_the_damage_is_never_resolved(dd_test* t)
{
	text_fixture f;
	const draw_text_layout* near_text;
	const draw_text_layout* far_text;
	const draw_color colour = rgba(0.9f, 0.9f, 0.95f, 1.0f);
	text_fixture_make(t, &f);
	near_text = f.ok ? layout_of(t, &f, DRAW_TEXT_SINGLE_LINE, "Raster", 0) : NULL;
	far_text = f.ok ? layout_of(t, &f, DRAW_TEXT_SINGLE_LINE, "QUICK FOX", 0) : NULL;
	if (near_text == NULL || far_text == NULL)
	{
		text_fixture_free(t, &f);
		return;
	}
	for (int layered = 0; layered < 2; ++layered)
	{
		recording r;
		draw_test_picture canvas;
		replay_result result;
		draw_atlas_slot slot;
		if (!canvas_make(t, 160, 200, &canvas))
		{
			continue;
		}
		recording_begin(t, &r);
		draw_list_text(&r.rec, near_text, draw_test_point(4, 4), colour, no_highlights());
		draw_list_text(&r.rec, far_text, draw_test_point(4, 150), colour, no_highlights());
		if (layered != 0)
		{
			draw_list_layer_push(&r.rec, 0.5f, draw_layer_identity(), DRAW_SAMPLER_POINT);
			draw_list_text(&r.rec, near_text, draw_test_point(4, 100), colour, no_highlights());
			draw_list_layer_pop(&r.rec);
		}
		recording_end(t, &r);
		draw_atlas_forget(f.atlas);
		result = replay_with(t, &canvas, &r.list, NULL, f.atlas, rect(0, 0, 160, 30), how_plain());
		if (layered == 0)
		{
			DD_EXPECT_EQ_U64(t, 1, result.stats.text_draws);
		}
		for (size_t k = 0; k < far_text->glyphs.len; ++k)
		{
			const draw_glyph* g = &far_text->glyphs.p[k];
			if (g->face != 0)
			{
				DD_EXPECT_STATUS(t, DD_NOT_FOUND, draw_atlas_find(f.atlas, g->face, g->glyph, &slot));
			}
		}
		draw_test_picture_free(&canvas);
		recording_free(&r);
	}
	text_fixture_free(t, &f);
}

/* A glyph a full atlas leaves out is counted, and the list drawn again once a generation is retired has it. A glyph the
   atlas will never hold is not counted: drawing again would not bring it. */
static void glyphs_a_full_atlas_leaves_out_are_counted(dd_test* t)
{
	text_fixture f;
	draw_atlas_config config = {.initial_side = 256, .max_side = 256, .max_glyph_side = 128, .entries = 16};
	draw_atlas* small = NULL;
	draw_atlas* tiny = NULL;
	text_fixture_make(t, &f);
	const draw_text_layout* first = f.ok ? layout_of(t, &f, DRAW_TEXT_SINGLE_LINE, "ABCDEFGH", 0) : NULL;
	const draw_text_layout* second = f.ok ? layout_of(t, &f, DRAW_TEXT_SINGLE_LINE, "abcdefgh", 0) : NULL;
	bool ok = first != NULL && second != NULL && DD_EXPECT_OK(t, draw_atlas_create(&f.host, &config, t->alloc, &small));
	config.max_glyph_side = 4;
	ok = ok && DD_EXPECT_OK(t, draw_atlas_create(&f.host, &config, t->alloc, &tiny));
	if (ok)
	{
		recording r;
		draw_test_picture whole = {0};
		draw_test_picture lacking = {0};
		draw_test_picture again = {0};
		recording_begin(t, &r);
		draw_list_text(&r.rec, second, draw_test_point(4, 4), rgba(0.9f, 0.9f, 0.95f, 1.0f), no_highlights());
		recording_end(t, &r);
		if (canvas_make(t, 160, 30, &whole) && canvas_make(t, 160, 30, &lacking) && canvas_make(t, 160, 30, &again))
		{
			DD_EXPECT_EQ_U64(t, 0, replay_whole(t, &whole, &r.list, NULL, f.atlas).glyphs_left_out);
			DD_EXPECT_OK(t, draw_text_resolve(small, first));
			/* Twelve of sixteen entries fill a generation, and the first text took eight. */
			DD_EXPECT_EQ_U64(t, 4, replay_whole(t, &lacking, &r.list, NULL, small).glyphs_left_out);
			draw_atlas_frame_begin(small);
			DD_EXPECT_EQ_U64(t, 0, replay_whole(t, &again, &r.list, NULL, small).glyphs_left_out);
			expect_canvas_equal(t, "the list drawn again has every glyph", &whole, &again);
			DD_EXPECT_EQ_U64(t, 0, replay_whole(t, &lacking, &r.list, NULL, tiny).glyphs_left_out);
		}
		draw_test_picture_free(&again);
		draw_test_picture_free(&lacking);
		draw_test_picture_free(&whole);
		recording_free(&r);
	}
	draw_atlas_destroy(tiny, t->alloc);
	draw_atlas_destroy(small, t->alloc);
	text_fixture_free(t, &f);
}

/* ---- Images ----------------------------------------------------------------------------------------------------- */

static void planar_chroma_is_sited_in_software(dd_test* t)
{
	static const uint8_t luma[3] = {128, 128, 128};
	static const uint8_t uv[4] = {0, 128, 255, 128};
	draw_textures* textures = make_textures(t);
	dd_image_view view;
	draw_texture_ref centre;
	draw_texture_ref left;
	recording r;
	draw_test_picture actual;
	if (textures == NULL)
	{
		return;
	}
	memset(&view, 0, sizeof view);
	view.pixels = luma;
	view.stride = 3;
	view.width = 3;
	view.height = 1;
	view.format = DD_PIXEL_NV12;
	view.chroma = uv;
	view.chroma_stride = 4;
	(void)DD_EXPECT_OK(t, draw_textures_put(textures, view, &centre));
	view.siting = DD_CHROMA_LEFT;
	(void)DD_EXPECT_OK(t, draw_textures_put(textures, view, &left));
	recording_begin(t, &r);
	draw_list_image(&r.rec, centre, rect(0, 0, 3, 1), rect(0, 0, 0, 0), 0, 1.0f, DRAW_SAMPLER_POINT);
	draw_list_image(&r.rec, left, rect(0, 1, 3, 2), rect(0, 0, 0, 0), 0, 1.0f, DRAW_SAMPLER_POINT);
	recording_end(t, &r);
	if (canvas_make(t, 3, 2, &actual))
	{
		(void)replay_whole(t, &actual, &r.list, textures, NULL);
		/* Centred chroma is a quarter of the way to the next sample; left-sited chroma has reached the midpoint. */
		DD_EXPECT(t, abs((int)(draw_test_pixel(view_of(&actual), 1, 0) & 0xffu) - 15) <= 2);
		DD_EXPECT(t, abs((int)(draw_test_pixel(view_of(&actual), 1, 1) & 0xffu) - 128) <= 2);
		draw_test_picture_free(&actual);
	}
	recording_free(&r);
	draw_textures_destroy(textures, t->alloc);
}

static void images_from_the_table(dd_test* t)
{
	static uint8_t picture[12 * 8 * 4];
	draw_textures* textures = make_textures(t);
	draw_texture_ref ref;
	draw_transform grade;
	const draw_quad square = quad_make(pt(40.0, 30.0), pt(70.0, 30.0), pt(70.0, 60.0), pt(40.0, 60.0));
	const draw_quad skewed = quad_make(pt(80.25, 10.5), pt(110.75, 20.25), pt(100.5, 50.75), pt(70.5, 40.25));
	recording r;
	draw_test_picture actual;
	draw_test_picture expected;
	draw_test_picture stale;
	draw_test_picture blank;
	replay_how how = how_plain();
	replay_result result;
	if (textures == NULL)
	{
		return;
	}
	gradient_pixels(picture, 12, 8);
	ref = put_picture(t, textures, picture, 12, 8);
	draw_transform_identity(&grade);
	grade.saturation = 0.5f;
	grade.has_color_changes = true;
	recording_begin(t, &r);
	draw_list_image(&r.rec, ref, rect(2, 2, 30, 20), rect(0, 0, 0, 0), 0, 0.8f, DRAW_SAMPLER_BILINEAR);
	draw_list_image(&r.rec, ref, rect(34, 2, 70, 30), rect(2, 1, 8, 6), 0, 1.0f, DRAW_SAMPLER_POINT);
	draw_list_image_quad(&r.rec, ref, &square, rect(0, 0, 0, 0), 0.9f, DRAW_SAMPLER_BICUBIC);
	draw_list_image_graded(&r.rec, ref, &skewed, rect(0, 0, 12, 8), 1.0f, DRAW_SAMPLER_BILINEAR, &grade);
	recording_end(t, &r);
	if (canvas_make(t, 120, 70, &actual) && canvas_make(t, 120, 70, &expected))
	{
		dd_arena scratch;
		draw_painter painter;
		const dd_image_view* src = draw_textures_get(textures, ref);
		how.band_rows = 70;
		result = replay_with(t, &actual, &r.list, textures, NULL, rect(0, 0, 120, 70), how);
		memset(&painter, 0, sizeof painter);
		dd_arena_init_growable(&scratch, t->alloc, 0);
		painter.canvas = draw_canvas_of(expected.slice);
		painter.clip = rect(0, 0, 120, 70);
		painter.k = draw_kernels_plain();
		painter.scratch = &scratch;
		if (DD_EXPECT(t, src != NULL))
		{
			(void)DD_EXPECT_OK(t, draw_paint_image(&painter, src, rect(0, 0, 0, 0), rect(2, 2, 30, 20), 0, 0.8f,
			                                       DRAW_SAMPLER_BILINEAR));
			(void)DD_EXPECT_OK(t, draw_paint_image(&painter, src, rect(2, 1, 8, 6), rect(34, 2, 70, 30), 0, 1.0f,
			                                       DRAW_SAMPLER_POINT));
			(void)DD_EXPECT_OK(t, draw_paint_image_quad(&painter, src, rect(0, 0, 0, 0), &square, 0.9f,
			                                            DRAW_SAMPLER_BICUBIC, NULL));
			(void)DD_EXPECT_OK(t, draw_paint_image_quad(&painter, src, rect(0, 0, 12, 8), &skewed, 1.0f,
			                                            DRAW_SAMPLER_BILINEAR, &grade));
		}
		dd_arena_free(&scratch);
		expect_canvas_equal(t, "the images the table holds draw as the primitives draw them", &expected, &actual);
		DD_EXPECT_EQ_U64(t, 4, result.stats.image_draws);
		/* 28 by 18, 36 by 28, the quad's 30 by 30, and the skewed quad's bounds, 41 by 41. */
		DD_EXPECT_EQ_U64(t, 28 * 18 + 36 * 28 + 30 * 30 + 41 * 41, result.stats.image_pixels);
		draw_textures_remove(textures, ref);
		if (canvas_make(t, 120, 70, &stale) && canvas_make(t, 120, 70, &blank))
		{
			result = replay_with(t, &stale, &r.list, textures, NULL, rect(0, 0, 120, 70), how);
			expect_canvas_equal(t, "a stale ref draws nothing", &blank, &stale);
			DD_EXPECT_EQ_U64(t, 0, result.stats.image_draws);
			draw_test_picture_free(&blank);
		}
		draw_test_picture_free(&stale);
	}
	draw_test_picture_free(&expected);
	draw_test_picture_free(&actual);
	recording_free(&r);
	draw_textures_destroy(textures, t->alloc);
}

/* ---- Refusals and the scratch ----------------------------------------------------------------------------------- */

static void expect_refused(dd_test* t, const char* name, const draw_frame* frame, dd_arena* scratch,
                           const draw_test_picture* canvas, const draw_test_picture* untouched)
{
	draw_stats stats;
	memset(&stats, 0, sizeof stats);
	stats.frames = 99;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_raster(frame, scratch, &stats));
	DD_EXPECT_EQ_U64(t, 99, stats.frames);
	expect_canvas_equal(t, name, untouched, canvas);
}

static void refuses_bad_frames(dd_test* t)
{
	static draw_text_layout layout;
	recording empty;
	recording text;
	recording broken;
	draw_test_picture canvas;
	draw_test_picture untouched;
	dd_arena scratch;
	draw_frame good;
	draw_frame bad;
	draw_stats stats;
	memset(&layout, 0, sizeof layout);
	if (!canvas_make(t, 32, 24, &canvas))
	{
		return;
	}
	if (!canvas_make(t, 32, 24, &untouched))
	{
		draw_test_picture_free(&canvas);
		return;
	}
	dd_arena_init_growable(&scratch, t->alloc, 0);
	recording_begin(t, &empty);
	recording_end(t, &empty);
	memset(&good, 0, sizeof good);
	good.target = canvas.slice;
	good.damage = rect(0, 0, 32, 24);
	good.list = &empty.list;

	expect_refused(t, "no frame", NULL, &scratch, &canvas, &untouched);
	expect_refused(t, "no scratch", &good, NULL, &canvas, &untouched);
	bad = good;
	bad.list = NULL;
	expect_refused(t, "no list", &bad, &scratch, &canvas, &untouched);
	bad = good;
	bad.target.pixels = NULL;
	expect_refused(t, "no pixels", &bad, &scratch, &canvas, &untouched);
	bad = good;
	bad.target.width = 0;
	expect_refused(t, "no width", &bad, &scratch, &canvas, &untouched);
	bad = good;
	bad.target.height = -1;
	expect_refused(t, "a negative height", &bad, &scratch, &canvas, &untouched);
	bad = good;
	bad.target.stride = 31 * 4;
	expect_refused(t, "a stride short of a row", &bad, &scratch, &canvas, &untouched);
	bad = good;
	bad.target.format = DD_PIXEL_RGBA16;
	expect_refused(t, "a target neither BGRA8 nor BGRX8", &bad, &scratch, &canvas, &untouched);
	bad = good;
	bad.kernels = (draw_kernels_level)9;
	expect_refused(t, "a kernels level that is not one", &bad, &scratch, &canvas, &untouched);

	recording_begin(t, &text);
	draw_list_text(&text.rec, &layout, draw_test_point(0, 0), rgba(1, 1, 1, 1), no_highlights());
	recording_end(t, &text);
	bad = good;
	bad.list = &text.list;
	expect_refused(t, "text with no atlas", &bad, &scratch, &canvas, &untouched);

	/* A list whose recording failed is incomplete, and is not drawn. */
	recording_begin(t, &broken);
	recording_end(t, &broken);
	broken.list.failed = true;
	bad = good;
	bad.list = &broken.list;
	memset(&stats, 0, sizeof stats);
	stats.frames = 99;
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, draw_raster(&bad, &scratch, &stats));
	DD_EXPECT_EQ_U64(t, 99, stats.frames);
	expect_canvas_equal(t, "a refused list", &untouched, &canvas);

	DD_EXPECT_OK(t, draw_raster(&good, &scratch, NULL));
	expect_canvas_equal(t, "a frame of no commands", &untouched, &canvas);
	recording_free(&broken);
	recording_free(&text);
	recording_free(&empty);
	dd_arena_free(&scratch);
	draw_test_picture_free(&untouched);
	draw_test_picture_free(&canvas);
}

static void scratch_is_restored_and_refusal_fails_the_frame(dd_test* t)
{
	static uint8_t block[16];
	recording r;
	draw_test_picture canvas;
	draw_test_picture refused;
	draw_test_picture untouched;
	dd_arena scratch;
	dd_arena fixed;
	dd_arena_mark before;
	dd_arena_mark after;
	draw_frame frame;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 32, 24), rgba(0.0f, 0.0f, 0.0f, 1.0f));
	draw_list_fill_rect(&r.rec, rect(4, 4, 20, 12), rgba(1.0f, 0.5f, 0.0f, 1.0f));
	recording_end(t, &r);
	if (!canvas_make(t, 32, 24, &canvas))
	{
		recording_free(&r);
		return;
	}
	dd_arena_init_growable(&scratch, t->alloc, 0);
	DD_EXPECT(t, dd_arena_alloc(&scratch, 40, 8) != NULL);
	before = dd_arena_save(&scratch);
	memset(&frame, 0, sizeof frame);
	frame.target = canvas.slice;
	frame.damage = rect(0, 0, 32, 24);
	frame.list = &r.list;
	DD_EXPECT_OK(t, draw_raster(&frame, &scratch, NULL));
	after = dd_arena_save(&scratch);
	DD_EXPECT_EQ_U64(t, before.used, after.used);
	DD_EXPECT(t, before.chunks == after.chunks);

	dd_arena_init(&fixed, dd_slice_u8_make(block, sizeof block));
	if (canvas_make(t, 32, 24, &refused) && canvas_make(t, 32, 24, &untouched))
	{
		frame.target = refused.slice;
		DD_EXPECT_STATUS(t, DD_NO_MEMORY, draw_raster(&frame, &fixed, NULL));
		expect_canvas_equal(t, "a scratch that refuses the frame draws nothing", &untouched, &refused);
		draw_test_picture_free(&untouched);
	}
	draw_test_picture_free(&refused);
	dd_arena_free(&scratch);
	draw_test_picture_free(&canvas);
	recording_free(&r);
}

/* The canvas a refused frame draws into, and what the frame drew with nothing refused. */
typedef struct refused_frame
{
	draw_test_picture canvas;
	draw_test_picture drawn;
	bool have;
} refused_frame;

/* The arenas a frame takes from - its scratch and its workers' - and a recording into one more, each from an
   allocator that refuses: every refusal fails the frame and leaves nothing live. The one refusal a frame survives is
   of the region an arena reserves once the frame is given back; the frame drew all it draws, and is counted failed
   here only when it did. */
static dd_status frame_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	static uint8_t picture[16 * 12 * 4];
	refused_frame* rf = (refused_frame*)ctx;
	draw_test_picture* canvas = &rf->canvas;
	const uint64_t refused = t->tally.refused;
	dd_arena list_arena;
	dd_arena scratch;
	dd_arena workers[3];
	draw_test_dispatch dispatch;
	draw_textures_config config;
	draw_textures* textures = NULL;
	draw_texture_ref ref;
	draw_list list;
	draw_recorder rec;
	draw_frame frame;
	dd_status s;
	memset(canvas->memory.p, 0, canvas->memory.len);
	memset(&ref, 0, sizeof ref);
	gradient_pixels(picture, 16, 12);
	config.slots = 2;
	config.alloc = alloc;
	s = draw_textures_create(&config, alloc, &textures);
	if (s != DD_OK)
	{
		return s;
	}
	{
		dd_image_view view;
		memset(&view, 0, sizeof view);
		view.pixels = picture;
		view.stride = 16 * 4;
		view.width = 16;
		view.height = 12;
		view.format = DD_PIXEL_BGRA8;
		s = draw_textures_put(textures, view, &ref);
	}
	dd_arena_init_growable(&list_arena, alloc, 512);
	dd_arena_init_growable(&scratch, alloc, 512);
	for (size_t w = 0; w < 3; ++w)
	{
		dd_arena_init_growable(&workers[w], alloc, 512);
	}
	memset(&list, 0, sizeof list);
	rec = draw_list_begin(&list, &list_arena);
	draw_list_clear(&rec, rect(0, 0, 64, 48), rgba(0.1f, 0.1f, 0.2f, 1.0f));
	draw_list_layer_push(&rec, 0.7f, draw_layer_identity(), DRAW_SAMPLER_BILINEAR);
	draw_list_fill_rounded_rect(&rec, rect(4, 4, 40, 30), 6, rgba(0.8f, 0.3f, 0.2f, 0.9f));
	draw_list_image(&rec, ref, rect(10, 10, 60, 44), rect(0, 0, 0, 0), 0, 1.0f, DRAW_SAMPLER_BICUBIC);
	draw_list_layer_pop(&rec);
	draw_list_stroke_rounded_rect(&rec, rect(2, 2, 62, 46), 8, 2.0f, rgba(1.0f, 1.0f, 1.0f, 1.0f));
	if (s == DD_OK)
	{
		s = draw_list_end(&rec);
	}
	else
	{
		(void)draw_list_end(&rec);
	}
	if (s == DD_OK)
	{
		draw_test_dispatch_init(&dispatch, 3, DRAW_TEST_SCRAMBLED);
		memset(&frame, 0, sizeof frame);
		frame.target = canvas->slice;
		frame.damage = rect(0, 0, 64, 48);
		frame.list = &list;
		frame.textures = textures;
		frame.dispatch = &dispatch.dispatch;
		frame.workers.p = workers;
		frame.workers.len = 3;
		frame.cpu = draw_test_cpu();
		frame.shared_pixels = 1;
		frame.band_rows = 16;
		s = draw_raster(&frame, &scratch, NULL);
	}
	if (s == DD_OK && !rf->have)
	{
		memcpy(rf->drawn.memory.p, canvas->memory.p, canvas->memory.len);
		rf->have = true;
	}
	else if (s == DD_OK && t->tally.refused != refused &&
	         memcmp(rf->drawn.memory.p, canvas->memory.p, canvas->memory.len) == 0)
	{
		s = DD_NO_MEMORY;
	}
	for (size_t w = 0; w < 3; ++w)
	{
		dd_arena_free(&workers[w]);
	}
	dd_arena_free(&scratch);
	dd_arena_free(&list_arena);
	draw_textures_destroy(textures, alloc);
	return s;
}

static void frames_fail_cleanly_when_their_arenas_are_refused(dd_test* t)
{
	refused_frame rf;
	memset(&rf, 0, sizeof rf);
	if (canvas_make(t, 64, 48, &rf.canvas) && canvas_make(t, 64, 48, &rf.drawn))
	{
		dd_test_refuse_each(t, frame_with, &rf);
	}
	draw_test_picture_free(&rf.drawn);
	draw_test_picture_free(&rf.canvas);
}

/* Arenas that keep a chunk large enough make a steady frame allocate nothing: the second of two frames asks the
   allocator for no memory. Arenas whose chunks are smaller than a frame takes keep, once the frame is given back, a
   region it fits in, so the frame after it asks for nothing either. */
static void steady_frame(dd_test* t, const size_t chunk)
{
	whole_scene w;
	dd_arena scratch;
	dd_arena workers[4];
	draw_test_dispatch dispatch;
	draw_test_picture canvas;
	draw_frame frame;
	uint64_t asked;
	whole_scene_make(t, &w);
	if (!w.ok || !canvas_make(t, GOLDEN_W, GOLDEN_H, &canvas))
	{
		whole_scene_free(t, &w);
		return;
	}
	dd_arena_init_growable(&scratch, t->alloc, chunk);
	for (size_t i = 0; i < 4; ++i)
	{
		dd_arena_init_growable(&workers[i], t->alloc, chunk);
	}
	draw_test_dispatch_init(&dispatch, 4, DRAW_TEST_REVERSED);
	memset(&frame, 0, sizeof frame);
	frame.target = canvas.slice;
	frame.damage = whole_rect(&canvas);
	frame.list = &w.r.list;
	frame.textures = w.textures;
	frame.dispatch = &dispatch.dispatch;
	frame.workers.p = workers;
	frame.workers.len = 4;
	frame.cpu = draw_test_cpu();
	frame.shared_pixels = 1;
	DD_EXPECT_OK(t, draw_raster(&frame, &scratch, NULL));
	asked = t->tally.asked;
	DD_EXPECT_OK(t, draw_raster(&frame, &scratch, NULL));
	DD_EXPECT_EQ_U64(t, asked, t->tally.asked);
	expect_canvas_equal(t, "the steady frame", &w.reference, &canvas);
	for (size_t i = 0; i < 4; ++i)
	{
		dd_arena_free(&workers[i]);
	}
	dd_arena_free(&scratch);
	draw_test_picture_free(&canvas);
	whole_scene_free(t, &w);
}

static void a_steady_frame_allocates_nothing(dd_test* t)
{
	steady_frame(t, 1 << 20);
}

static void a_steady_frame_past_its_chunks_allocates_once(dd_test* t)
{
	steady_frame(t, 512);
}

/* ---- Layers ----------------------------------------------------------------------------------------------------- */

static draw_layer_transform layer_transform(float scale, float offset_x, float offset_y)
{
	draw_layer_transform tr = draw_layer_identity();
	tr.scale_x = scale;
	tr.scale_y = scale;
	tr.offset_x = offset_x;
	tr.offset_y = offset_y;
	return tr;
}

static draw_color opaque_blue(void)
{
	return rgba(0.0f, 0.0f, 1.0f, 1.0f);
}

static draw_color opaque_red(void)
{
	return rgba(1.0f, 0.0f, 0.0f, 1.0f);
}

static draw_color opaque_green(void)
{
	return rgba(0.0f, 1.0f, 0.0f, 1.0f);
}

/* Replays r's list onto a blank canvas of w by h, whole. */
static bool replay_onto(dd_test* t, recording* r, int32_t w, int32_t h, draw_test_picture* canvas, draw_stats* stats)
{
	draw_stats s;
	if (!canvas_make(t, w, h, canvas))
	{
		return false;
	}
	s = replay_whole(t, canvas, &r->list, NULL, NULL);
	if (stats != NULL)
	{
		*stats = s;
	}
	return true;
}

/* A layer's group composites at its opacity: a red square over blue at half opacity is half of each colour. */
static void layer_composites_at_its_opacity(dd_test* t)
{
	recording r;
	draw_test_picture canvas;
	draw_stats stats;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 16, 16), opaque_blue());
	draw_list_layer_push(&r.rec, 0.5f, draw_layer_identity(), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(&r.rec, rect(4, 4, 12, 12), opaque_red());
	draw_list_layer_pop(&r.rec);
	recording_end(t, &r);
	if (replay_onto(t, &r, 16, 16, &canvas, &stats))
	{
		expect_pixel(t, "a layer at half opacity leaves half of each colour beneath", &canvas, 6, 6, 127, 0, 127, 1);
		expect_pixel(t, "a layer leaves the pixels its content does not reach", &canvas, 1, 1, 255, 0, 0, 0);
		DD_EXPECT_EQ_U64(t, 1, stats.layers);
		draw_test_picture_free(&canvas);
	}
	recording_free(&r);
}

/* The group fades as one: two black squares at half alpha in a layer at half opacity leave white at 0.5 times 0.75 of
   black. A fade on each command would leave 0.25 each, or 0.4375 together, which is 143 where this is 159. */
static void layer_fades_its_group_as_one(dd_test* t)
{
	recording r;
	draw_test_picture canvas;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 8, 8), rgba(1.0f, 1.0f, 1.0f, 1.0f));
	draw_list_layer_push(&r.rec, 0.5f, draw_layer_identity(), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(&r.rec, rect(0, 0, 4, 4), rgba(0.0f, 0.0f, 0.0f, 0.5f));
	draw_list_fill_rect(&r.rec, rect(0, 0, 4, 4), rgba(0.0f, 0.0f, 0.0f, 0.5f));
	draw_list_layer_pop(&r.rec);
	recording_end(t, &r);
	if (replay_onto(t, &r, 8, 8, &canvas, NULL))
	{
		expect_pixel(t, "a layer fades its group as one, not each command apart", &canvas, 2, 2, 159, 159, 159, 2);
		draw_test_picture_free(&canvas);
	}
	recording_free(&r);
}

/* The offset moves the content: a red square at the origin lands at its offset, and nothing else moves. */
static void layer_offset_moves_its_content(dd_test* t)
{
	recording r;
	draw_test_picture canvas;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 16, 16), opaque_blue());
	draw_list_layer_push(&r.rec, 1.0f, layer_transform(1.0f, 5.0f, 3.0f), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(&r.rec, rect(0, 0, 4, 4), opaque_red());
	draw_list_layer_pop(&r.rec);
	recording_end(t, &r);
	if (replay_onto(t, &r, 16, 16, &canvas, NULL))
	{
		expect_pixel(t, "a layer's content lands at its offset", &canvas, 5, 3, 0, 0, 255, 0);
		expect_pixel(t, "a layer's content covers its whole square", &canvas, 8, 6, 0, 0, 255, 0);
		expect_pixel(t, "a layer leaves the pixels before its offset", &canvas, 4, 3, 255, 0, 0, 0);
		expect_pixel(t, "and the pixels past its square", &canvas, 9, 3, 255, 0, 0, 0);
		draw_test_picture_free(&canvas);
	}
	recording_free(&r);
}

/* A scaled layer is resampled by its sampler: a green square of three pixels, scaled twice, covers six. */
static void layer_scale_resamples_its_content(dd_test* t)
{
	recording r;
	draw_test_picture canvas;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 16, 16), opaque_blue());
	draw_list_layer_push(&r.rec, 1.0f, layer_transform(2.0f, 0.0f, 0.0f), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(&r.rec, rect(0, 0, 3, 3), opaque_green());
	draw_list_layer_pop(&r.rec);
	recording_end(t, &r);
	if (replay_onto(t, &r, 16, 16, &canvas, NULL))
	{
		expect_pixel(t, "a scaled layer covers its scaled square", &canvas, 5, 5, 0, 255, 0, 0);
		expect_pixel(t, "and no more of it", &canvas, 6, 6, 255, 0, 0, 0);
		draw_test_picture_free(&canvas);
	}
	recording_free(&r);
}

/* Layers nest, each a group of its own: half of half of red lands at a quarter, offset twice. */
static void layers_nest_as_groups(dd_test* t)
{
	recording r;
	draw_test_picture canvas;
	draw_stats stats;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 16, 4), opaque_blue());
	draw_list_layer_push(&r.rec, 0.5f, layer_transform(1.0f, 4.0f, 0.0f), DRAW_SAMPLER_POINT);
	draw_list_layer_push(&r.rec, 0.5f, layer_transform(1.0f, 4.0f, 0.0f), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(&r.rec, rect(0, 0, 4, 4), opaque_red());
	draw_list_layer_pop(&r.rec);
	draw_list_layer_pop(&r.rec);
	recording_end(t, &r);
	if (replay_onto(t, &r, 16, 4, &canvas, &stats))
	{
		expect_pixel(t, "nested layers composite a quarter of red", &canvas, 9, 2, 191, 0, 63, 2);
		expect_pixel(t, "and nothing where the inner layer does not reach", &canvas, 5, 2, 255, 0, 0, 0);
		DD_EXPECT_EQ_U64(t, 2, stats.layers);
		draw_test_picture_free(&canvas);
	}
	recording_free(&r);
}

/* A clip outside a layer clips its composite; a clip inside it clips the content alone. */
static void layer_clips_follow_their_side_of_the_edge(dd_test* t)
{
	recording outside;
	recording inside;
	draw_test_picture canvas;
	recording_begin(t, &outside);
	draw_list_clear(&outside.rec, rect(0, 0, 16, 16), opaque_blue());
	draw_list_clip_push(&outside.rec, rect(2, 2, 6, 6));
	draw_list_layer_push(&outside.rec, 1.0f, draw_layer_identity(), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(&outside.rec, rect(0, 0, 16, 16), opaque_red());
	draw_list_layer_pop(&outside.rec);
	draw_list_clip_pop(&outside.rec);
	recording_end(t, &outside);
	if (replay_onto(t, &outside, 16, 16, &canvas, NULL))
	{
		expect_pixel(t, "a clip outside a layer clips its composite", &canvas, 3, 3, 0, 0, 255, 0);
		expect_pixel(t, "and leaves what it does not reach", &canvas, 1, 1, 255, 0, 0, 0);
		draw_test_picture_free(&canvas);
	}
	recording_begin(t, &inside);
	draw_list_clear(&inside.rec, rect(0, 0, 16, 16), opaque_blue());
	draw_list_layer_push(&inside.rec, 1.0f, draw_layer_identity(), DRAW_SAMPLER_POINT);
	draw_list_clip_push(&inside.rec, rect(0, 0, 4, 4));
	draw_list_fill_rect(&inside.rec, rect(0, 0, 16, 16), opaque_red());
	draw_list_clip_pop(&inside.rec);
	draw_list_layer_pop(&inside.rec);
	recording_end(t, &inside);
	if (replay_onto(t, &inside, 16, 16, &canvas, NULL))
	{
		expect_pixel(t, "a clip inside a layer clips its content", &canvas, 2, 2, 0, 0, 255, 0);
		expect_pixel(t, "and its content outside the clip is not drawn", &canvas, 5, 5, 255, 0, 0, 0);
		draw_test_picture_free(&canvas);
	}
	recording_free(&inside);
	recording_free(&outside);
}

/* A transform with no scale places nothing: the layer's content is not drawn. */
static void layer_with_no_scale_draws_nothing(dd_test* t)
{
	recording r;
	draw_test_picture canvas;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 8, 8), opaque_blue());
	draw_list_layer_push(&r.rec, 1.0f, layer_transform(0.0f, 0.0f, 0.0f), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(&r.rec, rect(0, 0, 8, 8), opaque_red());
	draw_list_layer_pop(&r.rec);
	recording_end(t, &r);
	if (replay_onto(t, &r, 8, 8, &canvas, NULL))
	{
		expect_pixel(t, "a layer with no scale leaves the target as it was", &canvas, 4, 4, 255, 0, 0, 0);
		draw_test_picture_free(&canvas);
	}
	recording_free(&r);
}

/* Layers nest eight deep, and no deeper: a list nested past that fails to record. */
static void layers_nest_eight_deep_and_no_deeper(dd_test* t)
{
	for (int depth = 8; depth <= 9; ++depth)
	{
		recording r;
		draw_test_picture canvas;
		dd_status status;
		recording_begin(t, &r);
		for (int i = 0; i < depth; ++i)
		{
			draw_list_layer_push(&r.rec, 1.0f, draw_layer_identity(), DRAW_SAMPLER_POINT);
		}
		draw_list_fill_rect(&r.rec, rect(0, 0, 4, 4), opaque_red());
		for (int i = 0; i < depth; ++i)
		{
			draw_list_layer_pop(&r.rec);
		}
		status = draw_list_end(&r.rec);
		DD_EXPECT_STATUS(t, depth <= DRAW_LAYER_DEPTH ? DD_OK : DD_LIMIT, status);
		if (depth <= DRAW_LAYER_DEPTH && replay_onto(t, &r, 4, 4, &canvas, NULL))
		{
			expect_pixel(t, "eight nested layers draw their content", &canvas, 2, 2, 0, 0, 255, 0);
			draw_test_picture_free(&canvas);
		}
		recording_free(&r);
	}
}

/* Layers, a nested one and a clip inside it, and a fill. */
static void record_layers(dd_test* t, recording* r)
{
	recording_begin(t, r);
	draw_list_clear(&r->rec, rect(0, 0, 64, 48), opaque_blue());
	draw_list_layer_push(&r->rec, 0.7f, layer_transform(1.0f, 3.0f, 2.0f), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(&r->rec, rect(0, 0, 40, 30), rgba(1.0f, 0.0f, 0.0f, 0.6f));
	draw_list_layer_push(&r->rec, 0.5f, layer_transform(1.0f, 4.0f, 5.0f), DRAW_SAMPLER_POINT);
	draw_list_clip_push(&r->rec, rect(2, 2, 20, 20));
	draw_list_fill_ellipse(&r->rec, rect(3, 3, 25, 25), opaque_green());
	draw_list_clip_pop(&r->rec);
	draw_list_layer_pop(&r->rec);
	draw_list_fill_rect(&r->rec, rect(30, 10, 50, 28), rgba(0.0f, 0.0f, 0.0f, 0.3f));
	draw_list_layer_pop(&r->rec);
	recording_end(t, r);
}

static void layers_same_pixels_on_any_dispatch_and_bands(dd_test* t)
{
	static const uint32_t widths[4] = {1, 2, 3, 8};
	static const uint32_t rows[5] = {0, 1, 7, 64, 48};
	recording r;
	draw_test_picture reference;
	record_layers(t, &r);
	if (!replay_onto(t, &r, 64, 48, &reference, NULL))
	{
		recording_free(&r);
		return;
	}
	for (size_t i = 0; i < 4; ++i)
	{
		for (size_t j = 0; j < 5; ++j)
		{
			draw_test_picture canvas;
			replay_how how = how_plain();
			char name[96];
			if (!canvas_make(t, 64, 48, &canvas))
			{
				continue;
			}
			how.width = widths[i];
			how.order = (draw_test_order)((i + j) % 3);
			how.band_rows = rows[j];
			how.shared_pixels = 1;
			(void)replay_with(t, &canvas, &r.list, NULL, NULL, whole_rect(&canvas), how);
			(void)snprintf(name, sizeof name, "layers %" PRIu32 " wide, bands of %" PRIu32 " rows", widths[i], rows[j]);
			expect_canvas_equal(t, name, &reference, &canvas);
			draw_test_picture_free(&canvas);
		}
	}
	draw_test_picture_free(&reference);
	recording_free(&r);
}

static void layers_plain_kernels_match_the_best(dd_test* t)
{
	recording r;
	draw_test_picture best;
	draw_test_picture plain;
	replay_how how = how_plain();
	record_layers(t, &r);
	if (replay_onto(t, &r, 64, 48, &best, NULL))
	{
		if (canvas_make(t, 64, 48, &plain))
		{
			how.kernels = DRAW_KERNELS_PLAIN;
			(void)replay_with(t, &plain, &r.list, NULL, NULL, whole_rect(&plain), how);
			expect_canvas_equal(t, "layers on the plain kernels are the best set's", &best, &plain);
			draw_test_picture_free(&plain);
		}
		draw_test_picture_free(&best);
	}
	recording_free(&r);
}

/* A damage cut through layers draws what the whole frame does inside it, and leaves the rest as it was. */
static void layers_cut_by_the_damage_match_the_whole_frame(dd_test* t)
{
	static const ld_rect damages[5] = {{0, 0, 10, 10},
	                                   {20, 10, 45, 30},
	                                   {5, 30, 64, 48},
	                                   {40, 0, 41, 48},
	                                   {60, 40, 64, 48}};
	recording r;
	draw_test_picture whole;
	record_layers(t, &r);
	if (!replay_onto(t, &r, 64, 48, &whole, NULL))
	{
		recording_free(&r);
		return;
	}
	for (size_t i = 0; i < 5; ++i)
	{
		draw_test_picture outside;
		draw_test_picture actual;
		if (!sentinel_make(t, 64, 48, &outside))
		{
			continue;
		}
		if (sentinel_make(t, 64, 48, &actual))
		{
			(void)replay_with(t, &actual, &r.list, NULL, NULL, damages[i], how_plain());
			expect_region(t, "the layers inside a damage draw what the whole frame does", &whole, &outside, &actual,
			              damages[i]);
			draw_test_picture_free(&actual);
		}
		draw_test_picture_free(&outside);
	}
	draw_test_picture_free(&whole);
	recording_free(&r);
}

/* ---- Panoramas, text in a layer, the rounded stroke and an opaque target ---------------------------------------- */

static void panorama_replay_is_stable_across_damage(dd_test* t)
{
	static uint32_t stripes[128 * 64];
	static uint32_t checker[128 * 64];
	static const uint32_t colours[4] = {0x00ff0000u, 0x0000ff00u, 0x00ffff00u, 0x000000ffu};
	const float pi = 3.14159265358979f;
	draw_textures* textures = make_textures(t);
	dd_image_view view;
	draw_texture_ref ref;
	draw_texture_ref fine;
	draw_panorama_params camera;
	recording r;
	draw_test_picture full;
	draw_test_picture outside;
	draw_test_picture partial;
	replay_how how = how_plain();
	if (textures == NULL)
	{
		return;
	}
	for (size_t y = 0; y < 64; ++y)
	{
		for (size_t x = 0; x < 128; ++x)
		{
			stripes[y * 128 + x] = colours[x / 32];
			checker[y * 128 + x] = (x + y) % 2 == 0 ? 0x00ffffffu : 0u;
		}
	}
	memset(&view, 0, sizeof view);
	view.pixels = (const uint8_t*)stripes;
	view.stride = 128 * 4;
	view.width = 128;
	view.height = 64;
	view.format = DD_PIXEL_BGRA8;
	(void)DD_EXPECT_OK(t, draw_textures_put(textures, view, &ref));
	view.pixels = (const uint8_t*)checker;
	(void)DD_EXPECT_OK(t, draw_textures_put(textures, view, &fine));

	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 160, 70), opaque_blue());
	camera.yaw = -pi / 4;
	camera.pitch = 0;
	camera.tan_half_fov = 0.4f;
	camera.aspect = 1;
	camera.longitude_left = -pi;
	camera.u_scale = 1;
	camera.latitude_top = pi / 2;
	camera.v_scale = 1;
	camera.wraps = true;
	draw_list_panorama(&r.rec, ref, rect(0, 4, 40, 44), &camera, 0.5f);
	camera.yaw = -pi;
	camera.tan_half_fov = 0.001f;
	draw_list_panorama(&r.rec, ref, rect(45, 4, 85, 44), &camera, 1.0f);
	camera.yaw = 0;
	camera.tan_half_fov = 1;
	camera.longitude_left = -pi / 4;
	camera.u_scale = 5;
	camera.wraps = false;
	draw_list_clip_push(&r.rec, rect(92, 0, 135, 44));
	draw_list_panorama(&r.rec, ref, rect(90, 4, 130, 44), &camera, 1.0f);
	draw_list_clip_pop(&r.rec);
	camera.yaw = 0.06f;
	camera.pitch = 0.1f;
	camera.tan_half_fov = 2;
	camera.aspect = 1;
	camera.longitude_left = -pi;
	camera.u_scale = 1;
	camera.latitude_top = pi / 2;
	camera.v_scale = 1;
	camera.wraps = true;
	draw_list_panorama(&r.rec, fine, rect(139, 23, 140, 24), &camera, 1.0f);
	camera.aspect = 0.0f;
	draw_list_panorama(&r.rec, ref, rect(145, 0, 160, 40), &camera, 1.0f);
	recording_end(t, &r);
	if (canvas_make(t, 160, 70, &full))
	{
		(void)replay_whole(t, &full, &r.list, textures, NULL);
		expect_pixel(t, "yaw selects green, and only the command contributes alpha", &full, 20, 24, 127, 128, 0, 2);
		expect_pixel(t, "the full sphere blends across the seam", &full, 65, 24, 128, 0, 128, 3);
		expect_pixel(t, "clipped even where the texture covers the sphere", &full, 91, 24, 255, 0, 0, 0);
		expect_pixel(t, "the crop starts with the texture's first stripe", &full, 96, 24, 0, 0, 255, 4);
		expect_pixel(t, "uncovered longitude leaves the background alone", &full, 126, 24, 255, 0, 0, 0);
		expect_pixel(t, "minification uses the reduced texture", &full, 139, 23, 128, 128, 128, 2);
		expect_pixel(t, "an invalid camera draws nothing", &full, 150, 25, 255, 0, 0, 0);
		if (sentinel_make(t, 160, 70, &outside))
		{
			if (sentinel_make(t, 160, 70, &partial))
			{
				how.band_rows = 3;
				(void)replay_with(t, &partial, &r.list, textures, NULL, rect(11, 17, 127, 31), how);
				expect_region(t, "panorama segments do not move with damage or band boundaries", &full, &outside,
				              &partial, rect(11, 17, 127, 31));
				draw_test_picture_free(&partial);
			}
			draw_test_picture_free(&outside);
		}
		draw_test_picture_free(&full);
	}
	recording_free(&r);
	draw_textures_destroy(textures, t->alloc);
}

/* An upright BGRA8 picture of four opaque stripes, each a quarter of its width. */
static dd_image_view stripes_view(uint32_t* pixels, int32_t w, int32_t h)
{
	static const uint32_t colours[4] = {0xffff0000u, 0xff00ff00u, 0xffffff00u, 0xff0000ffu};
	dd_image_view view;
	for (int32_t y = 0; y < h; ++y)
	{
		for (int32_t x = 0; x < w; ++x)
		{
			pixels[(size_t)y * (size_t)w + (size_t)x] = colours[(size_t)x * 4u / (size_t)w];
		}
	}
	memset(&view, 0, sizeof view);
	view.pixels = (const uint8_t*)pixels;
	view.stride = (ptrdiff_t)w * 4;
	view.width = w;
	view.height = h;
	view.format = DD_PIXEL_BGRA8;
	return view;
}

static draw_panorama_params looking_camera(void)
{
	const float pi = 3.14159265358979f;
	draw_panorama_params camera;
	memset(&camera, 0, sizeof camera);
	camera.yaw = -pi / 4;
	camera.pitch = 0.1f;
	camera.tan_half_fov = 0.6f;
	camera.aspect = 1.5f;
	camera.longitude_left = -pi;
	camera.u_scale = 1;
	camera.latitude_top = pi / 2;
	camera.v_scale = 1;
	camera.wraps = true;
	return camera;
}

static void panorama_source_renders_what_the_list_command_draws(dd_test* t)
{
	static uint32_t stripes[160 * 80];
	const dd_image_view view = stripes_view(stripes, 160, 80);
	const draw_panorama_params camera = looking_camera();
	draw_textures* textures = make_textures(t);
	draw_texture_ref ref;
	draw_panorama_source* source = NULL;
	dd_arena scratch;
	recording r;
	draw_test_picture listed;
	draw_test_picture rendered;
	if (textures == NULL)
	{
		return;
	}
	memset(&ref, 0, sizeof ref);
	(void)DD_EXPECT_OK(t, draw_textures_put(textures, view, &ref));
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 48, 32), rgba(0.0f, 0.0f, 0.0f, 0.0f));
	draw_list_panorama(&r.rec, ref, rect(0, 0, 48, 32), &camera, 1.0f);
	recording_end(t, &r);
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (canvas_make(t, 48, 32, &listed))
	{
		/* The sentinel shows that the render writes every pixel of its target. */
		if (sentinel_make(t, 48, 32, &rendered))
		{
			(void)replay_whole(t, &listed, &r.list, textures, NULL);
			if (DD_EXPECT_OK(t, draw_panorama_source_create(view, t->alloc, &scratch, &source)))
			{
				(void)DD_EXPECT_OK(t, draw_panorama_render(source, &camera, rendered.slice));
				expect_canvas_equal(t, "a source renders the pixels the list's command draws", &listed, &rendered);
				DD_EXPECT(t, painted_bytes(&rendered) != 0);
				draw_panorama_source_destroy(source, t->alloc);
			}
			draw_test_picture_free(&rendered);
		}
		draw_test_picture_free(&listed);
	}
	dd_arena_free(&scratch);
	recording_free(&r);
	draw_textures_destroy(textures, t->alloc);
}

/* Draws list onto canvas, whole, out of scratch alone: no workers, no dispatch. */
static dd_status raster_in(draw_test_picture* canvas, const draw_list* list, const draw_textures* textures,
                           dd_arena* scratch)
{
	draw_frame frame;
	memset(&frame, 0, sizeof frame);
	frame.target = canvas->slice;
	frame.damage = whole_rect(canvas);
	frame.list = list;
	frame.textures = textures;
	frame.cpu = draw_test_cpu();
	return draw_raster(&frame, scratch, NULL);
}

/* A panorama's levels are made once, from the table's allocator, and kept with its texture: a frame's scratch too small
   for them draws it, a second frame asks the allocator for nothing, and pixels replaced are drawn, not the levels of
   the old ones. */
static void a_panorama_keeps_its_levels_with_its_texture(dd_test* t)
{
	static uint32_t pixels[1024 * 512];
	static uint8_t block[128 * 1024];
	const draw_panorama_params camera = looking_camera();
	draw_textures* textures = make_textures(t);
	dd_image_view view;
	draw_texture_ref ref;
	draw_panorama_source* source = NULL;
	dd_arena scratch;
	dd_arena render_scratch;
	recording r;
	draw_test_picture first;
	draw_test_picture again;
	draw_test_picture expected;
	uint64_t asked;
	if (textures == NULL)
	{
		return;
	}
	view = stripes_view(pixels, 1024, 512);
	memset(&ref, 0, sizeof ref);
	(void)DD_EXPECT_OK(t, draw_textures_put(textures, view, &ref));
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 48, 32), rgba(0.0f, 0.0f, 0.0f, 0.0f));
	draw_list_panorama(&r.rec, ref, rect(0, 0, 48, 32), &camera, 1.0f);
	recording_end(t, &r);
	dd_arena_init(&scratch, dd_slice_u8_make(block, sizeof block));
	dd_arena_init_growable(&render_scratch, t->alloc, 0);
	if (canvas_make(t, 48, 32, &first))
	{
		if (canvas_make(t, 48, 32, &again))
		{
			if (canvas_make(t, 48, 32, &expected))
			{
				DD_EXPECT_OK(t, raster_in(&first, &r.list, textures, &scratch));
				DD_EXPECT(t, painted_bytes(&first) != 0);
				asked = t->tally.asked;
				DD_EXPECT_OK(t, raster_in(&again, &r.list, textures, &scratch));
				DD_EXPECT_EQ_U64(t, asked, t->tally.asked);
				expect_canvas_equal(t, "the kept levels draw what the first frame drew", &first, &again);

				for (size_t i = 0; i < 1024 * 512; ++i)
				{
					pixels[i] = ~pixels[i] | 0xff000000u;
				}
				(void)DD_EXPECT_OK(t, draw_textures_replace(textures, ref, view));
				DD_EXPECT_OK(t, raster_in(&again, &r.list, textures, &scratch));
				if (DD_EXPECT_OK(t, draw_panorama_source_create(view, t->alloc, &render_scratch, &source)))
				{
					(void)DD_EXPECT_OK(t, draw_panorama_render(source, &camera, expected.slice));
					expect_canvas_equal(t, "replaced pixels are drawn from levels of their own", &expected, &again);
					draw_panorama_source_destroy(source, t->alloc);
				}
				draw_test_picture_free(&expected);
			}
			draw_test_picture_free(&again);
		}
		draw_test_picture_free(&first);
	}
	dd_arena_free(&render_scratch);
	recording_free(&r);
	draw_textures_destroy(textures, t->alloc);
}

static void panorama_source_refuses_what_it_cannot_hold(dd_test* t)
{
	static uint32_t stripes[16 * 8];
	static uint8_t block[64];
	static uint32_t target[8 * 4];
	const dd_image_view view = stripes_view(stripes, 16, 8);
	draw_panorama_params camera = looking_camera();
	draw_panorama_source* source = NULL;
	dd_image_view other = view;
	dd_image_slice slice;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	other.format = DD_PIXEL_NV12;
	DD_EXPECT_EQ_U64(t, 0, draw_panorama_source_size(other));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, draw_panorama_source_create(other, t->alloc, &scratch, &source));
	other = view;
	other.format = DD_PIXEL_GRAY8;
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, draw_panorama_source_create(other, t->alloc, &scratch, &source));
	other = view;
	other.orientation = DD_ORIENTATION_RIGHT_TOP;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_panorama_source_create(other, t->alloc, &scratch, &source));
	other = view;
	other.width = 0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_panorama_source_create(other, t->alloc, &scratch, &source));
	DD_EXPECT(t, draw_panorama_source_size(view) > sizeof block);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_panorama_source_init(dd_slice_u8_make(block, sizeof block), view, &scratch, &source));
	DD_EXPECT(t, source == NULL);
	if (DD_EXPECT_OK(t, draw_panorama_source_create(view, t->alloc, &scratch, &source)))
	{
		memset(&slice, 0, sizeof slice);
		slice.pixels = (uint8_t*)target;
		slice.stride = 8 * 4;
		slice.width = 8;
		slice.height = 4;
		slice.format = DD_PIXEL_BGRA8;
		camera.aspect = 0.0f;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_panorama_render(source, &camera, slice));
		camera = looking_camera();
		slice.format = DD_PIXEL_BGRX8;
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_panorama_render(source, &camera, slice));
		slice.format = DD_PIXEL_BGRA8;
		DD_EXPECT_OK(t, draw_panorama_render(source, &camera, slice));
		draw_panorama_source_destroy(source, t->alloc);
	}
	dd_arena_free(&scratch);
}

/* A source made, with its reductions' weights in scratch, and rendered: every allocation of it, refused, fails it. */
static dd_status panorama_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	static uint32_t stripes[160 * 80];
	static uint32_t target[24 * 16];
	const dd_image_view view = stripes_view(stripes, 160, 80);
	const draw_panorama_params camera = looking_camera();
	draw_panorama_source* source = NULL;
	dd_image_slice slice;
	dd_arena scratch;
	dd_status s;
	(void)t;
	(void)ctx;
	dd_arena_init_growable(&scratch, alloc, 64);
	s = draw_panorama_source_create(view, alloc, &scratch, &source);
	if (s == DD_OK)
	{
		memset(&slice, 0, sizeof slice);
		slice.pixels = (uint8_t*)target;
		slice.stride = 24 * 4;
		slice.width = 24;
		slice.height = 16;
		slice.format = DD_PIXEL_BGRA8;
		s = draw_panorama_render(source, &camera, slice);
		draw_panorama_source_destroy(source, alloc);
	}
	dd_arena_free(&scratch);
	return s;
}

static void panorama_sources_fail_cleanly_when_the_allocator_refuses(dd_test* t)
{
	dd_test_refuse_each(t, panorama_with, NULL);
}

/* A layer at the identity holding a fill and a layer that doubles its own fill and moves it by (4, 6). */
static void record_nested_layers(draw_recorder* rec)
{
	draw_layer_transform doubled = draw_layer_identity();
	doubled.scale_x = 2.0f;
	doubled.scale_y = 2.0f;
	doubled.offset_x = 4.0f;
	doubled.offset_y = 6.0f;
	draw_list_clear(rec, rect(0, 0, 64, 48), rgba(0.0f, 0.0f, 0.0f, 1.0f));
	draw_list_layer_push(rec, 0.5f, draw_layer_identity(), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(rec, rect(10, 10, 30, 20), rgba(1.0f, 0.0f, 0.0f, 1.0f));
	draw_list_layer_push(rec, 1.0f, doubled, DRAW_SAMPLER_BILINEAR);
	draw_list_fill_rect(rec, rect(0, 0, 5, 5), rgba(0.0f, 1.0f, 0.0f, 1.0f));
	draw_list_layer_pop(rec);
	draw_list_layer_pop(rec);
}

static void expect_same_rect(dd_test* t, const char* name, ld_rect want, ld_rect got)
{
	char words[300];
	(void)snprintf(words, sizeof words, "%s: %d,%d to %d,%d, want %d,%d to %d,%d", name, (int)got.left, (int)got.top,
	               (int)got.right, (int)got.bottom, (int)want.left, (int)want.top, (int)want.right, (int)want.bottom);
	dd_test_expect(t, memcmp(&want, &got, sizeof want) == 0, words, __FILE__, __LINE__);
}

static void layers_plan_places_each_group_as_the_rasteriser_does(dd_test* t)
{
	recording r;
	dd_arena scratch;
	draw_layer_placement_view plan;
	recording_begin(t, &r);
	record_nested_layers(&r.rec);
	recording_end(t, &r);
	dd_arena_init_growable(&scratch, t->alloc, 0);

	/* The whole frame: the outer group's bounds are its fill and the inner group's composite, (4, 6) to (14, 16); each
	   buffer is the bounds with the bicubic margin of two, and the inner's is in its own, undoubled, coordinates. */
	if (DD_EXPECT_OK(t, draw_layers_plan(&r.list, NULL, NULL, rect(0, 0, 64, 48), &scratch, &plan)) &&
	    DD_EXPECT_EQ_U64(t, 2, plan.len))
	{
		DD_EXPECT_EQ_U64(t, 1, plan.p[0].push);
		DD_EXPECT_EQ_U64(t, 0, plan.p[0].depth);
		expect_same_rect(t, "the outer composite", rect(4, 6, 30, 20), plan.p[0].dst);
		expect_same_rect(t, "the outer buffer", rect(2, 4, 32, 22), plan.p[0].buffer);
		expect_same_rect(t, "the outer bounds in its buffer", rect(2, 2, 28, 16), plan.p[0].src);
		DD_EXPECT_EQ_U64(t, 3, plan.p[1].push);
		DD_EXPECT_EQ_U64(t, 1, plan.p[1].depth);
		expect_same_rect(t, "the inner composite", rect(4, 6, 14, 16), plan.p[1].dst);
		expect_same_rect(t, "the inner buffer", rect(-2, -2, 7, 7), plan.p[1].buffer);
		expect_same_rect(t, "the inner bounds in its buffer", rect(2, 2, 7, 7), plan.p[1].src);
	}

	/* Damage over a corner: each buffer shrinks to what the damage needs, and the bounds stay where they were. */
	if (DD_EXPECT_OK(t, draw_layers_plan(&r.list, NULL, NULL, rect(0, 0, 8, 8), &scratch, &plan)) &&
	    DD_EXPECT_EQ_U64(t, 2, plan.len))
	{
		expect_same_rect(t, "the outer composite, for a corner", rect(4, 6, 30, 20), plan.p[0].dst);
		expect_same_rect(t, "the outer buffer, for a corner", rect(2, 4, 10, 10), plan.p[0].buffer);
		expect_same_rect(t, "the outer bounds, for a corner", rect(2, 2, 28, 16), plan.p[0].src);
		expect_same_rect(t, "the inner buffer, for a corner", rect(-2, -2, 5, 4), plan.p[1].buffer);
	}

	/* Damage that misses both: neither group renders anything. */
	if (DD_EXPECT_OK(t, draw_layers_plan(&r.list, NULL, NULL, rect(40, 30, 64, 48), &scratch, &plan)) &&
	    DD_EXPECT_EQ_U64(t, 2, plan.len))
	{
		expect_same_rect(t, "the outer composite, missed", rect(4, 6, 30, 20), plan.p[0].dst);
		DD_EXPECT(t, ld_rect_is_empty(plan.p[0].buffer));
		DD_EXPECT(t, ld_rect_is_empty(plan.p[1].buffer));
	}
	dd_arena_free(&scratch);
	recording_free(&r);
}

/* The nested layers recorded and planned, each from an arena of alloc's. */
static dd_status plan_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	dd_arena list_arena;
	dd_arena scratch;
	draw_list list;
	draw_recorder rec;
	draw_layer_placement_view plan;
	dd_status s;
	(void)t;
	(void)ctx;
	dd_arena_init_growable(&list_arena, alloc, 64);
	dd_arena_init_growable(&scratch, alloc, 64);
	memset(&list, 0, sizeof list);
	rec = draw_list_begin(&list, &list_arena);
	record_nested_layers(&rec);
	s = draw_list_end(&rec);
	if (s == DD_OK)
	{
		s = draw_layers_plan(&list, NULL, NULL, rect(0, 0, 64, 48), &scratch, &plan);
	}
	dd_arena_free(&scratch);
	dd_arena_free(&list_arena);
	return s;
}

static void layers_plan_fails_cleanly_when_its_scratch_is_refused(dd_test* t)
{
	dd_test_refuse_each(t, plan_with, NULL);
}

static int largest_difference(const draw_test_picture* a, const draw_test_picture* b)
{
	int worst = 0;
	for (int32_t y = 0; y < a->slice.height; ++y)
	{
		for (int32_t x = 0; x < a->slice.width * 4; ++x)
		{
			const int d = abs((int)a->slice.pixels[(ptrdiff_t)y * a->slice.stride + x] -
			                  (int)b->slice.pixels[(ptrdiff_t)y * b->slice.stride + x]);
			worst = d > worst ? d : worst;
		}
	}
	return worst;
}

/* Text in a layer is drawn into the layer's group: drawn in a layer at an offset, it lands where text drawn at that
   offset does, to the rounding of a second composite. */
static void text_in_a_layer_lands_where_text_at_its_offset_does(dd_test* t)
{
	text_fixture f;
	recording layered;
	recording direct;
	draw_test_picture got;
	draw_test_picture want;
	draw_test_picture blank;
	const draw_text_layout* layout;
	const draw_color background_colour = rgba(1.0f, 1.0f, 1.0f, 1.0f);
	const draw_color colour = rgba(0.1f, 0.1f, 0.6f, 1.0f);
	text_fixture_make(t, &f);
	layout = f.ok ? layout_of(t, &f, DRAW_TEXT_MULTILINE, "Layer text", 120) : NULL;
	if (layout == NULL)
	{
		text_fixture_free(t, &f);
		return;
	}
	recording_begin(t, &layered);
	draw_list_clear(&layered.rec, rect(0, 0, 160, 70), background_colour);
	draw_list_layer_push(&layered.rec, 1.0f, layer_transform(1.0f, 6.0f, 3.0f), DRAW_SAMPLER_POINT);
	draw_list_text(&layered.rec, layout, draw_test_point(4, 4), colour, no_highlights());
	draw_list_layer_pop(&layered.rec);
	recording_end(t, &layered);
	recording_begin(t, &direct);
	draw_list_clear(&direct.rec, rect(0, 0, 160, 70), background_colour);
	draw_list_text(&direct.rec, layout, draw_test_point(10, 7), colour, no_highlights());
	recording_end(t, &direct);
	if (canvas_make(t, 160, 70, &got) && canvas_make(t, 160, 70, &want) && canvas_make(t, 160, 70, &blank))
	{
		memset(blank.memory.p, 255, blank.memory.len);
		(void)replay_with(t, &got, &layered.list, NULL, f.atlas, rect(0, 0, 160, 70), how_plain());
		(void)replay_with(t, &want, &direct.list, NULL, f.atlas, rect(0, 0, 160, 70), how_plain());
		DD_EXPECT(t, largest_difference(&want, &blank) > 100);
		DD_EXPECT(t, largest_difference(&got, &want) <= 3);
		draw_test_picture_free(&blank);
	}
	draw_test_picture_free(&want);
	draw_test_picture_free(&got);
	recording_free(&direct);
	recording_free(&layered);
	text_fixture_free(t, &f);
}

/* The list's rounded stroke draws as its primitive does, clipped to the damage. */
static void rounded_stroke_draws_as_its_primitive(dd_test* t)
{
	recording r;
	draw_test_picture actual;
	draw_test_picture expected;
	dd_arena scratch;
	draw_painter painter;
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 64, 48), opaque_blue());
	draw_list_stroke_rounded_rect(&r.rec, rect(5, 4, 58, 42), 9, 2.5f, rgba(1.0f, 0.9f, 0.2f, 0.8f));
	recording_end(t, &r);
	if (canvas_make(t, 64, 48, &actual) && canvas_make(t, 64, 48, &expected))
	{
		(void)replay_whole(t, &actual, &r.list, NULL, NULL);
		memset(&painter, 0, sizeof painter);
		dd_arena_init_growable(&scratch, t->alloc, 0);
		painter.canvas = draw_canvas_of(expected.slice);
		painter.clip = rect(0, 0, 64, 48);
		painter.k = draw_kernels_plain();
		painter.scratch = &scratch;
		draw_paint_clear(&painter, rect(0, 0, 64, 48), opaque_blue());
		draw_paint_stroke_rounded_rect(&painter, rect(5, 4, 58, 42), 9, 2.5f, rgba(1.0f, 0.9f, 0.2f, 0.8f));
		dd_arena_free(&scratch);
		expect_canvas_equal(t, "the rounded stroke", &expected, &actual);
		draw_test_picture_free(&expected);
	}
	draw_test_picture_free(&actual);
	recording_free(&r);
}

/* A BGRX8 target is opaque: every pixel the frame draws has its fourth byte 255, whatever the colours' alpha. */
static void an_opaque_target_is_written_opaque(dd_test* t)
{
	recording r;
	draw_test_picture canvas;
	bool opaque = true;
	recording_begin(t, &r);
	draw_list_fill_rect(&r.rec, rect(0, 0, 16, 8), rgba(0.2f, 0.4f, 0.6f, 0.5f));
	draw_list_fill_ellipse(&r.rec, rect(2, 2, 14, 8), rgba(1.0f, 0.0f, 0.0f, 0.3f));
	recording_end(t, &r);
	if (draw_test_picture_make(t, DD_PIXEL_BGRX8, 16, 8, &canvas))
	{
		(void)replay_whole(t, &canvas, &r.list, NULL, NULL);
		for (int32_t y = 0; y < 8; ++y)
		{
			for (int32_t x = 0; x < 16; ++x)
			{
				opaque = opaque && (draw_test_pixel(view_of(&canvas), x, y) >> 24) == 0xffu;
			}
		}
		DD_EXPECT(t, opaque);
		draw_test_picture_free(&canvas);
	}
	recording_free(&r);
}

/* A very wide target whose row stride exceeds DRAW_RASTER_BAND_BYTES clamps band rows instead of dividing by zero;
   draw_layers_plan validates its inputs and skips zero-opacity layers consistently with software replay. */
static void wide_band_clamps_and_plan_validates_inputs(dd_test* t)
{
	recording r;
	draw_test_picture wide;
	replay_how how = how_plain();
	replay_result result;
	dd_arena plan_scratch;
	draw_layer_placement_view plan;
	const int32_t width = 70000;
	const int32_t height = 4;

	/* Wide canvas: stride 280000 > 262144 (DRAW_RASTER_BAND_BYTES) exercises cached == 0 clamping. */
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, width, height), opaque_blue());
	draw_list_fill_rect(&r.rec, rect(0, 0, width, height), rgba(1.0f, 0.0f, 0.0f, 1.0f));
	recording_end(t, &r);
	if (draw_test_picture_make(t, DD_PIXEL_BGRX8, width, height, &wide))
	{
		how.band_rows = 0;
		result = replay_with(t, &wide, &r.list, NULL, NULL, rect(0, 0, width, height), how);
		DD_EXPECT_EQ_U64(t, 1, result.stats.bands);
		DD_EXPECT_EQ_U64(t, 0xffff0000u, draw_test_pixel(view_of(&wide), 0, 0));
		DD_EXPECT_EQ_U64(t, 0xffff0000u, draw_test_pixel(view_of(&wide), width - 1, height - 1));
		draw_test_picture_free(&wide);
	}
	recording_free(&r);

	/* draw_layers_plan input validation and zero-opacity layer skipping. */
	dd_arena_init_growable(&plan_scratch, t->alloc, 0);
	memset(&plan, 0, sizeof plan);
	recording_begin(t, &r);
	draw_list_clear(&r.rec, rect(0, 0, 32, 32), opaque_blue());
	draw_list_layer_push(&r.rec, 0.0f, draw_layer_identity(), DRAW_SAMPLER_POINT);
	draw_list_fill_rect(&r.rec, rect(4, 4, 24, 24), rgba(1.0f, 0.0f, 0.0f, 1.0f));
	draw_list_layer_pop(&r.rec);
	recording_end(t, &r);

	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_layers_plan(NULL, NULL, NULL, rect(0, 0, 32, 32), &plan_scratch, &plan));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_layers_plan(&r.list, NULL, NULL, rect(0, 0, 32, 32), NULL, &plan));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_layers_plan(&r.list, NULL, NULL, rect(0, 0, 32, 32), &plan_scratch, NULL));
	DD_EXPECT_OK(t, draw_layers_plan(&r.list, NULL, NULL, rect(0, 0, 32, 32), &plan_scratch, &plan));
	DD_EXPECT_EQ_U64(t, 1, plan.len);
	DD_EXPECT(t, ld_rect_is_empty(plan.p[0].buffer));
	{
		draw_test_picture canvas;
		if (canvas_make(t, 32, 32, &canvas))
		{
			const draw_stats stats = replay_whole(t, &canvas, &r.list, NULL, NULL);
			DD_EXPECT_EQ_U64(t, 0, stats.layers);
			DD_EXPECT_EQ_U64(t, 0xff0000ffu, draw_test_pixel(view_of(&canvas), 10, 10));
			draw_test_picture_free(&canvas);
		}
	}
	r.list.failed = true;
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, draw_layers_plan(&r.list, NULL, NULL, rect(0, 0, 32, 32), &plan_scratch, &plan));
	recording_free(&r);
	dd_arena_free(&plan_scratch);
}

static const dd_test_case raster_cases[] = {
	{"same_pixels_on_any_dispatch_and_bands", same_pixels_on_any_dispatch_and_bands},
	{"no_dispatch_runs_in_order", no_dispatch_runs_in_order},
	{"small_damage_stays_on_the_calling_thread", small_damage_stays_on_the_calling_thread},
	{"kernels_do_not_change_a_pixel", kernels_do_not_change_a_pixel},
	{"damage_repaints_its_rect_only", damage_repaints_its_rect_only},
	{"stats_count_the_work", stats_count_the_work},
	{"clip_group_skipping_changes_nothing", clip_group_skipping_changes_nothing},
	{"binning_scales_past_its_bin_caps", binning_scales_past_its_bin_caps},
	{"text_matches_quads_drawn_by_hand", text_matches_quads_drawn_by_hand},
	{"text_cut_by_the_damage_matches_the_whole_frame", text_cut_by_the_damage_matches_the_whole_frame},
	{"text_the_damage_misses_is_not_drawn", text_the_damage_misses_is_not_drawn},
	{"text_far_from_the_damage_is_never_resolved", text_far_from_the_damage_is_never_resolved},
	{"glyphs_a_full_atlas_leaves_out_are_counted", glyphs_a_full_atlas_leaves_out_are_counted},
	{"planar_chroma_is_sited_in_software", planar_chroma_is_sited_in_software},
	{"images_from_the_table", images_from_the_table},
	{"refuses_bad_frames", refuses_bad_frames},
	{"scratch_is_restored_and_refusal_fails_the_frame", scratch_is_restored_and_refusal_fails_the_frame},
	{"frames_fail_cleanly_when_their_arenas_are_refused", frames_fail_cleanly_when_their_arenas_are_refused},
	{"a_steady_frame_allocates_nothing", a_steady_frame_allocates_nothing},
	{"a_steady_frame_past_its_chunks_allocates_once", a_steady_frame_past_its_chunks_allocates_once},
	{"layer_composites_at_its_opacity", layer_composites_at_its_opacity},
	{"layer_fades_its_group_as_one", layer_fades_its_group_as_one},
	{"layer_offset_moves_its_content", layer_offset_moves_its_content},
	{"layer_scale_resamples_its_content", layer_scale_resamples_its_content},
	{"layers_nest_as_groups", layers_nest_as_groups},
	{"layer_clips_follow_their_side_of_the_edge", layer_clips_follow_their_side_of_the_edge},
	{"layer_with_no_scale_draws_nothing", layer_with_no_scale_draws_nothing},
	{"layers_nest_eight_deep_and_no_deeper", layers_nest_eight_deep_and_no_deeper},
	{"layers_same_pixels_on_any_dispatch_and_bands", layers_same_pixels_on_any_dispatch_and_bands},
	{"layers_plain_kernels_match_the_best", layers_plain_kernels_match_the_best},
	{"layers_cut_by_the_damage_match_the_whole_frame", layers_cut_by_the_damage_match_the_whole_frame},
	{"panorama_replay_is_stable_across_damage", panorama_replay_is_stable_across_damage},
	{"panorama_source_renders_what_the_list_command_draws", panorama_source_renders_what_the_list_command_draws},
	{"a_panorama_keeps_its_levels_with_its_texture", a_panorama_keeps_its_levels_with_its_texture},
	{"panorama_source_refuses_what_it_cannot_hold", panorama_source_refuses_what_it_cannot_hold},
	{"panorama_sources_fail_cleanly_when_the_allocator_refuses",
     panorama_sources_fail_cleanly_when_the_allocator_refuses},
	{"layers_plan_places_each_group_as_the_rasteriser_does", layers_plan_places_each_group_as_the_rasteriser_does},
	{"layers_plan_fails_cleanly_when_its_scratch_is_refused", layers_plan_fails_cleanly_when_its_scratch_is_refused},
	{"text_in_a_layer_lands_where_text_at_its_offset_does", text_in_a_layer_lands_where_text_at_its_offset_does},
	{"rounded_stroke_draws_as_its_primitive", rounded_stroke_draws_as_its_primitive},
	{"an_opaque_target_is_written_opaque", an_opaque_target_is_written_opaque},
	{"wide_band_clamps_and_plan_validates_inputs", wide_band_clamps_and_plan_validates_inputs},
};

const dd_test_suite draw_raster_suite = {"draw.raster", raster_cases, sizeof raster_cases / sizeof raster_cases[0]};

static const dd_test_case raster_golden_cases[] = {
	{"fills", golden_fills},
	{"rounded", golden_rounded},
	{"borders", golden_borders},
	{"lines", golden_lines},
	{"polylines", golden_polylines},
	{"ellipses", golden_ellipses},
	{"polygons", golden_polygons},
	{"clips", golden_clips},
	{"images", golden_images},
	{"whole_scene", golden_whole_scene},
	{"visualiser", golden_visualiser},
	{"shadow", primitive_shadow},
	{"bar", primitive_bar},
	{"triangle", primitive_triangle},
};

const dd_test_suite draw_raster_golden_suite = {"golden.draw.raster", raster_golden_cases,
                                                sizeof raster_golden_cases / sizeof raster_golden_cases[0]};

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the suites of grade: the colour controls, the tone curve and the per-pixel grade, held by hand to what they
// mean - an identity leaves a picture alone, no saturation is grey, controls past their range are held to it - and, in
// the golden suite, to the digests and pictures an earlier implementation's colour adjustment, grading, darkening and
// lightening made of the same controls and pixels, drawn from the same seeds: the tones and graded pixels, which pass
// through the C library's mathematics, to those made with this system's library.

#include "draw_tests.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct grade_lcg
{
	uint32_t state;
} grade_lcg;

static uint8_t lcg_byte(grade_lcg* g)
{
	g->state = g->state * 1664525u + 1013904223u;
	return (uint8_t)(g->state >> 24);
}

/* A float from 0 up to, not including, 1. */
static float lcg_unit(grade_lcg* g)
{
	uint32_t w = 0;
	for (int i = 0; i < 3; ++i)
	{
		w = (w << 8) | lcg_byte(g);
	}
	return (float)w / 16777216.0f;
}

/* A packed colour from four draws of the generator, in their order. */
static uint32_t lcg_colour(grade_lcg* g)
{
	uint32_t colour = lcg_byte(g);
	colour |= (uint32_t)lcg_byte(g) << 8;
	colour |= (uint32_t)lcg_byte(g) << 16;
	colour |= (uint32_t)lcg_byte(g) << 24;
	return colour;
}

enum
{
	GRADE_SETTINGS = 6
};

/* Controls across their range, with values past it, which draw_grade_set holds to it: vibrance, saturation, darks,
   midtones, lights, contrast, brightness, temperature and tint. */
static const double settings[GRADE_SETTINGS][9] = {
	{0, 0, 0, 0, 0, 0, 0, 0, 0},     {0.6, 0.3, -0.4, 0.2, 0.5, 0.7, -0.3, 0.4, -0.2},
	{1, -1, 1, -1, 1, -1, 1, -1, 1}, {3.0, -7.0, 0.25, -0.75, 1.5, 0.9, -2.0, 0.05, 0.99},
	{0, 0, 0, 0, 0, 1, 0, 0, 0},     {-0.2, 0.9, -0.9, 0.9, -0.9, 0.3, 0.8, -0.8, 0.6},
};

static void grade_from(draw_grade* g, const double* c)
{
	draw_grade_set(g, c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8]);
}

static uint64_t digest_f32(uint64_t digest, float v)
{
	uint8_t bytes[4];
	memcpy(bytes, &v, sizeof bytes);
	return draw_test_digest(digest, dd_view_u8_make(bytes, sizeof bytes));
}

static uint64_t digest_f64(uint64_t digest, double v)
{
	uint8_t bytes[8];
	memcpy(bytes, &v, sizeof bytes);
	return draw_test_digest(digest, dd_view_u8_make(bytes, sizeof bytes));
}

static uint64_t digest_u32(uint64_t digest, uint32_t v)
{
	uint8_t bytes[4];
	bytes[0] = (uint8_t)(v & 0xffu);
	bytes[1] = (uint8_t)(v >> 8 & 0xffu);
	bytes[2] = (uint8_t)(v >> 16 & 0xffu);
	bytes[3] = (uint8_t)(v >> 24 & 0xffu);
	return draw_test_digest(digest, dd_view_u8_make(bytes, sizeof bytes));
}

/* The tone of x = i / 1000 for i from first to last. */
static uint64_t tone_digest(const draw_grade* g, int first, int last)
{
	uint64_t digest = draw_test_digest_start();
	for (int i = first; i <= last; ++i)
	{
		digest = digest_f64(digest, draw_grade_tone(g, (double)i / 1000.0));
	}
	return digest;
}

/* A transform's curve, then its saturation, vibrance and gains. */
static uint64_t transform_digest(const draw_transform* t)
{
	uint64_t digest = draw_test_digest_start();
	for (int i = 0; i < DRAW_TRANSFORM_CURVE_LEN; ++i)
	{
		digest = digest_f32(digest, t->curve[i]);
	}
	digest = digest_f32(digest, t->saturation);
	digest = digest_f32(digest, t->vibrance);
	digest = digest_f32(digest, t->red_gain);
	digest = digest_f32(digest, t->green_gain);
	return digest_f32(digest, t->blue_gain);
}

/* ---- By hand ------------------------------------------------------------------------------------------------ */

/* The identity's curve is x itself, held to 0 to 1. */
static void identity_tone_is_x(dd_test* t)
{
	static draw_grade g;
	double worst = 0.0;
	draw_grade_identity(&g);
	for (int i = 0; i <= 1000; ++i)
	{
		const double x = (double)i / 1000.0;
		const double d = fabs(draw_grade_tone(&g, x) - x);
		worst = d > worst ? d : worst;
	}
	DD_EXPECT_NEAR(t, 0.0, worst, 1e-12);
	DD_EXPECT(t, draw_grade_tone(&g, 0.0) == 0.0);
	DD_EXPECT(t, draw_grade_tone(&g, 1.0) == 1.0);
	DD_EXPECT(t, draw_grade_tone(&g, -0.05) == 0.0);
	DD_EXPECT(t, draw_grade_tone(&g, 1.05) == 1.0);
	DD_EXPECT(t, g.saturation == 1.0 && g.vibrance == 0.0 && g.red_gain == 1.0 && g.green_gain == 1.0 &&
	                 g.blue_gain == 1.0);
}

/* Controls of zero leave a picture alone: an identity curve and unit gains, to rounding. */
static void zero_controls_are_an_identity(dd_test* t)
{
	static draw_grade g;
	double worst = 0.0;
	grade_from(&g, settings[0]);
	for (int i = 0; i <= 1000; ++i)
	{
		const double x = (double)i / 1000.0;
		const double d = fabs(draw_grade_tone(&g, x) - x);
		worst = d > worst ? d : worst;
	}
	DD_EXPECT_NEAR(t, 0.0, worst, 1e-9);
	DD_EXPECT_NEAR(t, 1.0, g.saturation, 1e-12);
	DD_EXPECT_NEAR(t, 0.0, g.vibrance, 1e-12);
	DD_EXPECT_NEAR(t, 1.0, g.red_gain, 1e-12);
	DD_EXPECT_NEAR(t, 1.0, g.green_gain, 1e-12);
	DD_EXPECT_NEAR(t, 1.0, g.blue_gain, 1e-12);
}

/* Controls past their range are held to it, so they grade as the ends do. */
static void controls_past_their_range_are_held(dd_test* t)
{
	static const double past[9] = {3.0, -7.0, 0.25, -0.75, 1.5, 0.9, -2.0, 0.05, 0.99};
	static const double held[9] = {1.0, -1.0, 0.25, -0.75, 1.0, 0.9, -1.0, 0.05, 0.99};
	static draw_grade a;
	static draw_grade b;
	grade_from(&a, past);
	grade_from(&b, held);
	DD_EXPECT(t, memcmp(a.curve, b.curve, sizeof a.curve) == 0);
	DD_EXPECT(t, a.saturation == b.saturation && a.vibrance == b.vibrance && a.red_gain == b.red_gain &&
	                 a.green_gain == b.green_gain && a.blue_gain == b.blue_gain);
	/* Saturation -1 is none; temperature keeps a neutral's luma. */
	DD_EXPECT(t, a.saturation == 0.0);
	DD_EXPECT_NEAR(t, 1.0, 0.2126 * a.red_gain + 0.7152 * a.green_gain + 0.0722 * a.blue_gain, 1e-12);
	/* Every curve stays inside 0 to 1. */
	for (int k = 0; k < GRADE_SETTINGS; ++k)
	{
		static draw_grade g;
		bool inside = true;
		grade_from(&g, settings[k]);
		for (int i = 0; i < DRAW_GRADE_CURVE_LEN; ++i)
		{
			inside = inside && g.curve[i] >= 0.0 && g.curve[i] <= 1.0;
		}
		DD_EXPECT(t, inside);
	}
}

/* A grade's transform samples its curve and carries its controls, and leaves the perspective as it was. */
static void transform_samples_the_curve(dd_test* t)
{
	static draw_grade g;
	draw_transform tr;
	bool sampled = true;
	grade_from(&g, settings[1]);
	draw_transform_identity(&tr);
	tr.has_perspective = true;
	tr.perspective_horizontal = 0.25f;
	DD_EXPECT(t, !tr.has_color_changes);
	draw_grade_transform(&g, &tr);
	for (int i = 0; i < DRAW_TRANSFORM_CURVE_LEN; ++i)
	{
		sampled = sampled &&
		          tr.curve[i] == (float)draw_grade_tone(&g, (double)i / (double)(DRAW_TRANSFORM_CURVE_LEN - 1));
	}
	DD_EXPECT(t, sampled);
	DD_EXPECT(t, tr.has_color_changes && tr.has_perspective && tr.perspective_horizontal == 0.25f);
	DD_EXPECT(t, tr.saturation == (float)g.saturation && tr.vibrance == (float)g.vibrance &&
	                 tr.red_gain == (float)g.red_gain && tr.green_gain == (float)g.green_gain &&
	                 tr.blue_gain == (float)g.blue_gain);
	DD_EXPECT(t, draw_transform_has_changes(&tr));
}

/* Black stays black under a grade whose curve starts at zero; past white is white; a grey stays grey; no saturation is
   grey. */
static void pixels_grade_by_hand(dd_test* t)
{
	static const int starts_at_zero[3] = {0, 1, 4};
	static draw_grade g;
	draw_transform identity;
	draw_transform flat;
	float r = 0.0f;
	float gr = 0.0f;
	float b = 0.0f;
	double rd = 0.0;
	double gd = 0.0;
	double bd = 0.0;
	draw_transform_identity(&identity);
	for (size_t i = 0; i < 3; ++i)
	{
		draw_transform tr;
		grade_from(&g, settings[starts_at_zero[i]]);
		draw_transform_identity(&tr);
		draw_grade_transform(&g, &tr);
		DD_EXPECT(t, g.curve[0] == 0.0);
		r = gr = b = 0.0f;
		draw_grade_pixel(&r, &gr, &b, &tr);
		DD_EXPECT(t, r == 0.0f && gr == 0.0f && b == 0.0f);
		rd = gd = bd = 0.0;
		draw_grade_pixel_d(&rd, &gd, &bd, &g);
		DD_EXPECT(t, rd == 0.0 && gd == 0.0 && bd == 0.0);
	}
	r = gr = b = 2.0f;
	draw_grade_pixel(&r, &gr, &b, &identity);
	DD_EXPECT(t, r == 1.0f && gr == 1.0f && b == 1.0f);
	r = gr = b = 0.5f;
	draw_grade_pixel(&r, &gr, &b, &identity);
	DD_EXPECT(t, r == gr && gr == b);
	DD_EXPECT_NEAR(t, 0.5, (double)r, 1e-3);

	grade_from(&g, settings[2]);
	draw_transform_identity(&flat);
	draw_grade_transform(&g, &flat);
	r = 0.9f;
	gr = 0.2f;
	b = 0.1f;
	draw_grade_pixel(&r, &gr, &b, &flat);
	DD_EXPECT(t, r == gr && gr == b);
	rd = 0.9;
	gd = 0.2;
	bd = 0.1;
	draw_grade_pixel_d(&rd, &gd, &bd, &g);
	DD_EXPECT(t, rd == gd && gd == bd);
}

/* The identity leaves a picture's pixels as they were, to rounding; the fourth channel is copied; a grade in place is
   the grade into another picture. */
static void pictures_grade_in_place_and_apart(dd_test* t)
{
	static draw_grade identity;
	static draw_grade g;
	draw_test_picture source;
	draw_test_picture out;
	draw_test_picture wide;
	draw_test_picture wide_out;
	bool near = true;
	draw_grade_identity(&identity);
	grade_from(&g, settings[1]);
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 13, 6, &source) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 13, 6, &out) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBA16, 5, 3, &wide) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBA16, 5, 3, &wide_out))
	{
		return;
	}
	draw_test_fill_random(source.slice, 9);
	DD_EXPECT_OK(t, draw_grade_apply(&identity, draw_test_picture_view(&source), out.slice));
	for (int32_t y = 0; y < 6; ++y)
	{
		for (int32_t x = 0; x < 13; ++x)
		{
			const uint32_t a = draw_test_pixel(draw_test_picture_view(&source), x, y);
			const uint32_t b = draw_test_pixel(draw_test_picture_view(&out), x, y);
			for (int c = 0; c < 24; c += 8)
			{
				const int32_t d = (int32_t)(a >> c & 0xffu) - (int32_t)(b >> c & 0xffu);
				near = near && d >= -1 && d <= 1;
			}
			near = near && (a >> 24) == (b >> 24);
		}
	}
	DD_EXPECT(t, near);
	DD_EXPECT_OK(t, draw_grade_apply(&g, draw_test_picture_view(&source), out.slice));
	DD_EXPECT_OK(t, draw_grade_apply(&g, draw_test_picture_view(&source), source.slice));
	DD_EXPECT(t, draw_test_same_pixels(draw_test_picture_view(&out), draw_test_picture_view(&source)));

	draw_test_fill_random(wide.slice, 10);
	DD_EXPECT_OK(t, draw_grade_apply(&g, draw_test_picture_view(&wide), wide_out.slice));
	DD_EXPECT_EQ_U64(t, draw_test_wide(draw_test_picture_view(&wide), 2, 1, 3),
	                 draw_test_wide(draw_test_picture_view(&wide_out), 2, 1, 3));
	DD_EXPECT_OK(t, draw_grade_apply(&g, draw_test_picture_view(&wide), wide.slice));
	DD_EXPECT(t, draw_test_same_pixels(draw_test_picture_view(&wide_out), draw_test_picture_view(&wide)));
	draw_test_picture_free(&wide_out);
	draw_test_picture_free(&wide);
	draw_test_picture_free(&out);
	draw_test_picture_free(&source);
}

static void refuse_planar_and_grey_pictures_and_mismatched_destinations(dd_test* t)
{
	static draw_grade g;
	static uint8_t pixels[64 * 4];
	static uint8_t dst_bytes[64 * 4];
	dd_image_view view;
	dd_image_slice dst;
	grade_from(&g, settings[1]);
	memset(pixels, 0x40, sizeof pixels);
	memset(&view, 0, sizeof view);
	view.pixels = pixels;
	view.stride = 16;
	view.width = 4;
	view.height = 4;
	view.format = DD_PIXEL_BGRX8;
	memset(&dst, 0, sizeof dst);
	dst.pixels = dst_bytes;
	dst.stride = 16;
	dst.width = 4;
	dst.height = 4;
	dst.format = DD_PIXEL_BGRX8;
	DD_EXPECT_OK(t, draw_grade_apply(&g, view, dst));
	view.format = DD_PIXEL_GRAY8;
	dst.format = DD_PIXEL_GRAY8;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_grade_apply(&g, view, dst));
	view.format = DD_PIXEL_NV12;
	dst.format = DD_PIXEL_NV12;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_grade_apply(&g, view, dst));
	view.format = DD_PIXEL_BGRX8;
	dst.format = DD_PIXEL_BGRA8;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_grade_apply(&g, view, dst));
	dst.format = DD_PIXEL_BGRX8;
	dst.height = 3;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_grade_apply(&g, view, dst));
	dst.height = 4;
	dst.stride = 8;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_grade_apply(&g, view, dst));
	dst.stride = 16;
	view.pixels = NULL;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_grade_apply(&g, view, dst));
}

/* Darkening and lightening by hand: none leaves a colour; a whole fraction darkens to black and doubles a lightened
   channel, held to a byte; the alpha keeps its byte. */
static void darken_and_lighten_by_hand(dd_test* t)
{
	const draw_color c = draw_color_from_color32(0x80336699u);
	const draw_color dark = draw_color_darken(c, 1.0f);
	const draw_color light = draw_color_lighten(c, 1.0f);
	DD_EXPECT_EQ_U64(t, 0x80336699u, draw_color32_darken(0x80336699u, 0.0f));
	DD_EXPECT_EQ_U64(t, 0x80336699u, draw_color32_lighten(0x80336699u, 0.0f));
	DD_EXPECT_EQ_U64(t, 0x80000000u, draw_color32_darken(0x80336699u, 1.0f));
	DD_EXPECT_EQ_U64(t, 0x8066ccffu, draw_color32_lighten(0x80336699u, 1.0f));
	DD_EXPECT(t, dark.r == 0.0f && dark.g == 0.0f && dark.b == 0.0f);
	DD_EXPECT(t, light.r == 1.0f);
	DD_EXPECT_NEAR(t, 0.8, (double)light.g, 1e-6);
	DD_EXPECT_NEAR(t, 0.4, (double)light.b, 1e-6);
	DD_EXPECT_NEAR(t, 128.0 / 255.0, (double)dark.a, 1e-6);
	DD_EXPECT_EQ_U64(t, 0x80336699u, draw_color_to_color32(c));
}

/* ---- Against an earlier implementation's grading -------------------------------------------------------------- */

/* The digest file of what an earlier implementation's grading made through this system's C library, or null, with the
   test skipped, where none was made with it: values that pass through the library's tanh, exp, exp2 and atan2 at full
   precision differ in their last bits from one library to another, so each library has a golden of its own. */
static const char* libm_digest(dd_test* t)
{
	const char* file = draw_test_libm_digest();
	if (file == NULL)
	{
		dd_test_skip(t, "no golden of the grading was made with this system's C library, whose tanh, exp, exp2 and "
		                "atan2 round their last bits their own way");
	}
	return file;
}

static void identity_as_color_adjust_starts(dd_test* t)
{
	static draw_grade g;
	draw_transform tr;
	draw_grade_identity(&g);
	draw_transform_identity(&tr);
	draw_grade_transform(&g, &tr);
	draw_test_expect_golden_digest(t, "grade.digest", "identity.tone", tone_digest(&g, -50, 1050));
	draw_test_expect_golden_digest(t, "grade.digest", "identity.transform", transform_digest(&tr));
}

/* Each setting's transform: its curve sampled, and its saturation, vibrance and gains. */
static void curve_and_controls_as_color_params_sets_them(dd_test* t)
{
	for (int k = 0; k < GRADE_SETTINGS; ++k)
	{
		static draw_grade g;
		draw_transform tr;
		char name[64];
		grade_from(&g, settings[k]);
		draw_transform_identity(&tr);
		draw_grade_transform(&g, &tr);
		(void)snprintf(name, sizeof name, "setting%d.transform", k);
		draw_test_expect_golden_digest(t, "grade.digest", name, transform_digest(&tr));
	}
}

/* Each setting's tone curve at full precision, through the C library's mathematics. */
static void tones_as_color_adjust_computes_them(dd_test* t)
{
	const char* file = libm_digest(t);
	if (file == NULL)
	{
		return;
	}
	for (int k = 0; k < GRADE_SETTINGS; ++k)
	{
		static draw_grade g;
		char name[64];
		grade_from(&g, settings[k]);
		(void)snprintf(name, sizeof name, "setting%d.tone", k);
		draw_test_expect_golden_digest(t, file, name, tone_digest(&g, -500, 1500));
	}
}

/* The pictures color_adjust graded: 13 by 6 in each format for each setting, from one generator. */
static void pictures_as_color_adjust_applies(dd_test* t)
{
	static const dd_pixel_format formats[4] = {DD_PIXEL_BGRX8, DD_PIXEL_BGRA8, DD_PIXEL_RGBX16, DD_PIXEL_RGBA16};
	grade_lcg gen = {9};
	for (int k = 0; k < GRADE_SETTINGS; ++k)
	{
		static draw_grade g;
		grade_from(&g, settings[k]);
		for (size_t f = 0; f < 4; ++f)
		{
			draw_test_picture source;
			draw_test_picture out;
			char label[96];
			const size_t row = 13 * draw_pixel_size(formats[f]);
			if (!draw_test_picture_make(t, formats[f], 13, 6, &source) ||
			    !draw_test_picture_make(t, formats[f], 13, 6, &out))
			{
				draw_test_picture_free(&source);
				continue;
			}
			for (int32_t y = 0; y < 6; ++y)
			{
				for (size_t i = 0; i < row; ++i)
				{
					source.slice.pixels[(ptrdiff_t)y * source.slice.stride + (ptrdiff_t)i] = lcg_byte(&gen);
				}
			}
			DD_EXPECT_OK(t, draw_grade_apply(&g, draw_test_picture_view(&source), out.slice));
			if (k == 0)
			{
				(void)snprintf(label, sizeof label, "and grades format %d as core does", (int)formats[f]);
			}
			else
			{
				(void)snprintf(label, sizeof label, "and grades format %d as core does %d", (int)formats[f], k + 1);
			}
			draw_test_expect_golden(t, "grade", label, draw_test_picture_view(&out));
			draw_test_picture_free(&out);
			draw_test_picture_free(&source);
		}
	}
}

/* The per-pixel grade on random RGB, some of it past the cube, as grade_color graded it at float. */
static void float_pixels_as_grade_color(dd_test* t)
{
	static const float special[8][3] =
		{{0, 0, 0},          {1, 1, 1},          {0.5f, 0.5f, 0.5f}, {1.2f, 0.1f, -0.1f}, {0.02f, 0.02f, 0.02f},
	     {0.9f, 0.2f, 0.1f}, {1.0f, 0.0f, 0.0f}, {0.3f, 0.7f, 0.1f}};
	const char* file = libm_digest(t);
	grade_lcg gen = {101};
	if (file == NULL)
	{
		return;
	}
	for (int k = 0; k < GRADE_SETTINGS; ++k)
	{
		static draw_grade g;
		draw_transform tr;
		uint64_t digest = draw_test_digest_start();
		char name[64];
		grade_from(&g, settings[k]);
		draw_transform_identity(&tr);
		draw_grade_transform(&g, &tr);
		for (int i = 0; i < 4000; ++i)
		{
			float r = lcg_unit(&gen) * 1.6f - 0.3f;
			float gr = lcg_unit(&gen) * 1.6f - 0.3f;
			float b = lcg_unit(&gen) * 1.6f - 0.3f;
			if (i < 8)
			{
				r = special[i][0];
				gr = special[i][1];
				b = special[i][2];
			}
			draw_grade_pixel(&r, &gr, &b, &tr);
			digest = digest_f32(digest_f32(digest_f32(digest, r), gr), b);
		}
		(void)snprintf(name, sizeof name, "setting%d.pixel_f", k);
		draw_test_expect_golden_digest(t, file, name, digest);
	}
}

/* The same at double, on the grade's own curve. */
static void double_pixels_as_grade_color(dd_test* t)
{
	static const double special[6][3] = {{0, 0, 0},        {1, 1, 1},          {0.5, 0.5, 0.5},
	                                     {1.2, 0.1, -0.1}, {0.02, 0.02, 0.02}, {0.9, 0.2, 0.1}};
	const char* file = libm_digest(t);
	grade_lcg gen = {202};
	if (file == NULL)
	{
		return;
	}
	for (int k = 0; k < GRADE_SETTINGS; ++k)
	{
		static draw_grade g;
		uint64_t digest = draw_test_digest_start();
		char name[64];
		grade_from(&g, settings[k]);
		for (int i = 0; i < 4000; ++i)
		{
			double r = (double)lcg_unit(&gen) * 1.6 - 0.3;
			double gr = (double)lcg_unit(&gen) * 1.6 - 0.3;
			double b = (double)lcg_unit(&gen) * 1.6 - 0.3;
			if (i < 6)
			{
				r = special[i][0];
				gr = special[i][1];
				b = special[i][2];
			}
			draw_grade_pixel_d(&r, &gr, &b, &g);
			digest = digest_f64(digest_f64(digest_f64(digest, r), gr), b);
		}
		(void)snprintf(name, sizeof name, "setting%d.pixel_d", k);
		draw_test_expect_golden_digest(t, file, name, digest);
	}
}

/* The packed darken and lighten: each level of each channel with the others held, then random colours, at fractions
   from none to past one, darken then lighten for each colour. */
static void packed_colours_as_core_darkens_and_lightens(dd_test* t)
{
	static const float fractions[12] = {0.0f,  0.04f, 0.08f, 0.12f, 0.14f, 0.22f,
	                                    0.33f, 0.35f, 0.52f, 0.66f, 1.0f,  1.5f};
	grade_lcg gen = {404};
	uint64_t digest = draw_test_digest_start();
	for (size_t f = 0; f < 12; ++f)
	{
		for (uint32_t shift = 0; shift < 32; shift += 8)
		{
			for (uint32_t level = 0; level < 256; ++level)
			{
				const uint32_t colour = (level << shift) | (0x5a3c96f0u & ~(0xffu << shift));
				digest = digest_u32(digest, draw_color32_darken(colour, fractions[f]));
				digest = digest_u32(digest, draw_color32_lighten(colour, fractions[f]));
			}
		}
		for (int i = 0; i < 4000; ++i)
		{
			const uint32_t colour = lcg_colour(&gen);
			digest = digest_u32(digest, draw_color32_darken(colour, fractions[f]));
			digest = digest_u32(digest, draw_color32_lighten(colour, fractions[f]));
		}
	}
	draw_test_expect_golden_digest(t, "grade.digest", "darken_lighten.packed", digest);
}

/* A float colour darkened and lightened through its packed colour. */
static void float_colours_as_core_color_darkens_and_lightens(dd_test* t)
{
	static const float fractions[6] = {0.0f, 0.08f, 0.22f, 0.35f, 0.66f, 1.5f};
	grade_lcg gen = {505};
	uint64_t digest = draw_test_digest_start();
	for (int i = 0; i < 1000; ++i)
	{
		const uint32_t colour = lcg_colour(&gen);
		for (size_t f = 0; f < 6; ++f)
		{
			const draw_color dark = draw_color_darken(draw_color_from_color32(colour), fractions[f]);
			const draw_color light = draw_color_lighten(draw_color_from_color32(colour), fractions[f]);
			digest = digest_f32(digest_f32(digest_f32(digest_f32(digest, dark.r), dark.g), dark.b), dark.a);
			digest = digest_f32(digest_f32(digest_f32(digest_f32(digest, light.r), light.g), light.b), light.a);
		}
	}
	draw_test_expect_golden_digest(t, "grade.digest", "darken_lighten.float", digest);
}

/* NaN and non-finite inputs never read outside the curve table and produce finite clamped outputs. */
static void nan_inputs_stay_in_bounds_and_finite(dd_test* t)
{
	static draw_grade g;
	draw_transform tr;
	const double invalid = (double)NAN;
	const double infinity = (double)INFINITY;
	const double nan_controls[9] = {invalid, invalid, invalid, invalid, invalid, invalid, invalid, invalid, invalid};
	float r = NAN;
	float gr = INFINITY;
	float b = -INFINITY;
	double rd = invalid;
	double gd = infinity;
	double bd = -infinity;
	bool valid = true;
	grade_from(&g, nan_controls);
	for (int i = 0; i < DRAW_GRADE_CURVE_LEN; ++i)
	{
		valid = valid && isfinite(g.curve[i]) && g.curve[i] >= 0.0 && g.curve[i] <= 1.0;
	}
	DD_EXPECT(t, valid);
	{
		const double tone_nan = draw_grade_tone(&g, invalid);
		DD_EXPECT(t, isfinite(tone_nan) && tone_nan >= 0.0 && tone_nan <= 1.0);
	}
	grade_from(&g, settings[1]);
	draw_transform_identity(&tr);
	draw_grade_transform(&g, &tr);
	draw_grade_pixel(&r, &gr, &b, &tr);
	DD_EXPECT(t, isfinite(r) && isfinite(gr) && isfinite(b));
	DD_EXPECT(t, r >= 0.0f && r <= 1.0f && gr >= 0.0f && gr <= 1.0f && b >= 0.0f && b <= 1.0f);
	draw_grade_pixel_d(&rd, &gd, &bd, &g);
	DD_EXPECT(t, isfinite(rd) && isfinite(gd) && isfinite(bd));
	DD_EXPECT(t, rd >= 0.0 && rd <= 1.0 && gd >= 0.0 && gd <= 1.0 && bd >= 0.0 && bd <= 1.0);
}

static const dd_test_case grade_cases[] = {
	{"identity_tone_is_x", identity_tone_is_x},
	{"zero_controls_are_an_identity", zero_controls_are_an_identity},
	{"controls_past_their_range_are_held", controls_past_their_range_are_held},
	{"transform_samples_the_curve", transform_samples_the_curve},
	{"pixels_grade_by_hand", pixels_grade_by_hand},
	{"nan_inputs_stay_in_bounds_and_finite", nan_inputs_stay_in_bounds_and_finite},
	{"pictures_grade_in_place_and_apart", pictures_grade_in_place_and_apart},
	{"refuse_planar_and_grey_pictures_and_mismatched_destinations",
     refuse_planar_and_grey_pictures_and_mismatched_destinations},
	{"darken_and_lighten_by_hand", darken_and_lighten_by_hand},
};

const dd_test_suite draw_grade_suite = {"draw.grade", grade_cases, sizeof grade_cases / sizeof grade_cases[0]};

static const dd_test_case grade_golden_cases[] = {
	{"identity_as_color_adjust_starts", identity_as_color_adjust_starts},
	{"curve_and_controls_as_color_params_sets_them", curve_and_controls_as_color_params_sets_them},
	{"tones_as_color_adjust_computes_them", tones_as_color_adjust_computes_them},
	{"pictures_as_color_adjust_applies", pictures_as_color_adjust_applies},
	{"float_pixels_as_grade_color", float_pixels_as_grade_color},
	{"double_pixels_as_grade_color", double_pixels_as_grade_color},
	{"packed_colours_as_core_darkens_and_lightens", packed_colours_as_core_darkens_and_lightens},
	{"float_colours_as_core_color_darkens_and_lightens", float_colours_as_core_color_darkens_and_lightens},
};

const dd_test_suite draw_grade_golden_suite = {"golden.draw.grade", grade_golden_cases,
                                               sizeof grade_golden_cases / sizeof grade_golden_cases[0]};

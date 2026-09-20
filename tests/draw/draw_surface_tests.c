// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the suites of surface: draw's surfaces in the caller's memory, each operation held to what it is by hand - a
// copy's rows, a turn's corners, a swap's bytes, a reduction's means - and, in the golden suite, held byte for byte to
// what an earlier implementation made of the same random bytes, drawn from the same generator with the same seeds.

#include "draw_tests.h"

#include <stdio.h>
#include <string.h>

/* The generator the deleted comparisons drew their pictures from, kept so the goldens' inputs are drawn again. */
typedef struct surface_lcg
{
	uint32_t state;
} surface_lcg;

static uint8_t lcg_byte(surface_lcg* g)
{
	g->state = g->state * 1664525u + 1013904223u;
	return (uint8_t)(g->state >> 24);
}

static uint32_t lcg_word(surface_lcg* g)
{
	uint32_t w = 0;
	for (int i = 0; i < 4; ++i)
	{
		w = (w << 8) | lcg_byte(g);
	}
	return w;
}

/* Random bytes in every visible byte of a picture, row after row, as the comparisons' random rows were. */
static void lcg_fill(dd_image_slice s, surface_lcg* g)
{
	const size_t row = (size_t)s.width * draw_pixel_size(s.format);
	for (int32_t y = 0; y < s.height; ++y)
	{
		uint8_t* line = s.pixels + (ptrdiff_t)y * s.stride;
		for (size_t i = 0; i < row; ++i)
		{
			line[i] = lcg_byte(g);
		}
	}
}

static bool random_picture(dd_test* t, int32_t width, int32_t height, dd_pixel_format format, surface_lcg* g,
                           draw_test_picture* out)
{
	if (!draw_test_picture_make(t, format, width, height, out))
	{
		return false;
	}
	lcg_fill(out->slice, g);
	return true;
}

static dd_image_view view_of(const draw_test_picture* p)
{
	return draw_test_picture_view(p);
}

static uint32_t pixel_at(dd_test* t, const draw_test_picture* p, int32_t x, int32_t y)
{
	uint32_t value = 0;
	DD_EXPECT_OK(t, draw_surface_get_pixel(view_of(p), x, y, &value));
	return value;
}

static uint16_t channel16(const draw_test_picture* p, int32_t x, int32_t y, int32_t c)
{
	return draw_test_wide(view_of(p), x, y, c);
}

/* A colour for each pixel of a small picture, so each is told apart. */
static uint32_t tagged(int32_t x, int32_t y)
{
	return 0xff000000u | (uint32_t)(y * 16 + x);
}

/* ---- Layout ------------------------------------------------------------------------------------------------- */

static void layout_pads_rows_to_sixteen_bytes(dd_test* t)
{
	size_t stride = 0;
	size_t size = 0;
	DD_EXPECT(t, draw_surface_layout(DD_PIXEL_BGRX8, 3, 2, &stride, &size));
	DD_EXPECT_EQ_U64(t, 16, stride);
	DD_EXPECT_EQ_U64(t, 32, size);
	DD_EXPECT(t, draw_surface_layout(DD_PIXEL_RGBX16, 3, 2, &stride, &size));
	DD_EXPECT_EQ_U64(t, 32, stride);
	DD_EXPECT(t, draw_surface_layout(DD_PIXEL_GRAY8, 5, 1, &stride, &size));
	DD_EXPECT_EQ_U64(t, 16, stride);
	DD_EXPECT(t, draw_surface_layout(DD_PIXEL_BGRA8, 4, 3, &stride, &size));
	DD_EXPECT_EQ_U64(t, 16, stride);
	DD_EXPECT_EQ_U64(t, 48, size);

	stride = 7;
	size = 9;
	DD_EXPECT(t, !draw_surface_layout(DD_PIXEL_NV12, 2, 2, &stride, &size));
	DD_EXPECT(t, !draw_surface_layout(DD_PIXEL_P010, 2, 2, &stride, &size));
	DD_EXPECT(t, !draw_surface_layout(DD_PIXEL_BGRX8, 0, 2, &stride, &size));
	DD_EXPECT(t, !draw_surface_layout(DD_PIXEL_BGRX8, 2, -1, &stride, &size));
	DD_EXPECT(t, !draw_surface_layout(DD_PIXEL_RGBX16, INT32_MAX, INT32_MAX, &stride, &size));
	DD_EXPECT(t, stride == 7 && size == 9);
}

static void make_zeroes_the_callers_memory(dd_test* t)
{
	uint8_t block[64];
	dd_image_slice s;
	memset(block, 0xab, sizeof block);
	DD_EXPECT_OK(t, draw_surface_make(dd_slice_u8_make(block, sizeof block), DD_PIXEL_BGRX8, 3, 2, &s));
	DD_EXPECT(t, s.pixels == block && s.stride == 16 && s.width == 3 && s.height == 2 && s.format == DD_PIXEL_BGRX8);
	DD_EXPECT(t, s.chroma == NULL);
	DD_EXPECT_EQ_U64(t, 0, block[0]);
	DD_EXPECT_EQ_U64(t, 0, block[31]);
	/* Only the surface's bytes are its own. */
	DD_EXPECT_EQ_U64(t, 0xab, block[32]);

	const dd_image_slice untouched = {block + 2, 8, 3, 4, DD_PIXEL_P010, block + 34, 8};
	s = untouched;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 draw_surface_make(dd_slice_u8_make(block, sizeof block), DD_PIXEL_BGRA8, 16, 16, &s));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_make(dd_slice_u8_make(block, sizeof block), DD_PIXEL_NV12, 2, 2, &s));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_make(dd_slice_u8_make(block, sizeof block), DD_PIXEL_BGRX8, 0, 2, &s));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, draw_surface_make(dd_slice_u8_make(NULL, 0), DD_PIXEL_BGRX8, 1, 1, &s));
	DD_EXPECT(t, s.pixels == untouched.pixels && s.stride == untouched.stride && s.width == untouched.width &&
	                 s.height == untouched.height && s.format == untouched.format && s.chroma == untouched.chroma &&
	                 s.chroma_stride == untouched.chroma_stride);
}

/* ---- Copies ------------------------------------------------------------------------------------------------- */

/* A view at its own stride copied whole into a surface: what assigning a decoder's picture was. */
static void copy_takes_a_view_at_its_own_stride(dd_test* t)
{
	const uint32_t frame[6] = {0x00102030, 0x00405060, 0x00708090, 0x00A0B0C0, 0x00D0E0F0, 0x00010203};
	const uint32_t padded[6] = {1, 2, 99, 3, 4, 99};
	const uint8_t coverage[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	dd_image_view view;
	draw_test_picture copy;
	memset(&view, 0, sizeof view);
	view.pixels = (const uint8_t*)frame;
	view.stride = 12;
	view.width = 3;
	view.height = 2;
	view.format = DD_PIXEL_BGRX8;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRX8, 3, 2, &copy))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_copy(view, draw_test_rect(0, 0, 3, 2), copy.slice));
	DD_EXPECT(t, memcmp(copy.slice.pixels + copy.slice.stride, frame + 3, 12) == 0);
	draw_test_picture_free(&copy);

	/* Rows a pixel wider than the picture, as a decoder's padding leaves them. */
	view.pixels = (const uint8_t*)padded;
	view.width = 2;
	view.format = DD_PIXEL_BGRA8;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 2, 2, &copy))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_copy(view, draw_test_rect(0, 0, 2, 2), copy.slice));
	DD_EXPECT(t, memcmp(copy.slice.pixels + copy.slice.stride, padded + 3, 8) == 0);
	draw_test_picture_free(&copy);

	view.pixels = coverage;
	view.width = 4;
	view.stride = 4;
	view.format = DD_PIXEL_GRAY8;
	if (!draw_test_picture_make(t, DD_PIXEL_GRAY8, 4, 2, &copy))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_copy(view, draw_test_rect(0, 0, 4, 2), copy.slice));
	DD_EXPECT(t, memcmp(copy.slice.pixels + copy.slice.stride, coverage + 4, 4) == 0);

	/* A planar picture, rows shorter than the picture, and a destination of another format are refused. */
	view.format = DD_PIXEL_NV12;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_copy(view, draw_test_rect(0, 0, 4, 2), copy.slice));
	view.format = DD_PIXEL_BGRX8;
	view.width = 2;
	view.stride = 4;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_copy(view, draw_test_rect(0, 0, 2, 2), copy.slice));
	DD_EXPECT(t, copy.slice.pixels[copy.slice.stride] == 5);
	draw_test_picture_free(&copy);
}

static void copy_a_rectangle_of_a_surface(dd_test* t)
{
	surface_lcg gen = {3};
	draw_test_picture source;
	draw_test_picture out;
	bool same = true;
	if (!random_picture(t, 9, 7, DD_PIXEL_BGRA8, &gen, &source))
	{
		return;
	}
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 4, 4, &out))
	{
		draw_test_picture_free(&source);
		return;
	}
	DD_EXPECT_OK(t, draw_surface_copy(view_of(&source), draw_test_rect(2, 1, 6, 5), out.slice));
	for (int32_t y = 0; y < 4; ++y)
	{
		for (int32_t x = 0; x < 4; ++x)
		{
			same = same && draw_test_pixel(view_of(&out), x, y) == draw_test_pixel(view_of(&source), x + 2, y + 1);
		}
	}
	DD_EXPECT(t, same);

	draw_test_fill(out.slice, 0x01020304u);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_copy(view_of(&source), draw_test_rect(3, 3, 3, 6), out.slice));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_copy(view_of(&source), draw_test_rect(0, 0, 10, 2), out.slice));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_copy(view_of(&source), draw_test_rect(-1, 0, 2, 2), out.slice));
	/* A destination of another size is refused too. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_copy(view_of(&source), draw_test_rect(0, 0, 3, 4), out.slice));
	DD_EXPECT_EQ_U64(t, 0x01020304u, draw_test_pixel(view_of(&out), 0, 0));
	draw_test_picture_free(&out);
	draw_test_picture_free(&source);
}

/* A draw copies whole rows with no clipping, so one that would run past either surface draws nothing. */
static void draw_only_inside_both_surfaces(dd_test* t)
{
	draw_test_picture target;
	draw_test_picture source;
	draw_test_picture grey;
	draw_test_picture wide;
	draw_test_picture big;
	draw_test_picture small;
	draw_test_picture before;
	surface_lcg gen = {11};
	bool drawn = true;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRX8, 4, 4, &target) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 2, 2, &source) ||
	    !draw_test_picture_make(t, DD_PIXEL_GRAY8, 2, 2, &grey) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBX16, 2, 2, &wide))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_clear(target.slice, 0u));
	DD_EXPECT_OK(t, draw_surface_clear(source.slice, 0xff00ff00u));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_draw(target.slice, view_of(&source), draw_test_point(3, 3),
	                                   draw_test_rect(0, 0, 2, 2)));
	DD_EXPECT_EQ_U64(t, 0, pixel_at(t, &target, 3, 3));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_draw(target.slice, view_of(&source), draw_test_point(0, 0),
	                                   draw_test_rect(1, 1, 3, 3)));
	DD_EXPECT_EQ_U64(t, 0, pixel_at(t, &target, 0, 0));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_draw(target.slice, view_of(&grey), draw_test_point(0, 0),
	                                   draw_test_rect(0, 0, 2, 2)));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_draw(target.slice, view_of(&wide), draw_test_point(0, 0),
	                                   draw_test_rect(0, 0, 2, 2)));
	DD_EXPECT_OK(t,
	             draw_surface_draw(target.slice, view_of(&source), draw_test_point(2, 2), draw_test_rect(0, 0, 2, 2)));
	DD_EXPECT_EQ_U64(t, 0xff00ff00u, pixel_at(t, &target, 3, 3));

	/* Random pixels: the rectangle lands at the point, and nothing else moves. */
	if (random_picture(t, 13, 11, DD_PIXEL_BGRA8, &gen, &big) &&
	    random_picture(t, 6, 5, DD_PIXEL_BGRA8, &gen, &small) &&
	    draw_test_picture_make(t, DD_PIXEL_BGRA8, 13, 11, &before))
	{
		DD_EXPECT_OK(t, draw_surface_copy(view_of(&big), draw_test_rect(0, 0, 13, 11), before.slice));
		DD_EXPECT_OK(t,
		             draw_surface_draw(big.slice, view_of(&small), draw_test_point(4, 3), draw_test_rect(1, 0, 5, 4)));
		for (int32_t y = 0; y < 11; ++y)
		{
			for (int32_t x = 0; x < 13; ++x)
			{
				const bool inside = x >= 4 && x < 8 && y >= 3 && y < 7;
				const uint32_t want = inside ? draw_test_pixel(view_of(&small), x - 4 + 1, y - 3)
				                             : draw_test_pixel(view_of(&before), x, y);
				drawn = drawn && draw_test_pixel(view_of(&big), x, y) == want;
			}
		}
		DD_EXPECT(t, drawn);
		draw_test_picture_free(&before);
	}
	draw_test_picture_free(&small);
	draw_test_picture_free(&big);
	draw_test_picture_free(&wide);
	draw_test_picture_free(&grey);
	draw_test_picture_free(&source);
	draw_test_picture_free(&target);
}

/* A draw with a location of INT32_MAX wraps a signed sum negative; it must still be refused. */
static void reject_draw_locations_that_overflow(dd_test* t)
{
	draw_test_picture dst;
	draw_test_picture src;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRX8, 4, 4, &dst) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 2, 2, &src))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_clear(dst.slice, 0xff112233u));
	DD_EXPECT_OK(t, draw_surface_clear(src.slice, 0xffddeeffu));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_draw(dst.slice, view_of(&src), draw_test_point(INT32_MAX, 0),
	                                   draw_test_rect(0, 0, 2, 2)));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_draw(dst.slice, view_of(&src), draw_test_point(0, INT32_MAX),
	                                   draw_test_rect(0, 0, 2, 2)));
	DD_EXPECT_EQ_U64(t, 0xff112233u, pixel_at(t, &dst, 0, 0));
	DD_EXPECT_OK(t, draw_surface_draw(dst.slice, view_of(&src), draw_test_point(2, 2), draw_test_rect(0, 0, 2, 2)));
	DD_EXPECT_EQ_U64(t, 0xffddeeffu, pixel_at(t, &dst, 2, 2));
	DD_EXPECT_EQ_U64(t, 0xff112233u, pixel_at(t, &dst, 1, 2));
	draw_test_picture_free(&src);
	draw_test_picture_free(&dst);
}

/* ---- Turns -------------------------------------------------------------------------------------------------- */

/* The stored pixel a turn shows at (x, y) of a picture stored width by height. */
static void turned_from(draw_simple_transform turn, int32_t width, int32_t height, int32_t x, int32_t y, int32_t* sx,
                        int32_t* sy)
{
	*sx = x;
	*sy = y;
	switch (turn)
	{
	case DRAW_SIMPLE_NONE: break;
	case DRAW_SIMPLE_FLIP_H: *sx = width - 1 - x; break;
	case DRAW_SIMPLE_ROT_180:
		*sx = width - 1 - x;
		*sy = height - 1 - y;
		break;
	case DRAW_SIMPLE_FLIP_V: *sy = height - 1 - y; break;
	case DRAW_SIMPLE_TRANSPOSE:
		*sx = y;
		*sy = x;
		break;
	case DRAW_SIMPLE_ROT_90:
		*sx = width - 1 - y;
		*sy = x;
		break;
	case DRAW_SIMPLE_TRANSVERSE:
		*sx = width - 1 - y;
		*sy = height - 1 - x;
		break;
	case DRAW_SIMPLE_ROT_270:
		*sx = y;
		*sy = height - 1 - x;
		break;
	}
}

/* Each displayed corner against the stored pixel it comes from, for every turn; then random pictures in every packed
   and wide format, every pixel where its turn puts it. */
static void check_turns(dd_test* t, dd_pixel_format format)
{
	typedef struct turn_case
	{
		draw_simple_transform transform;
		int32_t width;
		int32_t height;
		ld_point top_left;
		ld_point top_right;
		ld_point bottom_left;
	} turn_case;
	static const turn_case cases[7] = {
		{DRAW_SIMPLE_FLIP_H, 3, 2, {2, 0}, {0, 0}, {2, 1}},  {DRAW_SIMPLE_ROT_180, 3, 2, {2, 1}, {0, 1}, {2, 0}},
		{DRAW_SIMPLE_FLIP_V, 3, 2, {0, 1}, {2, 1}, {0, 0}},  {DRAW_SIMPLE_TRANSPOSE, 2, 3, {0, 0}, {0, 1}, {2, 0}},
		{DRAW_SIMPLE_ROT_270, 2, 3, {0, 1}, {0, 0}, {2, 1}}, {DRAW_SIMPLE_TRANSVERSE, 2, 3, {2, 1}, {2, 0}, {0, 1}},
		{DRAW_SIMPLE_ROT_90, 2, 3, {2, 0}, {2, 1}, {0, 0}},
	};
	draw_test_picture stored;
	if (!draw_test_picture_make(t, format, 3, 2, &stored))
	{
		return;
	}
	for (int32_t y = 0; y < 2; ++y)
	{
		for (int32_t x = 0; x < 3; ++x)
		{
			DD_EXPECT_OK(t, draw_surface_set_pixel(stored.slice, x, y, tagged(x, y)));
		}
	}
	for (size_t i = 0; i < 7; ++i)
	{
		const turn_case* e = &cases[i];
		draw_test_picture turned;
		if (!draw_test_picture_make(t, format, e->width, e->height, &turned))
		{
			continue;
		}
		DD_EXPECT_OK(t, draw_surface_transform(view_of(&stored), e->transform, turned.slice));
		DD_EXPECT_EQ_U64(t, tagged(e->top_left.x, e->top_left.y), pixel_at(t, &turned, 0, 0));
		DD_EXPECT_EQ_U64(t, tagged(e->top_right.x, e->top_right.y), pixel_at(t, &turned, e->width - 1, 0));
		DD_EXPECT_EQ_U64(t, tagged(e->bottom_left.x, e->bottom_left.y), pixel_at(t, &turned, 0, e->height - 1));
		/* A destination of the unturned extent is refused. */
		if (draw_simple_transform_swaps(e->transform))
		{
			DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
			                 draw_surface_transform(view_of(&stored), e->transform, stored.slice));
		}
		draw_test_picture_free(&turned);
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_transform(view_of(&stored), DRAW_SIMPLE_NONE, stored.slice));
	draw_test_picture_free(&stored);
}

static void transform_surfaces_for_every_orientation(dd_test* t)
{
	static const dd_pixel_format formats[4] = {DD_PIXEL_BGRX8, DD_PIXEL_BGRA8, DD_PIXEL_RGBX16, DD_PIXEL_RGBA16};
	surface_lcg gen = {5};
	check_turns(t, DD_PIXEL_BGRX8);
	check_turns(t, DD_PIXEL_RGBX16);
	for (size_t f = 0; f < 4; ++f)
	{
		draw_test_picture picture;
		const size_t bytes = draw_pixel_size(formats[f]);
		if (!random_picture(t, 5, 3, formats[f], &gen, &picture))
		{
			continue;
		}
		for (int turn = DRAW_SIMPLE_FLIP_H; turn <= DRAW_SIMPLE_ROT_270; ++turn)
		{
			const draw_simple_transform tr = (draw_simple_transform)turn;
			const bool swaps = draw_simple_transform_swaps(tr);
			draw_test_picture turned;
			bool placed = true;
			char words[96];
			if (!draw_test_picture_make(t, formats[f], swaps ? 3 : 5, swaps ? 5 : 3, &turned))
			{
				continue;
			}
			DD_EXPECT_OK(t, draw_surface_transform(view_of(&picture), tr, turned.slice));
			for (int32_t y = 0; y < turned.slice.height; ++y)
			{
				for (int32_t x = 0; x < turned.slice.width; ++x)
				{
					int32_t sx = 0;
					int32_t sy = 0;
					turned_from(tr, 5, 3, x, y, &sx, &sy);
					placed = placed &&
					         memcmp(turned.slice.pixels + (ptrdiff_t)y * turned.slice.stride + (size_t)x * bytes,
					                picture.slice.pixels + (ptrdiff_t)sy * picture.slice.stride + (size_t)sx * bytes,
					                bytes) == 0;
				}
			}
			(void)snprintf(words, sizeof words, "turn %d of format %d puts every pixel", turn, (int)formats[f]);
			dd_test_expect(t, placed, words, __FILE__, __LINE__);
			draw_test_picture_free(&turned);
		}
		draw_test_picture_free(&picture);
	}
}

/* The turn each orientation names, as core named it: the one that shows the stored picture upright. */
static void orientation_names_its_turn(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, DRAW_SIMPLE_NONE, draw_orientation_transform(DD_ORIENTATION_NONE));
	DD_EXPECT_EQ_U64(t, DRAW_SIMPLE_NONE, draw_orientation_transform(DD_ORIENTATION_TOP_LEFT));
	DD_EXPECT_EQ_U64(t, DRAW_SIMPLE_FLIP_H, draw_orientation_transform(DD_ORIENTATION_TOP_RIGHT));
	DD_EXPECT_EQ_U64(t, DRAW_SIMPLE_ROT_180, draw_orientation_transform(DD_ORIENTATION_BOTTOM_RIGHT));
	DD_EXPECT_EQ_U64(t, DRAW_SIMPLE_FLIP_V, draw_orientation_transform(DD_ORIENTATION_BOTTOM_LEFT));
	DD_EXPECT_EQ_U64(t, DRAW_SIMPLE_TRANSPOSE, draw_orientation_transform(DD_ORIENTATION_LEFT_TOP));
	DD_EXPECT_EQ_U64(t, DRAW_SIMPLE_ROT_270, draw_orientation_transform(DD_ORIENTATION_RIGHT_TOP));
	DD_EXPECT_EQ_U64(t, DRAW_SIMPLE_TRANSVERSE, draw_orientation_transform(DD_ORIENTATION_RIGHT_BOTTOM));
	DD_EXPECT_EQ_U64(t, DRAW_SIMPLE_ROT_90, draw_orientation_transform(DD_ORIENTATION_LEFT_BOTTOM));
	DD_EXPECT(t, !draw_simple_transform_swaps(DRAW_SIMPLE_ROT_180) && draw_simple_transform_swaps(DRAW_SIMPLE_ROT_90));
}

/* ---- Colour in place ---------------------------------------------------------------------------------------- */

static void premultiply_and_unpremultiply_alpha(dd_test* t)
{
	draw_test_picture s;
	draw_test_picture bgrx;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 3, 1, &s) || !draw_test_picture_make(t, DD_PIXEL_BGRX8, 1, 1, &bgrx))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_set_pixel(s.slice, 0, 0, 0x80402010u));
	DD_EXPECT_OK(t, draw_surface_set_pixel(s.slice, 1, 0, 0x00112233u));
	DD_EXPECT_OK(t, draw_surface_set_pixel(s.slice, 2, 0, 0xff336699u));
	DD_EXPECT_OK(t, draw_surface_unpremultiply(s.slice));
	/* Associated channels are divided by alpha, rounded; transparent pixels have zero colours; opaque ones keep. */
	DD_EXPECT_EQ_U64(t, 0x80804020u, pixel_at(t, &s, 0, 0));
	DD_EXPECT_EQ_U64(t, 0u, pixel_at(t, &s, 1, 0));
	DD_EXPECT_EQ_U64(t, 0xff336699u, pixel_at(t, &s, 2, 0));
	/* And multiplied back, rounded: 32 * 128 / 255 is 16.06, 64 of it 32.1, 128 of it 64.3. */
	DD_EXPECT_OK(t, draw_surface_premultiply(s.slice));
	DD_EXPECT_EQ_U64(t, 0x80402010u, pixel_at(t, &s, 0, 0));
	DD_EXPECT_EQ_U64(t, 0xff336699u, pixel_at(t, &s, 2, 0));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_premultiply(bgrx.slice));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_unpremultiply(bgrx.slice));
	draw_test_picture_free(&bgrx);
	draw_test_picture_free(&s);
}

/* A swap trades the first and third bytes and keeps the fourth, which is alpha in BGRA8. */
static void swap_red_and_blue_and_keep_the_fourth_byte(dd_test* t)
{
	static const dd_pixel_format formats[2] = {DD_PIXEL_BGRA8, DD_PIXEL_BGRX8};
	surface_lcg gen = {17};
	draw_test_picture s;
	draw_test_picture wide;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 1, 1, &s) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBA16, 1, 1, &wide))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_set_pixel(s.slice, 0, 0, 0x80402010u));
	DD_EXPECT_OK(t, draw_surface_swap_rb(s.slice));
	DD_EXPECT_EQ_U64(t, 0x80102040u, pixel_at(t, &s, 0, 0));
	for (size_t f = 0; f < 2; ++f)
	{
		draw_test_picture picture;
		draw_test_picture before;
		bool swapped = true;
		if (!random_picture(t, 7, 4, formats[f], &gen, &picture) ||
		    !draw_test_picture_make(t, formats[f], 7, 4, &before))
		{
			continue;
		}
		DD_EXPECT_OK(t, draw_surface_copy(view_of(&picture), draw_test_rect(0, 0, 7, 4), before.slice));
		DD_EXPECT_OK(t, draw_surface_swap_rb(picture.slice));
		for (int32_t y = 0; y < 4; ++y)
		{
			for (int32_t x = 0; x < 7; ++x)
			{
				const uint32_t was = draw_test_pixel(view_of(&before), x, y);
				const uint32_t want = (was & 0xff00ff00u) | (was >> 16 & 0xffu) | (was & 0xffu) << 16;
				swapped = swapped && draw_test_pixel(view_of(&picture), x, y) == want;
			}
		}
		DD_EXPECT(t, swapped);
		draw_test_picture_free(&before);
		draw_test_picture_free(&picture);
	}
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_swap_rb(wide.slice));
	draw_test_picture_free(&wide);
	draw_test_picture_free(&s);
}

/* A packed colour as a wide picture holds it: each byte times 257, red first, the fourth channel opaque where the
   format has no alpha. */
static bool wide_holds(const draw_test_picture* p, int32_t x, int32_t y, uint32_t colour)
{
	const bool alpha = p->slice.format == DD_PIXEL_RGBA16;
	return (uint32_t)channel16(p, x, y, 0) == (colour >> 16 & 0xffu) * 257u &&
	       (uint32_t)channel16(p, x, y, 1) == (colour >> 8 & 0xffu) * 257u &&
	       (uint32_t)channel16(p, x, y, 2) == (colour & 0xffu) * 257u &&
	       (uint32_t)channel16(p, x, y, 3) == (alpha ? (colour >> 24) * 257u : 0xffffu);
}

static void clear_set_and_get_pixels_of_packed_and_wide_surfaces(dd_test* t)
{
	static const dd_pixel_format formats[4] = {DD_PIXEL_BGRX8, DD_PIXEL_BGRA8, DD_PIXEL_RGBX16, DD_PIXEL_RGBA16};
	surface_lcg gen = {21};
	draw_test_picture s;
	draw_test_picture wide;
	draw_test_picture opaque;
	draw_test_picture grey;
	uint32_t kept = 0x5555u;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRX8, 3, 2, &s) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBA16, 2, 1, &wide) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBX16, 2, 1, &opaque) ||
	    !draw_test_picture_make(t, DD_PIXEL_GRAY8, 2, 1, &grey))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_clear(s.slice, 0xff102030u));
	DD_EXPECT_EQ_U64(t, 0xff102030u, pixel_at(t, &s, 2, 1));
	DD_EXPECT_OK(t, draw_surface_set_pixel(s.slice, 0, 0, 0x00aabbccu));
	DD_EXPECT_EQ_U64(t, 0x00aabbccu, pixel_at(t, &s, 0, 0));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_set_pixel(s.slice, 3, 0, 1u));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_get_pixel(view_of(&s), 0, 2, &kept));
	DD_EXPECT_EQ_U64(t, 0x5555u, kept);
	DD_EXPECT_OK(t, draw_surface_set_pixel(wide.slice, 1, 0, 0x80402010u));
	DD_EXPECT_EQ_U64(t, 0x80402010u, pixel_at(t, &wide, 1, 0));
	DD_EXPECT_OK(t, draw_surface_set_pixel(opaque.slice, 0, 0, 0x00402010u));
	DD_EXPECT_EQ_U64(t, 0xff402010u, pixel_at(t, &opaque, 0, 0));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_clear(grey.slice, 1u));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_set_pixel(grey.slice, 0, 0, 1u));

	for (size_t f = 0; f < 4; ++f)
	{
		draw_test_picture picture;
		const bool is_wide = draw_pixel_is_wide(formats[f]);
		uint32_t colour;
		bool cleared = true;
		bool set = true;
		if (!random_picture(t, 5, 4, formats[f], &gen, &picture))
		{
			continue;
		}
		colour = lcg_word(&gen);
		DD_EXPECT_OK(t, draw_surface_clear(picture.slice, colour));
		for (int32_t y = 0; y < 4; ++y)
		{
			for (int32_t x = 0; x < 5; ++x)
			{
				cleared = cleared && (is_wide ? wide_holds(&picture, x, y, colour)
				                              : draw_test_pixel(view_of(&picture), x, y) == colour);
			}
		}
		DD_EXPECT(t, cleared);
		for (int32_t y = 0; y < 4; ++y)
		{
			for (int32_t x = 0; x < 5; ++x)
			{
				const uint32_t value = lcg_word(&gen);
				const uint32_t read = is_wide && formats[f] == DD_PIXEL_RGBX16 ? value | 0xff000000u : value;
				DD_EXPECT_OK(t, draw_surface_set_pixel(picture.slice, x, y, value));
				set = set &&
				      (is_wide ? wide_holds(&picture, x, y, value) : draw_test_pixel(view_of(&picture), x, y) == value);
				set = set && pixel_at(t, &picture, x, y) == read;
			}
		}
		DD_EXPECT(t, set);
		draw_test_picture_free(&picture);
	}
	draw_test_picture_free(&grey);
	draw_test_picture_free(&opaque);
	draw_test_picture_free(&wide);
	draw_test_picture_free(&s);
}

static void compare_pixels(dd_test* t)
{
	surface_lcg gen = {29};
	draw_test_picture a;
	draw_test_picture b;
	draw_test_picture other;
	draw_test_picture grey;
	draw_test_picture with_alpha;
	dd_image_view va;
	dd_image_view vb;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRX8, 4, 3, &a) || !draw_test_picture_make(t, DD_PIXEL_BGRX8, 4, 3, &b) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 5, 3, &other) ||
	    !draw_test_picture_make(t, DD_PIXEL_GRAY8, 4, 3, &grey) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 4, 3, &with_alpha))
	{
		return;
	}
	va = view_of(&a);
	vb = view_of(&b);
	DD_EXPECT_EQ_U64(t, DRAW_DIFFERENCE_EQUAL, draw_surface_pixel_difference(&va, &vb));
	DD_EXPECT_OK(t, draw_surface_set_pixel(b.slice, 1, 2, 0x00000001u));
	DD_EXPECT_EQ_U64(t, DRAW_DIFFERENCE_NOT_EQUAL, draw_surface_pixel_difference(&va, &vb));
	DD_EXPECT_EQ_U64(t, DRAW_DIFFERENCE_UNKNOWN, draw_surface_pixel_difference(NULL, &vb));
	{
		const dd_image_view vo = view_of(&other);
		const dd_image_view vg = view_of(&grey);
		DD_EXPECT_EQ_U64(t, DRAW_DIFFERENCE_NOT_EQUAL, draw_surface_pixel_difference(&va, &vo));
		DD_EXPECT_EQ_U64(t, DRAW_DIFFERENCE_UNKNOWN, draw_surface_pixel_difference(&va, &vg));
	}
	/* Packed pictures of one layout compare their bytes, whatever their fourth byte means. */
	lcg_fill(a.slice, &gen);
	DD_EXPECT_OK(t, draw_surface_copy(view_of(&a), draw_test_rect(0, 0, 4, 3), b.slice));
	for (int32_t y = 0; y < 3; ++y)
	{
		memcpy(with_alpha.slice.pixels + (ptrdiff_t)y * with_alpha.slice.stride,
		       a.slice.pixels + (ptrdiff_t)y * a.slice.stride, 16);
	}
	{
		const dd_image_view vw = view_of(&with_alpha);
		DD_EXPECT_EQ_U64(t, DRAW_DIFFERENCE_EQUAL, draw_surface_pixel_difference(&va, &vw));
	}
	/* Random pictures differ. */
	lcg_fill(b.slice, &gen);
	DD_EXPECT_EQ_U64(t, DRAW_DIFFERENCE_NOT_EQUAL, draw_surface_pixel_difference(&va, &vb));
	draw_test_picture_free(&with_alpha);
	draw_test_picture_free(&grey);
	draw_test_picture_free(&other);
	draw_test_picture_free(&b);
	draw_test_picture_free(&a);
}

/* ---- Eight and sixteen bits --------------------------------------------------------------------------------- */

static void convert_between_eight_and_sixteen_bits(dd_test* t)
{
	static const uint16_t reds[4] = {0, 128, 129, 65535};
	static const uint8_t narrowed[4] = {0, 0, 1, 255};
	draw_test_picture bytes;
	draw_test_picture wide;
	draw_test_picture back;
	draw_test_picture opaque;
	draw_test_picture narrow;
	draw_test_picture same;
	draw_test_picture same_wide;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 256, 1, &bytes) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBA16, 256, 1, &wide) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 256, 1, &back) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBX16, 4, 1, &opaque) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 4, 1, &narrow) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 4, 1, &same) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBA16, 256, 1, &same_wide))
	{
		return;
	}
	for (int32_t x = 0; x < 256; ++x)
	{
		const uint32_t value = (uint32_t)x | (uint32_t)(255 - x) << 8 | (uint32_t)(x * 7 & 0xff) << 16 |
		                       (uint32_t)(x * 3 & 0xff) << 24;
		DD_EXPECT_OK(t, draw_surface_set_pixel(bytes.slice, x, 0, value));
	}
	DD_EXPECT_OK(t, draw_surface_to_16_bit(view_of(&bytes), wide.slice));
	/* Pixel 2: red 14, blue 2, each times 257, red first. */
	DD_EXPECT_EQ_U64(t, 14u * 257u, channel16(&wide, 2, 0, 0));
	DD_EXPECT_EQ_U64(t, 2u * 257u, channel16(&wide, 2, 0, 2));
	DD_EXPECT_OK(t, draw_surface_to_8_bit(view_of(&wide), back.slice));
	DD_EXPECT(t, draw_test_same_pixels(view_of(&back), view_of(&bytes)));
	/* Of the wrong format, the destination is refused. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_to_16_bit(view_of(&bytes), back.slice));

	for (int32_t x = 0; x < 4; ++x)
	{
		draw_test_set_wide(opaque.slice, x, 0, 0, reds[x]);
		draw_test_set_wide(opaque.slice, x, 0, 3, 0xffff);
	}
	DD_EXPECT_OK(t, draw_surface_to_8_bit(view_of(&opaque), narrow.slice));
	for (int32_t x = 0; x < 4; ++x)
	{
		DD_EXPECT_EQ_U64(t, narrowed[x], draw_test_pixel(view_of(&narrow), x, 0) >> 16 & 0xffu);
	}
	/* A packed picture is already eight bits, and a wide one sixteen: each is copied as it is. */
	DD_EXPECT_OK(t, draw_surface_to_8_bit(view_of(&narrow), same.slice));
	DD_EXPECT(t, draw_test_same_pixels(view_of(&same), view_of(&narrow)));
	DD_EXPECT_OK(t, draw_surface_to_16_bit(view_of(&wide), same_wide.slice));
	DD_EXPECT(t, draw_test_same_pixels(view_of(&same_wide), view_of(&wide)));
	draw_test_picture_free(&same_wide);
	draw_test_picture_free(&same);
	draw_test_picture_free(&narrow);
	draw_test_picture_free(&opaque);
	draw_test_picture_free(&back);
	draw_test_picture_free(&wide);
	draw_test_picture_free(&bytes);
}

/* ---- Resizing ----------------------------------------------------------------------------------------------- */

static bool every_pixel_is(const draw_test_picture* p, uint32_t value)
{
	for (int32_t y = 0; y < p->slice.height; ++y)
	{
		for (int32_t x = 0; x < p->slice.width; ++x)
		{
			if (draw_test_pixel(draw_test_picture_view(p), x, y) != value)
			{
				return false;
			}
		}
	}
	return true;
}

/* A flat colour reduced is the colour everywhere: any weight run short of 256 shifts it. An exact 2:1 reduction is the
   mean of each 2x2 block; a ramp keeps its ends and stays monotonic; an axis kept is an identity. */
static void area_downscale_packed_and_wide_surfaces(dd_test* t)
{
	dd_arena scratch;
	draw_test_picture flat;
	draw_test_picture reduced;
	draw_test_picture checker;
	draw_test_picture halved;
	draw_test_picture ramp;
	draw_test_picture slope;
	draw_test_picture column;
	draw_test_picture kept;
	draw_test_picture big;
	draw_test_picture grey;
	draw_test_picture grey_out;
	draw_test_picture wide;
	draw_test_picture wide_reduced;
	bool rising = true;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 97, 61, &flat) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 13, 9, &reduced) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 64, 64, &checker) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 32, 32, &halved) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 256, 8, &ramp) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 64, 2, &slope) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 40, 10, &column) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRX8, 40, 5, &kept) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 98, 61, &big) ||
	    !draw_test_picture_make(t, DD_PIXEL_GRAY8, 8, 8, &grey) ||
	    !draw_test_picture_make(t, DD_PIXEL_GRAY8, 4, 4, &grey_out) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBX16, 4, 2, &wide) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBX16, 2, 1, &wide_reduced))
	{
		dd_arena_free(&scratch);
		return;
	}
	DD_EXPECT_OK(t, draw_surface_clear(flat.slice, 0xc8fb8611u));
	DD_EXPECT_OK(t, draw_surface_area_downscale(view_of(&flat), &scratch, reduced.slice));
	DD_EXPECT(t, every_pixel_is(&reduced, 0xc8fb8611u));

	for (int32_t y = 0; y < 64; ++y)
	{
		for (int32_t x = 0; x < 64; ++x)
		{
			DD_EXPECT_OK(t, draw_surface_set_pixel(checker.slice, x, y, ((x + y) & 1) != 0 ? 0xc8c8c8c8u : 0u));
		}
	}
	DD_EXPECT_OK(t, draw_surface_area_downscale(view_of(&checker), &scratch, halved.slice));
	DD_EXPECT(t, every_pixel_is(&halved, 0x64646464u));

	for (int32_t y = 0; y < 8; ++y)
	{
		for (int32_t x = 0; x < 256; ++x)
		{
			DD_EXPECT_OK(t, draw_surface_set_pixel(ramp.slice, x, y, (uint32_t)x * 0x010101u | 0xff000000u));
		}
	}
	DD_EXPECT_OK(t, draw_surface_area_downscale(view_of(&ramp), &scratch, slope.slice));
	DD_EXPECT_EQ_U64(t, 2u, draw_test_pixel(view_of(&slope), 0, 0) & 0xffu);
	DD_EXPECT_EQ_U64(t, 254u, draw_test_pixel(view_of(&slope), 63, 0) & 0xffu);
	for (int32_t x = 1; x < 64; ++x)
	{
		const uint32_t here = draw_test_pixel(view_of(&slope), x, 0) & 0xffu;
		const uint32_t before = draw_test_pixel(view_of(&slope), x - 1, 0) & 0xffu;
		rising = rising && here > before;
	}
	DD_EXPECT(t, rising);

	for (int32_t y = 0; y < 10; ++y)
	{
		for (int32_t x = 0; x < 40; ++x)
		{
			DD_EXPECT_OK(t, draw_surface_set_pixel(column.slice, x, y, x == 20 ? 0xf0f0f0f0u : 0x0a0a0a0au));
		}
	}
	DD_EXPECT_OK(t, draw_surface_area_downscale(view_of(&column), &scratch, kept.slice));
	DD_EXPECT_EQ_U64(t, 0xf0f0f0f0u, draw_test_pixel(view_of(&kept), 20, 0));
	DD_EXPECT_EQ_U64(t, 0x0a0a0a0au, draw_test_pixel(view_of(&kept), 19, 0));

	/* Refusals hand the work on rather than answering wrongly: an enlargement, a grey picture, another format. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_area_downscale(view_of(&flat), &scratch, big.slice));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_area_downscale(view_of(&grey), &scratch, grey_out.slice));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_area_downscale(view_of(&checker), &scratch, reduced.slice));
	DD_EXPECT(t, every_pixel_is(&reduced, 0xc8fb8611u));

	/* Wide pictures average at sixteen bits: the left pair's channel averages 1000, 2000, 1003 and 2003 to 1502. */
	for (int32_t y = 0; y < 2; ++y)
	{
		for (int32_t x = 0; x < 4; ++x)
		{
			draw_test_set_wide(wide.slice, x, y, 0, (uint16_t)(1000 * (x + 1) + 3 * y));
			draw_test_set_wide(wide.slice, x, y, 1, (uint16_t)(60000 - 1000 * x));
			draw_test_set_wide(wide.slice, x, y, 2, 1);
			draw_test_set_wide(wide.slice, x, y, 3, 0xffff);
		}
	}
	DD_EXPECT_OK(t, draw_surface_area_downscale(view_of(&wide), &scratch, wide_reduced.slice));
	DD_EXPECT_EQ_U64(t, 1502u, channel16(&wide_reduced, 0, 0, 0));
	DD_EXPECT_EQ_U64(t, 59500u, channel16(&wide_reduced, 0, 0, 1));
	DD_EXPECT_EQ_U64(t, 0xffffu, channel16(&wide_reduced, 0, 0, 3));
	/* The scratch is given back. */
	DD_EXPECT_EQ_U64(t, 0, scratch.used);

	draw_test_picture_free(&wide_reduced);
	draw_test_picture_free(&wide);
	draw_test_picture_free(&grey_out);
	draw_test_picture_free(&grey);
	draw_test_picture_free(&big);
	draw_test_picture_free(&kept);
	draw_test_picture_free(&column);
	draw_test_picture_free(&slope);
	draw_test_picture_free(&ramp);
	draw_test_picture_free(&halved);
	draw_test_picture_free(&checker);
	draw_test_picture_free(&reduced);
	draw_test_picture_free(&flat);
	dd_arena_free(&scratch);
}

/* NV12 reduces as two planes: the luma alone, and the chroma pairs at half the extent, U never mixed into V. An odd
   size has no whole answer, since a pair covers two by two luma samples. */
static void area_downscale_nv12_plane_by_plane(dd_test* t)
{
	enum
	{
		W = 8,
		H = 4,
		DW = 4,
		DH = 2
	};
	uint8_t src[W * H + W * H / 2];
	uint8_t dst[DW * DH + DW * DH / 2];
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	for (int32_t y = 0; y < H; ++y)
	{
		for (int32_t x = 0; x < W; ++x)
		{
			src[y * W + x] = ((x + y) & 1) != 0 ? 200 : 0;
		}
	}
	for (int32_t i = 0; i < W * H / 2; i += 2)
	{
		src[W * H + i] = 90;
		src[W * H + i + 1] = 210;
	}
	memset(dst, 0, sizeof dst);
	const dd_image_view view = {.pixels = src, .stride = W, .width = W, .height = H, .format = DD_PIXEL_NV12};
	dd_image_slice out = {.pixels = dst, .stride = DW, .width = DW, .height = DH, .format = DD_PIXEL_NV12};
	DD_EXPECT_OK(t, draw_surface_area_downscale(view, &scratch, out));
	for (int32_t i = 0; i < DW * DH; ++i)
	{
		DD_EXPECT_EQ_U64(t, 100u, dst[i]);
	}
	for (int32_t i = 0; i < DW * DH / 2; i += 2)
	{
		DD_EXPECT_EQ_U64(t, 90u, dst[DW * DH + i]);
		DD_EXPECT_EQ_U64(t, 210u, dst[DW * DH + i + 1]);
	}
	out.width = 3;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_area_downscale(view, &scratch, out));
	DD_EXPECT_EQ_U64(t, 0, scratch.used);
	dd_arena_free(&scratch);
}

/* A two-sample ramp widened, a flat picture enlarged, and mixed resizes. */
static void bilinear_resize_packed_and_wide_surfaces(dd_test* t)
{
	dd_arena scratch;
	draw_test_picture ramp;
	draw_test_picture widened;
	draw_test_picture flat;
	draw_test_picture bigger;
	draw_test_picture mixed_source;
	draw_test_picture mixed;
	draw_test_picture wide;
	draw_test_picture wide_big;
	bool rising = true;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 2, 1, &ramp) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 4, 1, &widened) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 7, 5, &flat) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 31, 22, &bigger) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 16, 16, &mixed_source) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 32, 8, &mixed) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBX16, 4, 2, &wide) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBX16, 8, 2, &wide_big))
	{
		dd_arena_free(&scratch);
		return;
	}
	DD_EXPECT_OK(t, draw_surface_set_pixel(ramp.slice, 1, 0, 0xc8c8c8c8u));
	/* Sampling at centres and clamping the outer half sample keeps both ends exact. */
	DD_EXPECT_OK(t, draw_surface_bilinear_resize(view_of(&ramp), &scratch, widened.slice));
	DD_EXPECT_EQ_U64(t, 0u, draw_test_pixel(view_of(&widened), 0, 0));
	DD_EXPECT_EQ_U64(t, 0x32323232u, draw_test_pixel(view_of(&widened), 1, 0));
	DD_EXPECT_EQ_U64(t, 0x96969696u, draw_test_pixel(view_of(&widened), 2, 0));
	DD_EXPECT_EQ_U64(t, 0xc8c8c8c8u, draw_test_pixel(view_of(&widened), 3, 0));

	/* A flat picture survives any enlargement untouched, which a pair of weights not summing to 256 would shift. */
	DD_EXPECT_OK(t, draw_surface_clear(flat.slice, 0x4de98c13u));
	DD_EXPECT_OK(t, draw_surface_bilinear_resize(view_of(&flat), &scratch, bigger.slice));
	DD_EXPECT(t, every_pixel_is(&bigger, 0x4de98c13u));

	/* One axis growing while the other shrinks is what area_downscale refuses and bilinear takes. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_surface_area_downscale(view_of(&mixed_source), &scratch, mixed.slice));
	DD_EXPECT_OK(t, draw_surface_bilinear_resize(view_of(&mixed_source), &scratch, mixed.slice));

	for (int32_t y = 0; y < 2; ++y)
	{
		for (int32_t x = 0; x < 4; ++x)
		{
			draw_test_set_wide(wide.slice, x, y, 0, (uint16_t)(1000 * (x + 1) + 3 * y));
			draw_test_set_wide(wide.slice, x, y, 3, 0xffff);
		}
	}
	DD_EXPECT_OK(t, draw_surface_bilinear_resize(view_of(&wide), &scratch, wide_big.slice));
	for (int32_t x = 1; x < 8; ++x)
	{
		rising = rising && channel16(&wide_big, x, 0, 0) >= channel16(&wide_big, x - 1, 0, 0);
	}
	DD_EXPECT(t, rising);
	DD_EXPECT(t, channel16(&wide_big, 1, 0, 0) > 1000 && channel16(&wide_big, 1, 0, 0) < 2000);
	/* A destination of another format is refused. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, draw_surface_bilinear_resize(view_of(&wide), &scratch, mixed.slice));
	DD_EXPECT_EQ_U64(t, 0, scratch.used);

	draw_test_picture_free(&wide_big);
	draw_test_picture_free(&wide);
	draw_test_picture_free(&mixed);
	draw_test_picture_free(&mixed_source);
	draw_test_picture_free(&bigger);
	draw_test_picture_free(&flat);
	draw_test_picture_free(&widened);
	draw_test_picture_free(&ramp);
	dd_arena_free(&scratch);
}

/* The resizes take their weights from scratch: with each of its chunks refused, they fail and leave nothing live. */
typedef struct resize_case
{
	dd_image_view src;
	dd_image_slice dst;
	bool bilinear;
} resize_case;

static dd_status resize_with(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const resize_case* c = (const resize_case*)ctx;
	dd_arena scratch;
	dd_status s;
	(void)t;
	dd_arena_init_growable(&scratch, alloc, 256);
	s = c->bilinear ? draw_surface_bilinear_resize(c->src, &scratch, c->dst)
	                : draw_surface_area_downscale(c->src, &scratch, c->dst);
	dd_arena_free(&scratch);
	return s;
}

static void resizes_fail_cleanly_when_scratch_is_refused(dd_test* t)
{
	draw_test_picture src;
	draw_test_picture small;
	draw_test_picture large;
	resize_case c;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 33, 17, &src) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 9, 5, &small) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 70, 40, &large))
	{
		return;
	}
	draw_test_fill_random(src.slice, 77);
	c.src = view_of(&src);
	c.dst = small.slice;
	c.bilinear = false;
	dd_test_refuse_each(t, resize_with, &c);
	c.dst = large.slice;
	c.bilinear = true;
	dd_test_refuse_each(t, resize_with, &c);
	draw_test_picture_free(&large);
	draw_test_picture_free(&small);
	draw_test_picture_free(&src);
}

/* ---- Tone mapping ------------------------------------------------------------------------------------------- */

enum
{
	CUBE_SIDE = 5,
	CUBE_SAMPLES = CUBE_SIDE * CUBE_SIDE * CUBE_SIDE * 4
};

/* A cube of samples a side, each a varied function of its place and opaque, so the blend has real work to do. */
static void make_cube(uint16_t* rgba)
{
	const int size = CUBE_SIDE;
	for (int b = 0; b < size; ++b)
	{
		for (int g = 0; g < size; ++g)
		{
			for (int r = 0; r < size; ++r)
			{
				uint16_t* cell = rgba + (((size_t)b * (size_t)size + (size_t)g) * (size_t)size + (size_t)r) * 4;
				cell[0] = (uint16_t)((r * 65535 / (size - 1) + g * 1000) % 65536);
				cell[1] = (uint16_t)((g * 65535 / (size - 1) + b * 777) % 65536);
				cell[2] = (uint16_t)((b * 65535 / (size - 1) + r * 4321) % 65536);
				cell[3] = 65535;
			}
		}
	}
}

static void tone_map_refuses_and_blacks_out(dd_test* t)
{
	static uint16_t cube[CUBE_SAMPLES];
	static uint16_t signal[3 * 300];
	static uint32_t mapped[300];
	draw_tone_map map;
	draw_tone_map partial;
	draw_test_rng s = draw_test_rng_make(37);
	bool black = true;
	make_cube(cube);
	for (size_t i = 0; i < 3 * 300; ++i)
	{
		signal[i] = (uint16_t)(draw_test_rng_word(&s) & 0xffffu);
	}
	map.size = CUBE_SIDE;
	map.samples = ld_view_u16_make(cube, CUBE_SAMPLES);
	partial = map;
	partial.samples.len -= 1;
	for (size_t i = 0; i < 300; ++i)
	{
		mapped[i] = 1u;
	}
	DD_EXPECT_OK(t, draw_tone_map_apply(&partial, ld_view_u16_make(signal, 900), ld_slice_u32_make(mapped, 300)));
	for (size_t i = 0; i < 300; ++i)
	{
		black = black && mapped[i] == 0u;
	}
	DD_EXPECT(t, black);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 draw_tone_map_apply(&map, ld_view_u16_make(signal, 899), ld_slice_u32_make(mapped, 100)));
	/* Every mapped pixel is opaque. */
	DD_EXPECT_OK(t, draw_tone_map_apply(&map, ld_view_u16_make(signal, 900), ld_slice_u32_make(mapped, 300)));
	black = true;
	for (size_t i = 0; i < 300; ++i)
	{
		black = black && (mapped[i] >> 24) == 0xffu;
	}
	DD_EXPECT(t, black);
}

/* ---- Sizes -------------------------------------------------------------------------------------------------- */

static bool size_is(ld_size s, int32_t width, int32_t height)
{
	return s.width == width && s.height == height;
}

static void scale_dimensions_by_hand(dd_test* t)
{
	const ld_rect fitted = draw_scale_dimensions_to_rect(draw_test_size(640, 480), draw_test_rect(0, 0, 100, 50),
	                                                     false);
	DD_EXPECT(t, size_is(draw_scale_dimensions_to_square(draw_test_size(640, 480), 100, false), 100, 75));
	DD_EXPECT(t, size_is(draw_scale_dimensions_to_square(draw_test_size(640, 480), 0, false), 1, 1));
	DD_EXPECT(t, size_is(draw_scale_dimensions_to_square(draw_test_size(1, 1), 100, false), 100, 100));
	DD_EXPECT(t, size_is(draw_scale_dimensions_to_square(draw_test_size(1, 1), 100, true), 1, 1));
	DD_EXPECT(t, size_is(draw_scale_dimensions_to_size(draw_test_size(3, 7), draw_test_size(0, 5), false), 3, 7));
	DD_EXPECT(t, size_is(draw_scale_dimensions_to_size(draw_test_size(1920, 1080), draw_test_size(320, 240), false),
	                     320, 180));
	/* A scaled side is at least one. */
	DD_EXPECT(t,
	          size_is(draw_scale_dimensions_to_size(draw_test_size(1000, 3), draw_test_size(50, 2000), false), 50, 1));
	/* 640x480 in 100x50 is 67x50, centred. */
	DD_EXPECT(t, fitted.left == 16 && fitted.top == 0 && fitted.right == 83 && fitted.bottom == 50);
	DD_EXPECT_EQ_I64(t, 8, draw_calc_scale_down_factor(draw_test_size(1920, 1080), draw_test_size(100, 100)));
	DD_EXPECT_EQ_I64(t, 4, draw_calc_scale_down_factor(draw_test_size(1920, 1080), draw_test_size(300, 200)));
	DD_EXPECT_EQ_I64(t, 2, draw_calc_scale_down_factor(draw_test_size(3, 7), draw_test_size(1, 1)));
	DD_EXPECT_EQ_I64(t, 1, draw_calc_scale_down_factor(draw_test_size(640, 480), draw_test_size(0, 0)));
	DD_EXPECT_EQ_I64(t, 1, draw_calc_scale_down_factor(draw_test_size(1, 1), draw_test_size(1, 1)));
}

/* ---- Against an earlier implementation's surfaces ----------------------------------------------------------- */

static void golden_of(dd_test* t, const char* label, const draw_test_picture* p)
{
	draw_test_expect_golden(t, "surface", label, draw_test_picture_view(p));
}

static void premultiply_as_core(dd_test* t)
{
	surface_lcg gen = {13};
	draw_test_picture picture;
	if (!random_picture(t, 9, 6, DD_PIXEL_BGRA8, &gen, &picture))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_premultiply(picture.slice));
	golden_of(t, "as core premultiplies", &picture);
	DD_EXPECT_OK(t, draw_surface_unpremultiply(picture.slice));
	golden_of(t, "and unpremultiplied as core does", &picture);
	draw_test_picture_free(&picture);
}

static void convert_as_core(dd_test* t)
{
	surface_lcg gen = {31};
	draw_test_picture packed;
	draw_test_picture widened;
	draw_test_picture wide_out;
	draw_test_picture bytes_out;
	if (!random_picture(t, 11, 6, DD_PIXEL_BGRA8, &gen, &packed) ||
	    !random_picture(t, 11, 6, DD_PIXEL_RGBA16, &gen, &widened) ||
	    !draw_test_picture_make(t, DD_PIXEL_RGBA16, 11, 6, &wide_out) ||
	    !draw_test_picture_make(t, DD_PIXEL_BGRA8, 11, 6, &bytes_out))
	{
		return;
	}
	DD_EXPECT_OK(t, draw_surface_to_16_bit(view_of(&packed), wide_out.slice));
	DD_EXPECT_OK(t, draw_surface_to_8_bit(view_of(&widened), bytes_out.slice));
	golden_of(t, "widened as core widens", &wide_out);
	golden_of(t, "narrowed as core narrows", &bytes_out);
	draw_test_picture_free(&bytes_out);
	draw_test_picture_free(&wide_out);
	draw_test_picture_free(&widened);
	draw_test_picture_free(&packed);
}

static void area_downscale_as_core(dd_test* t)
{
	static const ld_size extents[4] = {{53, 29}, {211, 12}, {7, 97}, {210, 96}};
	surface_lcg gen = {41};
	dd_arena scratch;
	draw_test_picture picture;
	draw_test_picture wide_picture;
	draw_test_picture wide_out;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!random_picture(t, 211, 97, DD_PIXEL_BGRA8, &gen, &picture))
	{
		dd_arena_free(&scratch);
		return;
	}
	for (size_t i = 0; i < 4; ++i)
	{
		draw_test_picture out;
		char label[96];
		if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, extents[i].width, extents[i].height, &out))
		{
			continue;
		}
		DD_EXPECT_OK(t, draw_surface_area_downscale(view_of(&picture), &scratch, out.slice));
		(void)snprintf(label, sizeof label, "core's reduction to %dx%d is ours", (int)extents[i].width,
		               (int)extents[i].height);
		golden_of(t, label, &out);
		draw_test_picture_free(&out);
	}
	if (random_picture(t, 37, 23, DD_PIXEL_RGBA16, &gen, &wide_picture) &&
	    draw_test_picture_make(t, DD_PIXEL_RGBA16, 11, 7, &wide_out))
	{
		DD_EXPECT_OK(t, draw_surface_area_downscale(view_of(&wide_picture), &scratch, wide_out.slice));
		golden_of(t, "at sixteen bits, as core does", &wide_out);
		draw_test_picture_free(&wide_out);
	}
	draw_test_picture_free(&wide_picture);
	draw_test_picture_free(&picture);
	dd_arena_free(&scratch);
}

static void bilinear_resize_as_core(dd_test* t)
{
	static const ld_size packed_extents[3] = {{14, 11}, {4, 9}, {12, 3}};
	static const ld_size wide_extents[2] = {{7, 9}, {3, 2}};
	surface_lcg gen = {43};
	dd_arena scratch;
	draw_test_picture packed;
	draw_test_picture deep;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!random_picture(t, 9, 6, DD_PIXEL_BGRA8, &gen, &packed) ||
	    !random_picture(t, 5, 4, DD_PIXEL_RGBA16, &gen, &deep))
	{
		dd_arena_free(&scratch);
		return;
	}
	for (size_t i = 0; i < 3; ++i)
	{
		draw_test_picture out;
		char label[96];
		if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, packed_extents[i].width, packed_extents[i].height, &out))
		{
			continue;
		}
		DD_EXPECT_OK(t, draw_surface_bilinear_resize(view_of(&packed), &scratch, out.slice));
		(void)snprintf(label, sizeof label, "packed resize to %dx%d is core's", (int)packed_extents[i].width,
		               (int)packed_extents[i].height);
		golden_of(t, label, &out);
		draw_test_picture_free(&out);
	}
	for (size_t i = 0; i < 2; ++i)
	{
		draw_test_picture out;
		char label[96];
		if (!draw_test_picture_make(t, DD_PIXEL_RGBA16, wide_extents[i].width, wide_extents[i].height, &out))
		{
			continue;
		}
		DD_EXPECT_OK(t, draw_surface_bilinear_resize(view_of(&deep), &scratch, out.slice));
		(void)snprintf(label, sizeof label, "wide resize to %dx%d is core's", (int)wide_extents[i].width,
		               (int)wide_extents[i].height);
		golden_of(t, label, &out);
		draw_test_picture_free(&out);
	}
	draw_test_picture_free(&deep);
	draw_test_picture_free(&packed);
	dd_arena_free(&scratch);
}

/* A signal drawn from the generator, and a wide picture of the generator's next rows. */
static void tone_map_as_core(dd_test* t)
{
	static uint16_t cube[CUBE_SAMPLES];
	static uint16_t signal[3 * 300];
	static uint32_t mapped[300];
	surface_lcg gen = {37};
	draw_tone_map map;
	dd_image_view row;
	draw_test_picture picture;
	draw_test_picture out;
	make_cube(cube);
	for (size_t i = 0; i < 3 * 300; ++i)
	{
		signal[i] = (uint16_t)(lcg_word(&gen) & 0xffffu);
	}
	map.size = CUBE_SIDE;
	map.samples = ld_view_u16_make(cube, CUBE_SAMPLES);
	DD_EXPECT_OK(t, draw_tone_map_apply(&map, ld_view_u16_make(signal, 900), ld_slice_u32_make(mapped, 300)));
	memset(&row, 0, sizeof row);
	row.pixels = (const uint8_t*)mapped;
	row.stride = (ptrdiff_t)sizeof mapped;
	row.width = 300;
	row.height = 1;
	row.format = DD_PIXEL_BGRA8;
	draw_test_expect_golden(t, "surface", "as core's plain arithmetic maps it", row);
	if (random_picture(t, 6, 5, DD_PIXEL_RGBA16, &gen, &picture) &&
	    draw_test_picture_make(t, DD_PIXEL_BGRX8, 6, 5, &out))
	{
		DD_EXPECT_OK(t, draw_surface_tone_map(&map, view_of(&picture), out.slice));
		golden_of(t, "to an opaque BGRX8 picture, as core maps it", &out);
		draw_test_picture_free(&out);
	}
	draw_test_picture_free(&picture);
}

static uint64_t digest_i32(uint64_t digest, int32_t value)
{
	uint8_t bytes[4];
	const uint32_t v = (uint32_t)value;
	bytes[0] = (uint8_t)(v & 0xffu);
	bytes[1] = (uint8_t)(v >> 8 & 0xffu);
	bytes[2] = (uint8_t)(v >> 16 & 0xffu);
	bytes[3] = (uint8_t)(v >> 24 & 0xffu);
	return draw_test_digest(digest, dd_view_u8_make(bytes, sizeof bytes));
}

/* draw_scale_dimensions_to_* in its three forms over a grid of sizes, limits and flags, and
   draw_calc_scale_down_factor: each answer's sides in order, digested. */
static void scale_dimensions_as_core(dd_test* t)
{
	static const ld_size dims_list[6] = {{1, 1}, {3, 7}, {640, 480}, {1920, 1080}, {7, 1000}, {1000, 3}};
	static const int32_t limits[5] = {0, 1, 5, 100, 4096};
	static const ld_size limit_sizes[4] = {{0, 5}, {1, 1}, {320, 240}, {50, 2000}};
	static const ld_rect limit_rects[3] = {{0, 0, 100, 50}, {10, 20, 10, 40}, {-30, 5, 70, 25}};
	static const ld_size outs[6] = {{0, 0}, {1, 1}, {2, 2}, {100, 100}, {300, 200}, {1000, 2}};
	uint64_t scaled = draw_test_digest_start();
	uint64_t factors = draw_test_digest_start();
	for (size_t d = 0; d < 6; ++d)
	{
		for (int up = 0; up < 2; ++up)
		{
			const bool dont_scale_up = up != 0;
			for (size_t i = 0; i < 5; ++i)
			{
				const ld_size got = draw_scale_dimensions_to_square(dims_list[d], limits[i], dont_scale_up);
				scaled = digest_i32(digest_i32(scaled, got.width), got.height);
			}
			for (size_t i = 0; i < 4; ++i)
			{
				const ld_size got = draw_scale_dimensions_to_size(dims_list[d], limit_sizes[i], dont_scale_up);
				scaled = digest_i32(digest_i32(scaled, got.width), got.height);
			}
			for (size_t i = 0; i < 3; ++i)
			{
				const ld_rect got = draw_scale_dimensions_to_rect(dims_list[d], limit_rects[i], dont_scale_up);
				scaled = digest_i32(digest_i32(digest_i32(digest_i32(scaled, got.left), got.top), got.right),
				                    got.bottom);
			}
		}
	}
	for (size_t d = 0; d < 6; ++d)
	{
		for (size_t o = 0; o < 6; ++o)
		{
			factors = digest_i32(factors, draw_calc_scale_down_factor(dims_list[d], outs[o]));
		}
	}
	draw_test_expect_golden_digest(t, "surface.digest", "scale_dimensions", scaled);
	draw_test_expect_golden_digest(t, "surface.digest", "calc_scale_down_factor", factors);
}

/* Overlapping self-copies downward, upward and rightward preserve every source pixel. */
static void draw_overlapping_downward_preserves_every_row(dd_test* t)
{
	draw_test_picture surface;
	if (!draw_test_picture_make(t, DD_PIXEL_BGRA8, 6, 8, &surface))
	{
		return;
	}
	for (int32_t y = 0; y < 8; ++y)
	{
		for (int32_t x = 0; x < 6; ++x)
		{
			DD_EXPECT_OK(t, draw_surface_set_pixel(surface.slice, x, y, tagged(x, y)));
		}
	}
	/* Downward overlap: rows 0..4 shifted down to rows 2..6 in place. */
	DD_EXPECT_OK(t, draw_surface_draw(surface.slice, view_of(&surface), draw_test_point(0, 2),
	                                  draw_test_rect(0, 0, 6, 5)));
	for (int32_t y = 0; y < 5; ++y)
	{
		for (int32_t x = 0; x < 6; ++x)
		{
			DD_EXPECT_EQ_U64(t, tagged(x, y), pixel_at(t, &surface, x, y + 2));
		}
	}
	DD_EXPECT_EQ_U64(t, tagged(0, 0), pixel_at(t, &surface, 0, 0));
	DD_EXPECT_EQ_U64(t, tagged(5, 7), pixel_at(t, &surface, 5, 7));

	/* Upward overlap: rows 2..6 shifted back up to rows 0..4. */
	DD_EXPECT_OK(t, draw_surface_draw(surface.slice, view_of(&surface), draw_test_point(0, 0),
	                                  draw_test_rect(0, 2, 6, 7)));
	for (int32_t y = 0; y < 5; ++y)
	{
		for (int32_t x = 0; x < 6; ++x)
		{
			DD_EXPECT_EQ_U64(t, tagged(x, y), pixel_at(t, &surface, x, y));
		}
	}
	draw_test_picture_free(&surface);
}

/* Tiled quarter-turns across multiple 32x32 tiles and partial remainder tiles place every pixel. */
static void transform_tiled_larger_surface_matches_every_pixel(dd_test* t)
{
	surface_lcg gen = {71};
	draw_test_picture picture;
	const size_t bytes = draw_pixel_size(DD_PIXEL_BGRX8);
	if (!random_picture(t, 41, 37, DD_PIXEL_BGRX8, &gen, &picture))
	{
		return;
	}
	for (int turn = DRAW_SIMPLE_FLIP_H; turn <= DRAW_SIMPLE_ROT_270; ++turn)
	{
		const draw_simple_transform tr = (draw_simple_transform)turn;
		const bool swaps = draw_simple_transform_swaps(tr);
		draw_test_picture turned;
		bool placed = true;
		if (!draw_test_picture_make(t, DD_PIXEL_BGRX8, swaps ? 37 : 41, swaps ? 41 : 37, &turned))
		{
			continue;
		}
		DD_EXPECT_OK(t, draw_surface_transform(view_of(&picture), tr, turned.slice));
		for (int32_t y = 0; y < turned.slice.height; ++y)
		{
			for (int32_t x = 0; x < turned.slice.width; ++x)
			{
				int32_t sx = 0;
				int32_t sy = 0;
				turned_from(tr, 41, 37, x, y, &sx, &sy);
				placed = placed &&
				         memcmp(turned.slice.pixels + (ptrdiff_t)y * turned.slice.stride + (size_t)x * bytes,
				                picture.slice.pixels + (ptrdiff_t)sy * picture.slice.stride + (size_t)sx * bytes,
				                bytes) == 0;
			}
		}
		DD_EXPECT(t, placed);
		draw_test_picture_free(&turned);
	}
	draw_test_picture_free(&picture);
}

static const dd_test_case surface_cases[] = {
	{"layout_pads_rows_to_sixteen_bytes", layout_pads_rows_to_sixteen_bytes},
	{"make_zeroes_the_callers_memory", make_zeroes_the_callers_memory},
	{"copy_takes_a_view_at_its_own_stride", copy_takes_a_view_at_its_own_stride},
	{"copy_a_rectangle_of_a_surface", copy_a_rectangle_of_a_surface},
	{"draw_only_inside_both_surfaces", draw_only_inside_both_surfaces},
	{"draw_overlapping_downward_preserves_every_row", draw_overlapping_downward_preserves_every_row},
	{"reject_draw_locations_that_overflow", reject_draw_locations_that_overflow},
	{"transform_surfaces_for_every_orientation", transform_surfaces_for_every_orientation},
	{"transform_tiled_larger_surface_matches_every_pixel", transform_tiled_larger_surface_matches_every_pixel},
	{"orientation_names_its_turn", orientation_names_its_turn},
	{"premultiply_and_unpremultiply_alpha", premultiply_and_unpremultiply_alpha},
	{"swap_red_and_blue_and_keep_the_fourth_byte", swap_red_and_blue_and_keep_the_fourth_byte},
	{"clear_set_and_get_pixels_of_packed_and_wide_surfaces", clear_set_and_get_pixels_of_packed_and_wide_surfaces},
	{"compare_pixels", compare_pixels},
	{"convert_between_eight_and_sixteen_bits", convert_between_eight_and_sixteen_bits},
	{"area_downscale_packed_and_wide_surfaces", area_downscale_packed_and_wide_surfaces},
	{"area_downscale_nv12_plane_by_plane", area_downscale_nv12_plane_by_plane},
	{"bilinear_resize_packed_and_wide_surfaces", bilinear_resize_packed_and_wide_surfaces},
	{"resizes_fail_cleanly_when_scratch_is_refused", resizes_fail_cleanly_when_scratch_is_refused},
	{"tone_map_refuses_and_blacks_out", tone_map_refuses_and_blacks_out},
	{"scale_dimensions_by_hand", scale_dimensions_by_hand},
};

const dd_test_suite draw_surface_suite = {"draw.surface", surface_cases,
                                          sizeof surface_cases / sizeof surface_cases[0]};

static const dd_test_case surface_golden_cases[] = {
	{"premultiply_as_core", premultiply_as_core},
	{"convert_as_core", convert_as_core},
	{"area_downscale_as_core", area_downscale_as_core},
	{"bilinear_resize_as_core", bilinear_resize_as_core},
	{"tone_map_as_core", tone_map_as_core},
	{"scale_dimensions_as_core", scale_dimensions_as_core},
};

const dd_test_suite draw_surface_golden_suite = {"golden.draw.surface", surface_golden_cases,
                                                 sizeof surface_golden_cases / sizeof surface_golden_cases[0]};

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: draw's pixel surfaces. A picture is dd.h's: read through a dd_image_view, written through a dd_image_slice,
// in pixels the caller owns - a surface's size comes from draw_surface_layout, and draw_surface_make lays it over the
// caller's memory. The operations read one picture and write another the caller passes, sized for the result: copies,
// turns, premultiplication, channel swaps, conversion between eight and sixteen bits, area and bilinear resizing, pixel
// comparison and tone mapping, with the size arithmetic beside them. None allocates; a call that needs working memory
// takes a scratch arena and gives it back before it returns. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_SURFACE_H
#define LIBDESKTOP_DRAW_SURFACE_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* How a source is sampled where its pixels do not map one to one. */
typedef enum draw_sampler
{
	DRAW_SAMPLER_POINT = 0,
	DRAW_SAMPLER_BILINEAR = 1,
	DRAW_SAMPLER_BICUBIC = 2
} draw_sampler;

enum
{
	DRAW_SAMPLER_COUNT = 3
};

/* ---- Pixels ------------------------------------------------------------------------------------------------- */

/* Bytes one pixel of a surface takes: 4 for BGRX8 and BGRA8, 8 for RGBX16 and RGBA16, 1 for GRAY8, and 0 for the
   planar NV12 and P010, which a surface does not hold. */
static inline size_t draw_pixel_size(dd_pixel_format format)
{
	size_t bytes = 0;
	switch (format)
	{
	case DD_PIXEL_BGRX8:
	case DD_PIXEL_BGRA8: bytes = 4; break;
	case DD_PIXEL_RGBX16:
	case DD_PIXEL_RGBA16: bytes = 8; break;
	case DD_PIXEL_GRAY8: bytes = 1; break;
	case DD_PIXEL_NV12:
	case DD_PIXEL_P010: bytes = 0; break;
	}
	return bytes;
}

/* Whether a pixel is four contiguous bytes, blue first. */
static inline bool draw_pixel_is_packed(dd_pixel_format format)
{
	return format == DD_PIXEL_BGRX8 || format == DD_PIXEL_BGRA8;
}

/* Whether a pixel is four 16-bit channels, red first. */
static inline bool draw_pixel_is_wide(dd_pixel_format format)
{
	return format == DD_PIXEL_RGBX16 || format == DD_PIXEL_RGBA16;
}

/* Whether the fourth channel is alpha rather than padding. */
static inline bool draw_pixel_has_alpha(dd_pixel_format format)
{
	return format == DD_PIXEL_BGRA8 || format == DD_PIXEL_RGBA16;
}

/* ---- Surfaces in the caller's memory ------------------------------------------------------------------------ */

/* The stride and the whole size, in bytes, of a surface of width by height pixels in format, its rows padded to 16
   bytes. False, writing nothing, for a planar format, a size below one, or one that does not fit. */
bool draw_surface_layout(dd_pixel_format format, int32_t width, int32_t height, size_t* stride, size_t* size);

/* A surface laid out as draw_surface_layout says, over memory, which the caller owns and which must outlive every use
   of the slice; best aligned to 16. Its bytes are zeroed. DD_INVALID_ARGUMENT for what draw_surface_layout refuses;
   DD_TOO_SMALL, writing nothing, when memory is shorter than the size. */
dd_status draw_surface_make(dd_slice_u8 memory, dd_pixel_format format, int32_t width, int32_t height,
                            dd_image_slice* out);

/* ---- Turns -------------------------------------------------------------------------------------------------- */

/* The turns a picture takes. DRAW_SIMPLE_NONE is no turn at all. */
typedef enum draw_simple_transform
{
	DRAW_SIMPLE_NONE = 0,
	DRAW_SIMPLE_FLIP_H = 1,
	DRAW_SIMPLE_ROT_180 = 2,
	DRAW_SIMPLE_FLIP_V = 3,
	DRAW_SIMPLE_TRANSPOSE = 4,
	DRAW_SIMPLE_ROT_90 = 5,
	DRAW_SIMPLE_TRANSVERSE = 6,
	DRAW_SIMPLE_ROT_270 = 7
} draw_simple_transform;

enum
{
	DRAW_SIMPLE_TRANSFORM_COUNT = 8
};

/* The turn that shows a picture stored with orientation o as o says. */
static inline draw_simple_transform draw_orientation_transform(dd_orientation o)
{
	draw_simple_transform t = DRAW_SIMPLE_NONE;
	switch (o)
	{
	case DD_ORIENTATION_NONE:
	case DD_ORIENTATION_TOP_LEFT: t = DRAW_SIMPLE_NONE; break;
	case DD_ORIENTATION_TOP_RIGHT: t = DRAW_SIMPLE_FLIP_H; break;
	case DD_ORIENTATION_BOTTOM_RIGHT: t = DRAW_SIMPLE_ROT_180; break;
	case DD_ORIENTATION_BOTTOM_LEFT: t = DRAW_SIMPLE_FLIP_V; break;
	case DD_ORIENTATION_LEFT_TOP: t = DRAW_SIMPLE_TRANSPOSE; break;
	case DD_ORIENTATION_RIGHT_TOP: t = DRAW_SIMPLE_ROT_270; break;
	case DD_ORIENTATION_RIGHT_BOTTOM: t = DRAW_SIMPLE_TRANSVERSE; break;
	case DD_ORIENTATION_LEFT_BOTTOM: t = DRAW_SIMPLE_ROT_90; break;
	}
	return t;
}

/* Whether t turns a picture a quarter turn either way, which swaps its width and height. */
static inline bool draw_simple_transform_swaps(draw_simple_transform t)
{
	return t == DRAW_SIMPLE_TRANSPOSE || t == DRAW_SIMPLE_ROT_90 || t == DRAW_SIMPLE_TRANSVERSE ||
	       t == DRAW_SIMPLE_ROT_270;
}

/* ---- Operations --------------------------------------------------------------------------------------------- */

/* A call that cannot do what it is asked - a picture it cannot use, a format it does not take, a destination of the
   wrong size or format, a rectangle out of range - returns DD_INVALID_ARGUMENT and writes nothing. Colour operations
   take packed and wide pictures; copies and draws take any two pictures of one pixel size, so grey coverage pages move
   as well. A destination does not overlap its source unless a call says it may. */

/* The rectangle r of src copied into dst, which is r's size and src's format. r must be non-empty and inside src. */
dd_status draw_surface_copy(dd_image_view src, ld_rect r, dd_image_slice dst);

/* Copies src_rect of src into dst with its top left at the point at. The rectangle must lie inside src and the copy
   inside dst; the two may overlap. Nothing is drawn on refusal. */
dd_status draw_surface_draw(dd_image_slice dst, dd_image_view src, ld_point at, ld_rect src_rect);

/* The pixels of src turned or mirrored as t names into dst, of src's format: src's size, or its width and height
   swapped where draw_simple_transform_swaps(t). Packed and wide only. DRAW_SIMPLE_NONE asks for no turn and is
   refused. */
dd_status draw_surface_transform(dd_image_view src, draw_simple_transform t, dd_image_slice dst);

/* Premultiplies a BGRA8 picture's colour by its alpha, or divides it back out, in place. Other formats are refused. */
dd_status draw_surface_premultiply(dd_image_slice s);
dd_status draw_surface_unpremultiply(dd_image_slice s);

/* Swaps red and blue in every pixel of a packed picture, in place, and keeps its fourth byte. */
dd_status draw_surface_swap_rb(dd_image_slice s);

/* Writes colour, 0xAARRGGBB, into every pixel; a wide picture takes each channel as a byte times 257, and its fourth
   channel 65535 where the format has no alpha. */
dd_status draw_surface_clear(dd_image_slice s, uint32_t colour);
dd_status draw_surface_set_pixel(dd_image_slice s, int32_t x, int32_t y, uint32_t colour);

/* The colour at x and y, 0xAARRGGBB, a wide picture's channels rounded to bytes. */
dd_status draw_surface_get_pixel(dd_image_view s, int32_t x, int32_t y, uint32_t* out);

/* How two pictures' pixels compare. Unknown when either is null, the two are of different layouts (any two packed
   formats share one), or either holds no pixels of a surface format; not equal when their sizes differ; equal when
   both are empty; otherwise their rows' pixel bytes are compared. */
typedef enum draw_pixel_difference
{
	DRAW_DIFFERENCE_UNKNOWN = 0,
	DRAW_DIFFERENCE_EQUAL = 1,
	DRAW_DIFFERENCE_NOT_EQUAL = 2
} draw_pixel_difference;

draw_pixel_difference draw_surface_pixel_difference(const dd_image_view* a, const dd_image_view* b);

/* The area average of src reduced into dst, of src's format: a reduction only, so dst is no larger than src on either
   side. Packed and wide pixels, and NV12 - its luma alone and its chroma pairs at half the extent, U apart from V - to
   an even size, as each pair covers two by two luma samples; P010 and an odd NV12 size are DD_INVALID_ARGUMENT. scratch
   holds the weights and a row of sums, and is given back. DD_NO_MEMORY when scratch refuses them. */
dd_status draw_surface_area_downscale(dd_image_view src, dd_arena* scratch, dd_image_slice dst);

/* src resized into dst by bilinear interpolation, of src's format: for an enlargement, and for a resize that grows one
   side and shrinks the other. scratch holds the weights, and is given back. */
dd_status draw_surface_bilinear_resize(dd_image_view src, dd_arena* scratch, dd_image_slice dst);

/* A wide picture's channels rounded to the nearest byte into dst, BGRA8 where src has alpha and BGRX8 where it has not;
   a packed src is copied into a dst of its own format. Of src's size. */
dd_status draw_surface_to_8_bit(dd_image_view src, dd_image_slice dst);

/* A packed picture's bytes widened to sixteen bits into dst, each times 257, RGBA16 where src has alpha and RGBX16
   where it has not; a wide src is copied into a dst of its own format. Of src's size. */
dd_status draw_surface_to_16_bit(dd_image_view src, dd_image_slice dst);

/* ---- Tone mapping ------------------------------------------------------------------------------------------- */

/* A tone-mapping cube: size by size by size RGBA samples of sixteen bits, red varying fastest, then green, then blue.
   A cube below two a side, or with fewer samples than that takes, is incomplete and maps every pixel to zero. The
   samples are the caller's, read during a call. */
typedef struct draw_tone_map
{
	int32_t size;
	dd_view_u16 samples;
} draw_tone_map;

/* Maps each pixel of R'G'B' signal in rgb48, three samples a pixel, through map into out as 0xffRRGGBB. rgb48 holds
   three samples for each pixel of out; otherwise DD_INVALID_ARGUMENT. */
dd_status draw_tone_map_apply(const draw_tone_map* map, dd_view_u16 rgb48, dd_slice_u32 out);

/* The wide picture src mapped through map into dst, a BGRX8 picture of its size. */
dd_status draw_surface_tone_map(const draw_tone_map* map, dd_image_view src, dd_image_slice dst);

/* ---- Sizes -------------------------------------------------------------------------------------------------- */

/* dims fitted within a square of side limit, within a size, or within a rectangle, which centres it. With
   dont_scale_up a size that already fits is returned as it is. A scaled side is at least one; an empty size or
   rectangle limit leaves dims as they are, while a non-positive square limit scales to 1x1. */
ld_size draw_scale_dimensions_to_square(ld_size dims, int32_t limit, bool dont_scale_up);
ld_size draw_scale_dimensions_to_size(ld_size dims, ld_size limit, bool dont_scale_up);
ld_rect draw_scale_dimensions_to_rect(ld_size dims, ld_rect limit, bool dont_scale_up);

/* 8, 4 or 2 when dims_in divides down to at least size_out on both sides, the largest first; otherwise 1, which a
   size_out of zero on both sides always gives. */
int32_t draw_calc_scale_down_factor(ld_size dims_in, ld_size size_out);

#ifdef __cplusplus
}
#endif

#endif

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: planar pictures - NV12 and P010 - as RGB: the matrix a picture's description gives, and its conversion to
// packed pixels for the rasteriser, each chroma sample interpolated where its siting puts it.

#include "yuv.h"

#include "libdesktop/draw/replay.h"

#include <string.h>

draw_yuv_params draw_yuv_params_of(const dd_image_view* view)
{
	const bool rec709 = view->matrix == DD_YUV_BT709;
	const bool rec2020 = view->matrix == DD_YUV_BT2020;
	const bool full = !view->limited_range;
	const double kr = rec709 ? 0.2126 : rec2020 ? 0.2627 : 0.299;
	const double kb = rec709 ? 0.0722 : rec2020 ? 0.0593 : 0.114;
	const double kg = 1.0 - kr - kb;
	const double y = full ? 1.0 : 255.0 / 219.0;
	const double black = full ? 0.0 : 16.0 / 219.0;
	const double chroma = full ? 1.0 : 255.0 / 224.0;
	const double vr = chroma * 2.0 * (1.0 - kr);
	const double ug = -chroma * 2.0 * kb * (1.0 - kb) / kg;
	const double vg = -chroma * 2.0 * kr * (1.0 - kr) / kg;
	const double ub = chroma * 2.0 * (1.0 - kb);
	/* R16_UNORM divides the high-aligned P010 word by 65535, not 1023 * 64. */
	const double norm = view->format == DD_PIXEL_P010 ? 65535.0 / 65472.0 : 1.0;
	const dd_chroma_siting siting = view->siting;
	const bool left = siting == DD_CHROMA_LEFT || siting == DD_CHROMA_TOP_LEFT || siting == DD_CHROMA_BOTTOM_LEFT;
	const bool top = siting == DD_CHROMA_TOP || siting == DD_CHROMA_TOP_LEFT;
	const bool bottom = siting == DD_CHROMA_BOTTOM || siting == DD_CHROMA_BOTTOM_LEFT;
	return (draw_yuv_params){{{(float)(y * norm), 0.0f, (float)(vr * norm), (float)(-black - vr * 0.5)},
	                          {(float)(y * norm), (float)(ug * norm), (float)(vg * norm),
	                           (float)(-black - (ug + vg) * 0.5)},
	                          {(float)(y * norm), (float)(ub * norm), 0.0f, (float)(-black - ub * 0.5)}},
	                         left ? 0.5f : 0.0f,
	                         top      ? 0.5f
	                         : bottom ? -0.5f
	                                  : 0.0f,
	                         {0}};
}

static float draw_yuv_sample(const uint8_t* row, size_t x, bool wide)
{
	if (!wide)
	{
		return (float)row[x] * (1.0f / 255.0f);
	}
	uint16_t value;
	memcpy(&value, row + x * 2, sizeof value);
	return (float)value * (1.0f / 65535.0f);
}

static float draw_yuv_lerp(float a, float b, float t)
{
	return a + (b - a) * t;
}

typedef struct draw_yuv_axis
{
	size_t first;
	size_t second;
	float t;
} draw_yuv_axis;

static draw_yuv_axis draw_yuv_at(size_t pixel, size_t last, float shift)
{
	size_t first = pixel / 2;
	float part = (pixel % 2 != 0 ? 0.25f : -0.25f) + shift * 0.5f;
	if (part < 0.0f)
	{
		if (first == 0)
		{
			return (draw_yuv_axis){0};
		}
		--first;
		part += 1.0f;
	}
	return (draw_yuv_axis){first, first < last ? first + 1 : first, part};
}

static uint8_t draw_yuv_byte(const float m[4], float y, float u, float v)
{
	const float f = m[0] * y + m[1] * u + m[2] * v + m[3];
	return f <= 0.0f ? 0 : f >= 1.0f ? 255 : (uint8_t)(f * 255.0f + 0.5f);
}

dd_status draw_yuv_bgrx(const dd_image_view* view, dd_arena* scratch, dd_image_view* out)
{
	if (view == NULL || scratch == NULL || out == NULL || view->width <= 0 || view->height <= 0 ||
	    view->pixels == NULL || view->stride < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (view->format != DD_PIXEL_NV12 && view->format != DD_PIXEL_P010)
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t w = (size_t)view->width;
	const size_t h = (size_t)view->height;
	const bool wide = view->format == DD_PIXEL_P010;
	const size_t sample = wide ? 2 : 1;
	const size_t pairs = (w + 1) / 2;
	const size_t chroma_rows = (h + 1) / 2;
	size_t luma_row;
	size_t chroma_row;
	size_t luma_span;
	size_t chroma_span;
	if (!dd_mul_size(w, sample, &luma_row) || !dd_mul_size(pairs * 2, sample, &chroma_row) ||
	    (size_t)view->stride < luma_row || !dd_mul_size(h, (size_t)view->stride, &luma_span) ||
	    luma_span > (size_t)PTRDIFF_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	// A chroma plane the view does not name follows the luma at its stride.
	const uint8_t* const chroma = view->chroma != NULL ? view->chroma : view->pixels + luma_span;
	const ptrdiff_t chroma_stride = view->chroma != NULL ? view->chroma_stride : view->stride;
	if (chroma_stride < 0 || (size_t)chroma_stride < chroma_row ||
	    !dd_mul_size(chroma_rows, (size_t)chroma_stride, &chroma_span) || chroma_span > (size_t)PTRDIFF_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t count;
	size_t bytes;
	if (!dd_mul_size(w, h, &count) || !dd_mul_size(count, 4, &bytes) || w > (size_t)PTRDIFF_MAX / 4)
	{
		return DD_NO_MEMORY;
	}
	uint8_t* packed = dd_arena_alloc_uninit(scratch, bytes, _Alignof(uint32_t));
	if (packed == NULL)
	{
		return DD_NO_MEMORY;
	}

	const draw_yuv_params params = draw_yuv_params_of(view);
	const size_t max_x = (w - 1) / 2;
	const size_t max_y = (h - 1) / 2;
	for (size_t row = 0; row < h; ++row)
	{
		const draw_yuv_axis cy = draw_yuv_at(row, max_y, params.chroma_y);
		const uint8_t* ua = chroma + cy.first * (size_t)chroma_stride;
		const uint8_t* ub = chroma + cy.second * (size_t)chroma_stride;
		const uint8_t* luma = view->pixels + row * (size_t)view->stride;
		uint8_t* dst = packed + row * w * 4;
		for (size_t x = 0; x < w; ++x, dst += 4)
		{
			const draw_yuv_axis cx = draw_yuv_at(x, max_x, params.chroma_x);
			float uv[2];
			for (size_t i = 0; i < 2; ++i)
			{
				const size_t a = cx.first * 2 + i;
				const size_t b = cx.second * 2 + i;
				const float u0 = draw_yuv_lerp(draw_yuv_sample(ua, a, wide), draw_yuv_sample(ua, b, wide), cx.t);
				const float u1 = draw_yuv_lerp(draw_yuv_sample(ub, a, wide), draw_yuv_sample(ub, b, wide), cx.t);
				uv[i] = draw_yuv_lerp(u0, u1, cy.t);
			}
			const float y = draw_yuv_sample(luma, x, wide);
			dst[0] = draw_yuv_byte(params.rgb[2], y, uv[0], uv[1]);
			dst[1] = draw_yuv_byte(params.rgb[1], y, uv[0], uv[1]);
			dst[2] = draw_yuv_byte(params.rgb[0], y, uv[0], uv[1]);
			dst[3] = 255;
		}
	}
	*out = (dd_image_view){.pixels = packed,
	                       .stride = (ptrdiff_t)(w * 4),
	                       .width = view->width,
	                       .height = view->height,
	                       .format = DD_PIXEL_BGRX8,
	                       .orientation = view->orientation};
	return DD_OK;
}

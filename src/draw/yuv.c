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
	const bool wide = view->format == DD_PIXEL_P010;
	/* Studio range is 16 to 235 and 240 of 255, or 64 to 940 and 960 of 1023; neutral chroma is the code 128 or 512. */
	const double y = full ? 1.0 : wide ? 1023.0 / 876.0 : 255.0 / 219.0;
	const double black = full ? 0.0 : 16.0 / 219.0;
	const double chroma = full ? 1.0 : wide ? 1023.0 / 896.0 : 255.0 / 224.0;
	const double centre = wide ? 512.0 / 1023.0 : 128.0 / 255.0;
	const double vr = chroma * 2.0 * (1.0 - kr);
	const double ug = -chroma * 2.0 * kb * (1.0 - kb) / kg;
	const double vg = -chroma * 2.0 * kr * (1.0 - kr) / kg;
	const double ub = chroma * 2.0 * (1.0 - kb);
	/* R16_UNORM divides the high-aligned P010 word by 65535, not 1023 * 64. */
	const double norm = wide ? 65535.0 / 65472.0 : 1.0;
	const dd_chroma_siting siting = view->siting;
	const bool left = siting == DD_CHROMA_LEFT || siting == DD_CHROMA_TOP_LEFT || siting == DD_CHROMA_BOTTOM_LEFT;
	const bool top = siting == DD_CHROMA_TOP || siting == DD_CHROMA_TOP_LEFT;
	const bool bottom = siting == DD_CHROMA_BOTTOM || siting == DD_CHROMA_BOTTOM_LEFT;
	return (draw_yuv_params){{{(float)(y * norm), 0.0f, (float)(vr * norm), (float)(-black - vr * centre)},
	                          {(float)(y * norm), (float)(ug * norm), (float)(vg * norm),
	                           (float)(-black - (ug + vg) * centre)},
	                          {(float)(y * norm), (float)(ub * norm), 0.0f, (float)(-black - ub * centre)}},
	                         left ? 0.5f : 0.0f,
	                         top      ? 0.5f
	                         : bottom ? -0.5f
	                                  : 0.0f,
	                         {0}};
}

enum
{
	// The pixels a row is converted in at a time: its sited chroma is built on the stack for each.
	DRAW_YUV_CHUNK = 256,
	// The rows a band takes: enough that a task outweighs its dispatch, few enough that every worker has some.
	DRAW_YUV_BAND_ROWS = 16
};

// Where a chroma sample lies between two pairs: the first's index and the weight of the second, from 0 to 1.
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

// The two taps a column's chroma takes, from the pairs before, at and after its own: the even column's, then the odd's.
typedef struct draw_yuv_taps
{
	float w[2][3];
} draw_yuv_taps;

static draw_yuv_taps draw_yuv_columns(float shift)
{
	draw_yuv_taps taps;
	memset(&taps, 0, sizeof taps);
	for (size_t odd = 0; odd < 2; ++odd)
	{
		const float part = (odd != 0 ? 0.25f : -0.25f) + shift * 0.5f;
		if (part < 0.0f)
		{
			taps.w[odd][0] = -part;
			taps.w[odd][1] = 1.0f + part;
		}
		else
		{
			taps.w[odd][1] = 1.0f - part;
			taps.w[odd][2] = part;
		}
	}
	return taps;
}

typedef struct draw_yuv_job
{
	const draw_kernels* kernels;
	const uint8_t* luma;
	ptrdiff_t stride;
	const uint8_t* chroma;
	ptrdiff_t chroma_stride;
	uint8_t* packed;
	size_t width;
	size_t height;
	bool wide;
	float norm;
	draw_yuv_params params;
	draw_yuv_taps taps;
} draw_yuv_job;

static float draw_yuv_sample(const uint8_t* row, size_t index, bool wide, float norm)
{
	if (!wide)
	{
		return (float)row[index] * norm;
	}
	uint16_t value;
	memcpy(&value, row + index * 2, sizeof value);
	return (float)value * norm;
}

// Pixels x0 to x1 of a row: each pixel's chroma pair sited between the two chroma rows, then the row through the kernel.
static void draw_yuv_chunk(const draw_yuv_job* job, size_t row, const draw_yuv_axis* cy, size_t x0, size_t x1)
{
	// The pairs the chunk's columns reach, each a column before and after its own, held to the picture's.
	float pairs[(DRAW_YUV_CHUNK / 2 + 2) * 2];
	float chroma[(DRAW_YUV_CHUNK + 1) * 2];
	const size_t last = (job->width - 1) / 2;
	const size_t k0 = x0 / 2;
	const size_t k1 = (x1 + 1) / 2;
	const uint8_t* ua = job->chroma + cy->first * (size_t)job->chroma_stride;
	const uint8_t* ub = job->chroma + cy->second * (size_t)job->chroma_stride;
	for (size_t j = 0; j < k1 - k0 + 2; ++j)
	{
		const size_t k = k0 + j == 0 ? 0 : k0 + j - 1 > last ? last : k0 + j - 1;
		for (size_t i = 0; i < 2; ++i)
		{
			const float a = draw_yuv_sample(ua, k * 2 + i, job->wide, job->norm);
			const float b = draw_yuv_sample(ub, k * 2 + i, job->wide, job->norm);
			pairs[j * 2 + i] = a + (b - a) * cy->t;
		}
	}
	// Each pair of columns from the pairs either side of its own; a row of odd width fills one column past its end.
	const float* e = job->taps.w[0];
	const float* o = job->taps.w[1];
	for (size_t j = 0; j < k1 - k0; ++j)
	{
		const float* p = pairs + j * 2;
		float* c = chroma + j * 4;
		for (size_t i = 0; i < 2; ++i)
		{
			c[i] = e[0] * p[i] + e[1] * p[2 + i] + e[2] * p[4 + i];
			c[2 + i] = o[0] * p[i] + o[1] * p[2 + i] + o[2] * p[4 + i];
		}
	}
	const size_t count = x1 - x0;
	const uint8_t* luma = job->luma + row * (size_t)job->stride;
	const dd_slice_u32 dst = ld_slice_u32_make((uint32_t*)(void*)(job->packed + (row * job->width + x0) * 4), count);
	const dd_view_f32 sited = ld_view_f32_make(chroma, count * 2);
	const float* matrix = &job->params.rgb[0][0];
	if (job->wide)
	{
		job->kernels->p010_row(dst, ld_view_u16_make((const uint16_t*)(const void*)luma + x0, count), sited, matrix,
		                       job->norm);
	}
	else
	{
		job->kernels->nv12_row(dst, ld_view_u8_make(luma + x0, count), sited, matrix, job->norm);
	}
}

static void draw_yuv_band(void* ctx, size_t index, uint32_t worker)
{
	(void)worker;
	const draw_yuv_job* job = (const draw_yuv_job*)ctx;
	const size_t first = index * DRAW_YUV_BAND_ROWS;
	const size_t end = first + DRAW_YUV_BAND_ROWS < job->height ? first + DRAW_YUV_BAND_ROWS : job->height;
	const size_t last_row = (job->height - 1) / 2;
	for (size_t row = first; row < end; ++row)
	{
		const draw_yuv_axis cy = draw_yuv_at(row, last_row, job->params.chroma_y);
		for (size_t x = 0; x < job->width; x += DRAW_YUV_CHUNK)
		{
			draw_yuv_chunk(job, row, &cy, x, x + DRAW_YUV_CHUNK < job->width ? x + DRAW_YUV_CHUNK : job->width);
		}
	}
}

dd_status draw_yuv_bgrx(const dd_image_view* view, const draw_kernels* kernels, const dd_dispatch* dispatch,
                        dd_arena* scratch, dd_image_view* out)
{
	if (view == NULL || kernels == NULL || scratch == NULL || out == NULL || view->width <= 0 || view->height <= 0 ||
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
	// The kernels read P010's luma as 16-bit samples.
	if (wide && (((uintptr_t)view->pixels | (uintptr_t)view->stride) & 1) != 0)
	{
		return DD_INVALID_ARGUMENT;
	}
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

	draw_yuv_job job;
	memset(&job, 0, sizeof job);
	job.kernels = kernels;
	job.luma = view->pixels;
	job.stride = view->stride;
	job.chroma = chroma;
	job.chroma_stride = chroma_stride;
	job.packed = packed;
	job.width = w;
	job.height = h;
	job.wide = wide;
	job.norm = wide ? 1.0f / 65535.0f : 1.0f / 255.0f;
	job.params = draw_yuv_params_of(view);
	job.taps = draw_yuv_columns(job.params.chroma_x);
	dd_dispatch_run(dispatch, (h + DRAW_YUV_BAND_ROWS - 1) / DRAW_YUV_BAND_ROWS, draw_yuv_band, &job);

	*out = (dd_image_view){.pixels = packed,
	                       .stride = (ptrdiff_t)(w * 4),
	                       .width = view->width,
	                       .height = view->height,
	                       .format = DD_PIXEL_BGRX8,
	                       .orientation = view->orientation};
	return DD_OK;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the plain C pixel kernels, the twin every SIMD set is held to bit for bit and the set a processor without
// SIMD runs. A blend takes each channel in 64ths of a level and rounds once; a filter or colour conversion takes each
// pixel through the same float operations wherever it lies in its row. CMake builds draw with floating-point
// contraction off, so a product and the sum it joins round separately here as in every set.

#include "../kernels.h"

#include <string.h>

// A coverage byte times an alpha, in 32768ths, as the SIMD sets' mulhi takes it.
static uint32_t plain_scale(const uint32_t coverage, const uint32_t a)
{
	return (coverage * 257u * a) >> 16;
}

// One channel: d in 0 to 255 blended towards s6, a source channel in 64ths of a level, at a in 32768ths.
static uint32_t plain_channel(const uint32_t d, const int32_t s6, const int32_t a)
{
	const int32_t d6 = (int32_t)(d << 6);
	// The shift of a negative product is arithmetic on every compiler these sources build with.
	return (uint32_t)((d6 + (((s6 - d6) * a) >> 15) + 32) >> 6);
}

static uint32_t plain_pixel(const uint32_t d, const int32_t b6, const int32_t g6, const int32_t r6, const int32_t a)
{
	return plain_channel(d & 0xffu, b6, a) | plain_channel((d >> 8) & 0xffu, g6, a) << 8 |
	       plain_channel((d >> 16) & 0xffu, r6, a) << 16 | 0xff000000u;
}

// A source pixel at a, from 0 to 32768: 0 leaves the destination as it is, 32768 replaces it.
static uint32_t plain_source(const uint32_t d, const uint32_t s, const uint32_t a)
{
	if (a == 0)
	{
		return d;
	}
	if (a >= (uint32_t)DRAW_ALPHA_ONE)
	{
		return s | 0xff000000u;
	}
	return plain_pixel(d, (int32_t)((s & 0xffu) << 6), (int32_t)(((s >> 8) & 0xffu) << 6),
	                   (int32_t)(((s >> 16) & 0xffu) << 6), (int32_t)a);
}

// A destination pixel under a coverage that is not zero: whole coverage of an opaque colour replaces it.
static uint32_t plain_mask_pixel(const uint32_t d, const uint32_t m, const draw_solid* c)
{
	if (m == 255 && c->alpha == DRAW_ALPHA_ONE)
	{
		return c->pixel;
	}
	return plain_pixel(d, c->b6, c->g6, c->r6, (int32_t)plain_scale(m, c->alpha));
}

static void plain_blend_solid(dd_slice_u32 dst, const draw_solid* c, uint32_t a)
{
	for (size_t i = 0; i < dst.len; ++i)
	{
		dst.p[i] = plain_pixel(dst.p[i], c->b6, c->g6, c->r6, (int32_t)a);
	}
}

static void plain_blend_mask(dd_slice_u32 dst, dd_view_u8 coverage, const draw_solid* c)
{
	LD_CHECK(coverage.len >= dst.len);
	for (size_t i = 0; i < dst.len; ++i)
	{
		if (coverage.p[i] != 0)
		{
			dst.p[i] = plain_mask_pixel(dst.p[i], coverage.p[i], c);
		}
	}
}

static void plain_blend_mask_rect(dd_slice_u8 dst, ptrdiff_t dst_stride, dd_view_u8 coverage, ptrdiff_t coverage_stride,
                                  size_t count, size_t rows, const draw_solid* c)
{
	draw_kernels_check_rect(dst.len, dst_stride, coverage.len, coverage_stride, count, rows);
	for (size_t y = 0; y < rows; ++y)
	{
		const size_t row_at = y * (size_t)dst_stride;
		const size_t cover_at = y * (size_t)coverage_stride;
		for (size_t i = 0; i < count; ++i)
		{
			const uint8_t m = coverage.p[cover_at + i];
			uint32_t d;
			if (m == 0)
			{
				continue;
			}
			memcpy(&d, dst.p + row_at + 4 * i, sizeof d);
			d = plain_mask_pixel(d, m, c);
			memcpy(dst.p + row_at + 4 * i, &d, sizeof d);
		}
	}
}

static void plain_blend_alpha(dd_slice_u32 dst, dd_view_u16 alpha, const draw_solid* c)
{
	LD_CHECK(alpha.len >= dst.len);
	for (size_t i = 0; i < dst.len; ++i)
	{
		const uint32_t a = alpha.p[i];
		if (a == 0)
		{
			continue;
		}
		dst.p[i] = a >= (uint32_t)DRAW_ALPHA_ONE ? c->pixel : plain_pixel(dst.p[i], c->b6, c->g6, c->r6, (int32_t)a);
	}
}

static void plain_blend_pixels(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha)
{
	LD_CHECK(src.len >= dst.len && alpha.len >= dst.len);
	for (size_t i = 0; i < dst.len; ++i)
	{
		dst.p[i] = plain_source(dst.p[i], src.p[i], alpha.p[i]);
	}
}

static void plain_blend_image(dd_slice_u32 dst, dd_view_u32 src, uint32_t a, bool has_alpha)
{
	LD_CHECK(src.len >= dst.len);
	for (size_t i = 0; i < dst.len; ++i)
	{
		const uint32_t s = src.p[i];
		uint32_t sa;
		if (!has_alpha)
		{
			dst.p[i] = plain_source(dst.p[i], s, a);
			continue;
		}
		sa = s >> 24;
		dst.p[i] = sa == 255 && a == (uint32_t)DRAW_ALPHA_ONE ? s : plain_source(dst.p[i], s, plain_scale(sa, a));
	}
}

static void plain_filter_row(dd_slice_f32 out, dd_view_u8 row, dd_view_i32 offsets, dd_view_f32 weights, int32_t taps)
{
	const size_t count = out.len / 4;
	draw_kernels_check_filter_row(out.len, offsets, weights.len, row.len, taps);
	for (size_t i = 0; i < count; ++i)
	{
		float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};
		for (int32_t t = 0; t < taps; ++t)
		{
			const size_t k = i * (size_t)taps + (size_t)t;
			const size_t at = (size_t)offsets.p[k];
			for (size_t c = 0; c < 4; ++c)
			{
				acc[c] = acc[c] + (float)row.p[at + c] * weights.p[k];
			}
		}
		for (size_t c = 0; c < 4; ++c)
		{
			out.p[i * 4 + c] = acc[c];
		}
	}
}

static void plain_filter_column(dd_slice_u32 out, dd_slice_u16 alpha, draw_kernel_rows rows, dd_view_f32 weights,
                                float scale, bool has_alpha)
{
	LD_CHECK(rows.len == weights.len && (alpha.p == NULL || alpha.len >= out.len));
	for (size_t i = 0; i < out.len; ++i)
	{
		float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};
		uint32_t pixel = 0;
		for (size_t j = 0; j < rows.len; ++j)
		{
			for (size_t c = 0; c < 4; ++c)
			{
				acc[c] = acc[c] + rows.p[j][i * 4 + c] * weights.p[j];
			}
		}
		for (size_t c = 0; c < 4; ++c)
		{
			// Held to 0 to 255 before the truncation; a NaN is 0, as the SIMD sets' min and max leave it.
			acc[c] = !(acc[c] > 0.0f) ? 0.0f : (acc[c] >= 255.0f ? 255.0f : acc[c]);
			pixel |= (uint32_t)acc[c] << (8 * c);
		}
		if (alpha.p != NULL)
		{
			alpha.p[i] = draw_kernel_filtered_alpha(acc[3], scale, has_alpha);
		}
		else
		{
			pixel |= 0xff000000u;
		}
		out.p[i] = pixel;
	}
}

// A sample's byte: rounded, and held to 0 to 255 before the truncation so that no out-of-range float is converted.
static uint32_t plain_yuv_byte(const float f)
{
	const float v = f * 255.0f + 0.5f;
	if (!(v > 0.0f))
	{
		return 0;
	}
	if (v >= 255.0f)
	{
		return 255;
	}
	return (uint32_t)v;
}

static uint32_t plain_yuv_pixel(const float y, const float u, const float v, const float* m)
{
	const uint32_t b = plain_yuv_byte(m[8] * y + m[9] * u + m[10] * v + m[11]);
	const uint32_t g = plain_yuv_byte(m[4] * y + m[5] * u + m[6] * v + m[7]);
	const uint32_t r = plain_yuv_byte(m[0] * y + m[1] * u + m[2] * v + m[3]);
	return b | g << 8 | r << 16 | 0xff000000u;
}

static void plain_nv12_row(dd_slice_u32 dst, dd_view_u8 luma, dd_view_f32 chroma, const float* matrix, float norm)
{
	LD_CHECK(luma.len >= dst.len && chroma.len / 2 >= dst.len);
	for (size_t x = 0; x < dst.len; ++x)
	{
		dst.p[x] = plain_yuv_pixel((float)luma.p[x] * norm, chroma.p[x * 2], chroma.p[x * 2 + 1], matrix);
	}
}

static void plain_p010_row(dd_slice_u32 dst, dd_view_u16 luma, dd_view_f32 chroma, const float* matrix, float norm)
{
	LD_CHECK(luma.len >= dst.len && chroma.len / 2 >= dst.len);
	for (size_t x = 0; x < dst.len; ++x)
	{
		dst.p[x] = plain_yuv_pixel((float)luma.p[x] * norm, chroma.p[x * 2], chroma.p[x * 2 + 1], matrix);
	}
}

// A signal located on one axis of the cube: the sample below it, and how far it lies towards the next.
typedef struct plain_cube_axis
{
	int32_t index;
	float weight;
} plain_cube_axis;

static plain_cube_axis plain_locate_in_cube(const uint16_t signal, const int32_t last, const float scale)
{
	const float x = (float)signal * scale;
	const int32_t below = (int32_t)x;
	plain_cube_axis axis;
	axis.index = below < last - 1 ? below : last - 1;
	axis.weight = x - (float)axis.index;
	return axis;
}

static float plain_lerp(const float a, const float c, const float t)
{
	return a + (c - a) * t;
}

static void plain_tone_map_row(dd_slice_u32 dst, dd_view_u16 rgb, size_t step, dd_view_u16 cube, int32_t size)
{
	draw_kernels_check_tone_map(dst.len, rgb.len, step, cube.len, size);
	const int32_t last = size - 1;
	const float scale = (float)last / 65535.0f;
	const float to_byte = 255.0f / 65535.0f;
	const size_t step_g = (size_t)size * 4;
	const size_t step_b = step_g * (size_t)size;
	for (size_t i = 0; i < dst.len; ++i)
	{
		const uint16_t* const s = rgb.p + i * step;
		const plain_cube_axis r = plain_locate_in_cube(s[0], last, scale);
		const plain_cube_axis g = plain_locate_in_cube(s[1], last, scale);
		const plain_cube_axis b = plain_locate_in_cube(s[2], last, scale);
		const uint16_t* const c = cube.p + ((size_t)b.index * step_b + (size_t)g.index * step_g + (size_t)r.index * 4);
		uint32_t pixel = 0xffu << 24;
		for (size_t channel = 0; channel < 3; ++channel)
		{
			const float x00 = plain_lerp((float)c[channel], (float)c[4 + channel], r.weight);
			const float x10 = plain_lerp((float)c[step_g + channel], (float)c[step_g + 4 + channel], r.weight);
			const float x01 = plain_lerp((float)c[step_b + channel], (float)c[step_b + 4 + channel], r.weight);
			const float x11 = plain_lerp((float)c[step_b + step_g + channel], (float)c[step_b + step_g + 4 + channel],
			                             r.weight);
			const float v = plain_lerp(plain_lerp(x00, x10, g.weight), plain_lerp(x01, x11, g.weight), b.weight);
			const uint32_t rounded = (uint32_t)(v * to_byte + 0.5f);
			pixel |= (rounded < 255u ? rounded : 255u) << (16 - 8 * channel);
		}
		dst.p[i] = pixel;
	}
}

static void plain_interpolate(dd_slice_u32 destination, dd_view_u32 first, dd_view_u32 second, uint32_t fraction)
{
	uint32_t inverse;
	LD_CHECK(fraction <= 256);
	LD_CHECK(first.len >= destination.len && second.len >= destination.len);
	inverse = 256 - fraction;
	for (size_t i = 0; i < destination.len; ++i)
	{
		uint32_t pixel = 0;
		for (uint32_t shift = 0; shift < 32; shift += 8)
		{
			const uint32_t a = first.p[i] >> shift & 0xffu;
			const uint32_t b = second.p[i] >> shift & 0xffu;
			pixel |= ((a * inverse + b * fraction + 128) >> 8) << shift;
		}
		destination.p[i] = pixel;
	}
}

// One channel of a constant blend: the background at 255 - a and the foreground at a, rounded once.
static uint32_t plain_constant_channel(const uint32_t background, const uint32_t foreground, const uint32_t a)
{
	return (background * (255u - a) + foreground * a + 127u) / 255u;
}

// A foreground of alpha 0 leaves the pixels as they are.
static void plain_blend_constant(dd_slice_u32 pixels, uint32_t foreground)
{
	const uint32_t a = foreground >> 24;
	const uint32_t blue = foreground >> 16 & 0xffu;
	const uint32_t green = foreground >> 8 & 0xffu;
	const uint32_t red = foreground & 0xffu;
	if (a == 0)
	{
		return;
	}
	for (size_t i = 0; i < pixels.len; ++i)
	{
		const uint32_t p = pixels.p[i];
		pixels.p[i] = plain_constant_channel(p & 0xffu, blue, a) |
		              plain_constant_channel(p >> 8 & 0xffu, green, a) << 8 |
		              plain_constant_channel(p >> 16 & 0xffu, red, a) << 16 | 0xff000000u;
	}
}

// A straight source over a translucent pixel d at sa, as draw_blend_over works it. whole is what sa of one or more
// writes. With bytes the source channels are from 0 to 255, an image's, and each sum is divided by 255 before it is
// rounded; otherwise they are a colour's, from 0 to 1, and d's channels are divided by 255 to meet them.
static uint32_t plain_over(const uint32_t d, const float sb, const float sg, const float sr, const float sa,
                           const uint32_t whole, const bool bytes)
{
	if (!(sa > 0.0f))
	{
		return d;
	}
	if (sa >= 1.0f)
	{
		return whole;
	}
	const float da = (float)(d >> 24) / 255.0f;
	const float inv = da * (1.0f - sa);
	const float out_a = sa + inv;
	if (out_a <= 0.0001f)
	{
		return 0;
	}
	float db = (float)(d & 0xffu);
	float dg = (float)(d >> 8 & 0xffu);
	float dr = (float)(d >> 16 & 0xffu);
	if (!bytes)
	{
		db = db / 255.0f;
		dg = dg / 255.0f;
		dr = dr / 255.0f;
	}
	float b = (sb * sa + db * inv) / out_a;
	float g = (sg * sa + dg * inv) / out_a;
	float r = (sr * sa + dr * inv) / out_a;
	if (bytes)
	{
		b = b / 255.0f;
		g = g / 255.0f;
		r = r / 255.0f;
	}
	return (uint32_t)draw_to_byte(b) | (uint32_t)draw_to_byte(g) << 8 | (uint32_t)draw_to_byte(r) << 16 |
	       (uint32_t)draw_to_byte(out_a) << 24;
}

static void plain_over_colour(dd_slice_u32 dst, dd_view_u8 coverage, const draw_color* c)
{
	const uint32_t whole = (uint32_t)draw_to_byte(c->b) | (uint32_t)draw_to_byte(c->g) << 8 |
	                       (uint32_t)draw_to_byte(c->r) << 16 | 0xff000000u;
	LD_CHECK(coverage.p == NULL || coverage.len >= dst.len);
	for (size_t i = 0; i < dst.len; ++i)
	{
		const float sa = coverage.p != NULL ? c->a * ((float)coverage.p[i] / 255.0f) : c->a;
		dst.p[i] = plain_over(dst.p[i], c->b, c->g, c->r, sa, whole, false);
	}
}

static void plain_over_image(dd_slice_u32 dst, dd_view_u32 src, float a, bool has_alpha)
{
	LD_CHECK(src.len >= dst.len);
	for (size_t i = 0; i < dst.len; ++i)
	{
		const uint32_t s = src.p[i];
		const float sa = has_alpha ? (float)(s >> 24) / 255.0f * a : a;
		dst.p[i] = plain_over(dst.p[i], (float)(s & 0xffu), (float)(s >> 8 & 0xffu), (float)(s >> 16 & 0xffu), sa,
		                      s | 0xff000000u, true);
	}
}

static void plain_over_pixels(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha)
{
	LD_CHECK(src.len >= dst.len && alpha.len >= dst.len);
	for (size_t i = 0; i < dst.len; ++i)
	{
		const uint32_t s = src.p[i];
		const float sa = (float)alpha.p[i] / (float)DRAW_ALPHA_ONE;
		dst.p[i] = plain_over(dst.p[i], (float)(s & 0xffu), (float)(s >> 8 & 0xffu), (float)(s >> 16 & 0xffu), sa,
		                      s | 0xff000000u, true);
	}
}

static const draw_kernels plain_kernels = {
	.name = "plain",
	.blend_solid = plain_blend_solid,
	.blend_mask = plain_blend_mask,
	.blend_mask_rect = plain_blend_mask_rect,
	.blend_alpha = plain_blend_alpha,
	.blend_pixels = plain_blend_pixels,
	.blend_image = plain_blend_image,
	.filter_row = plain_filter_row,
	.filter_column = plain_filter_column,
	.nv12_row = plain_nv12_row,
	.p010_row = plain_p010_row,
	.tone_map_row = plain_tone_map_row,
	.interpolate = plain_interpolate,
	.blend_constant = plain_blend_constant,
	.over_colour = plain_over_colour,
	.over_image = plain_over_image,
	.over_pixels = plain_over_pixels,
};

const draw_kernels* draw_kernels_plain(void)
{
	return &plain_kernels;
}

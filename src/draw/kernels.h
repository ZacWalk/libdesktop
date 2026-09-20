// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the pixel kernels: the row operations the canvas spends its time in, in plain C, SSE2, AVX2 and NEON, the
// best the processor runs chosen once for a frame. The integer blends are the same bytes whichever implementation runs
// them, and the float filters and colour conversions take each pixel through the same operations wherever it lies in a
// row, so a pixel's value never depends on how its row was cut. Internal to draw: the sets are in src/draw/kernels/,
// each SIMD set in a fenced file CMake builds only for its architecture, and each held to the plain twin by tests/draw.

#ifndef LIBDESKTOP_DRAW_KERNELS_H
#define LIBDESKTOP_DRAW_KERNELS_H

#include "libdesktop/draw/color.h"
#include "libdesktop/draw/raster.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Alphas are in 32768ths: 0 leaves a pixel alone and 32768 replaces it.
enum
{
	DRAW_ALPHA_ONE = 32768
};

// A straight colour as the blends take it: its opaque pixel, each channel rounded to a byte, and its channels in 64ths
// of a level, so a blend rounds once, at the end. Its alpha is in 32768ths.
typedef struct draw_solid
{
	uint32_t pixel;
	int16_t b6;
	int16_t g6;
	int16_t r6;
	uint16_t alpha;
} draw_solid;

// An alpha from 0 to 1 in 32768ths, rounded and held to the range.
static inline uint32_t draw_to_alpha(float a)
{
	if (!(a > 0.0f))
	{
		return 0;
	}
	if (a >= 1.0f)
	{
		return DRAW_ALPHA_ONE;
	}
	const uint32_t i = (uint32_t)(a * 32768.0f + 0.5f);
	return i > DRAW_ALPHA_ONE ? DRAW_ALPHA_ONE : i;
}

// A filtered pixel's alpha in 32768ths: its filtered alpha times scale where has_alpha, else scale alone, rounded and
// held to the range. Every set takes it through this one function, so the sets cannot round it differently.
static inline uint16_t draw_kernel_filtered_alpha(float a, float scale, bool has_alpha)
{
	const float v = (has_alpha ? a * scale : scale) + 0.5f;
	if (!(v > 0.0f))
	{
		return 0;
	}
	if (v >= (float)DRAW_ALPHA_ONE)
	{
		return (uint16_t)DRAW_ALPHA_ONE;
	}
	return (uint16_t)v;
}

// Channels and alpha from 0 to 1, held to it, each channel's byte rounded as draw_to_byte rounds it.
draw_solid draw_solid_make(float r, float g, float b, float a);

// The rows a column filter reads: one per tap, each four floats a pixel for every pixel it writes.
typedef struct draw_kernel_rows
{
	const float* const* p;
	size_t len;
} draw_kernel_rows;

// One table of kernels. Each takes its rows as the canvas gives them, as slices and views that hold at least the
// pixels it reads and writes; a set checks that before its loop. Pixels are BGRA, four bytes each.
typedef struct draw_kernels
{
	const char* name;

	// The colour at alpha a (1 to 32767, in 32768ths) over each opaque pixel of dst.
	void (*blend_solid)(dd_slice_u32 dst, const draw_solid* c, uint32_t a);
	// The colour at its alpha times each coverage byte, 255 being whole, over dst; coverage holds dst's count.
	void (*blend_mask)(dd_slice_u32 dst, dd_view_u8 coverage, const draw_solid* c);
	// blend_mask down rows of count pixels: dst and coverage start at their first row's first pixel, and their rows lie
	// dst_stride and coverage_stride bytes apart, not negative.
	void (*blend_mask_rect)(dd_slice_u8 dst, ptrdiff_t dst_stride, dd_view_u8 coverage, ptrdiff_t coverage_stride,
	                        size_t count, size_t rows, const draw_solid* c);
	// The colour at each pixel's alpha, from 0 to 32768.
	void (*blend_alpha)(dd_slice_u32 dst, dd_view_u16 alpha, const draw_solid* c);
	// Each source pixel's colour at its alpha, from 0 to 32768.
	void (*blend_pixels)(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha);
	// Each source pixel at a, from 1 to 32768, times its own alpha byte where has_alpha.
	void (*blend_image)(dd_slice_u32 dst, dd_view_u32 src, uint32_t a, bool has_alpha);

	// One source row filtered across into four floats a pixel, out holding four for each: pixel i is the sum, over its
	// taps, of the source pixel at byte offset offsets[i * taps + t] of row times weights[i * taps + t], added in tap
	// order. offsets and weights hold taps for each pixel, and every offset lies in the row.
	void (*filter_row)(dd_slice_f32 out, dd_view_u8 row, dd_view_i32 offsets, dd_view_f32 weights, int32_t taps);
	// Rows from filter_row filtered down into pixels: rows[j] times weights[j], added in row order, held to 0 to 255
	// and truncated. With alpha empty the pixels are opaque; otherwise each one's alpha, in 32768ths, is scale times
	// its filtered alpha where has_alpha, or scale alone. A tap a row: at most four.
	void (*filter_column)(dd_slice_u32 out, dd_slice_u16 alpha, draw_kernel_rows rows, dd_view_f32 weights, float scale,
	                      bool has_alpha);

	// One row of a 4:2:0 picture to opaque BGRA: each pixel's luma, scaled by norm, with its own chroma, through the
	// affine matrix of twelve (draw_yuv_params' rgb). chroma holds a u and a v for every pixel, already sited and
	// scaled, so the kernel only multiplies.
	void (*nv12_row)(dd_slice_u32 dst, dd_view_u8 luma, dd_view_f32 chroma, const float* matrix, float norm);
	void (*p010_row)(dd_slice_u32 dst, dd_view_u16 luma, dd_view_f32 chroma, const float* matrix, float norm);
	// Each pixel of R'G'B' signal through a tone-mapping cube into opaque BGRX: the eight samples around the signal,
	// blended along red, then green, then blue, and each channel rounded to a byte. rgb holds a red, a green and a blue
	// sample at the start of each step of samples, one step a pixel; cube holds size by size by size RGBA samples, red
	// varying fastest, and size is at least two.
	void (*tone_map_row)(dd_slice_u32 dst, dd_view_u16 rgb, size_t step, dd_view_u16 cube, int32_t size);

	// destination = first + (second - first) * fraction / 256, per channel; fraction is 0 to 256.
	void (*interpolate)(dd_slice_u32 destination, dd_view_u32 first, dd_view_u32 second, uint32_t fraction);
	// Each pixel blended with foreground, 0xAABBGGRR, at its alpha.
	void (*blend_constant)(dd_slice_u32 pixels, uint32_t foreground);

	// The blends into a translucent canvas, a layer's: straight alpha over straight alpha, each pixel's own alpha taking
	// part, in float as draw_blend_over works it, each channel divided by the alpha it ends with and rounded once by
	// draw_to_byte. A source alpha of zero or less, or NaN, leaves a pixel alone; of one or more replaces it, opaque.
	// The colour at its alpha times each coverage byte over 255, or at its alpha alone where coverage is empty.
	void (*over_colour)(dd_slice_u32 dst, dd_view_u8 coverage, const draw_color* c);
	// Each source pixel at a, times its own alpha byte over 255 where has_alpha.
	void (*over_image)(dd_slice_u32 dst, dd_view_u32 src, float a, bool has_alpha);
	// Each source pixel at its alpha, from 0 to 32768.
	void (*over_pixels)(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha);
} draw_kernels;

// Traps unless dst and coverage hold rows of count pixels, the strides apart.
static inline void draw_kernels_check_rect(size_t dst_len, ptrdiff_t dst_stride, size_t coverage_len,
                                           ptrdiff_t coverage_stride, size_t count, size_t rows)
{
	size_t dst_need;
	size_t coverage_need;
	size_t row;
	if (rows == 0 || count == 0)
	{
		return;
	}
	LD_CHECK(dst_stride >= 0 && coverage_stride >= 0);
	LD_CHECK(dd_mul_size((size_t)dst_stride, rows - 1, &dst_need) && dd_mul_size(count, 4, &row) &&
	         dd_add_size(dst_need, row, &dst_need) && dst_need <= dst_len);
	LD_CHECK(dd_mul_size((size_t)coverage_stride, rows - 1, &coverage_need) &&
	         dd_add_size(coverage_need, count, &coverage_need) && coverage_need <= coverage_len);
}

// Traps unless out holds whole pixels, offsets and weights hold taps for each of them, and every offset a pixel reads
// lies in the row: the least at zero or past it, the greatest four bytes or more short of its end.
static inline void draw_kernels_check_filter_row(size_t out_len, dd_view_i32 offsets, size_t weights_len,
                                                 size_t row_len, int32_t taps)
{
	size_t need;
	int32_t least = 0;
	int32_t most = 0;
	LD_CHECK(taps > 0 && out_len % 4 == 0);
	LD_CHECK(dd_mul_size(out_len / 4, (size_t)taps, &need) && offsets.len >= need && weights_len >= need);
	if (need == 0)
	{
		return;
	}
	least = offsets.p[0];
	most = offsets.p[0];
	for (size_t k = 1; k < need; ++k)
	{
		least = offsets.p[k] < least ? offsets.p[k] : least;
		most = offsets.p[k] > most ? offsets.p[k] : most;
	}
	LD_CHECK(least >= 0 && row_len >= 4 && (size_t)most <= row_len - 4);
}

// Traps unless rgb holds a step of at least three samples for each of dst's pixels and cube holds a whole cube of size
// samples a side.
static inline void draw_kernels_check_tone_map(size_t dst_len, size_t rgb_len, size_t step, size_t cube_len,
                                               int32_t size)
{
	size_t need;
	size_t samples;
	LD_CHECK(step >= 3 && dd_mul_size(dst_len, step, &need) && rgb_len >= need);
	LD_CHECK(size >= 2 && dd_mul_size((size_t)size, (size_t)size, &samples) &&
	         dd_mul_size(samples, (size_t)size, &samples) && dd_mul_size(samples, 4, &samples) && cube_len >= samples);
}

// The plain kernels, which every processor runs and every other set is held to.
const draw_kernels* draw_kernels_plain(void);
// The SIMD sets, each null where this build has none: SSE2 and AVX2 are built for x64, NEON for arm64.
const draw_kernels* draw_kernels_sse2(void);
const draw_kernels* draw_kernels_avx2(void);
const draw_kernels* draw_kernels_neon(void);

// The kernels a frame draws with: the best the cpu bits allow, or the level forced, which falls back to plain where the
// build or the processor lacks it.
const draw_kernels* draw_kernels_select(uint32_t cpu, draw_kernels_level level);

// The set every processor this build runs on has, for work given no cpu bits: SSE2 on x64, NEON on arm64, else plain.
const draw_kernels* draw_kernels_baseline(void);

#ifdef __cplusplus
}
#endif

#endif

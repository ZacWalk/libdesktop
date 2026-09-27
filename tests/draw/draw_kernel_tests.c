// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the suites of the kernels: every SIMD set held to the plain set, bit for bit, on the same inputs - every
// count from 0 to 67, at four misalignments, in nine trials that cover each tap count and alpha mode - and the plain
// set held to the digests of what an earlier implementation's kernels wrote for the same cases. The inputs come from
// fixed seeds, so a failure reproduces.

#include "draw_tests.h"

#include "canvas.h"
#include "kernels.h"
#include "yuv.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
	KERNEL_MAX_COUNT = 67, /* counts from 0 to this */
	KERNEL_OFFSETS = 4,    /* pointers misaligned by 0 to 3 elements */
	KERNEL_TRIALS = 9,     /* trials per count and offset */
	KERNEL_GUARD = 8,      /* elements past a case's last pixel, so a write beyond the count changes what is compared */
	KERNEL_COUNT = 16,
	KERNEL_GOLDEN = 12, /* the kernels the earlier implementation had, which the golden digests hold */
	KERNEL_OUT = 4096   /* the most bytes one case writes */
};

static const char* const kernel_names[KERNEL_COUNT] = {"blend_solid", "blend_mask",    "blend_mask_rect",
                                                       "blend_alpha", "blend_pixels",  "blend_image",
                                                       "filter_row",  "filter_column", "nv12_row",
                                                       "p010_row",    "interpolate",   "blend_constant",
                                                       "over_colour", "over_image",    "over_pixels",
                                                       "tone_map_row"};

/* One case: the kernel, its pixel count, its misalignment in elements and its trial. */
typedef struct kernel_key
{
	uint32_t kernel;
	size_t count;
	size_t offset;
	uint32_t trial;
} kernel_key;

/* What a case wrote: every byte the kernel may have written, the guard included. */
typedef struct kernel_out
{
	uint8_t bytes[KERNEL_OUT];
	size_t len;
} kernel_out;

/* What a case runs with: the set, its working memory, and whether its destinations are opaque. */
typedef struct kernel_run
{
	const draw_kernels* k;
	dd_arena* arena;
	bool opaque;
} kernel_run;

static uint32_t kernel_seed(const kernel_key* c)
{
	return 0x6b65726eu ^ c->kernel * 0x9e3779b9u ^ (uint32_t)c->count * 0x85ebca6bu ^
	       (uint32_t)c->offset * 0xc2b2ae35u ^ c->trial * 0x27d4eb2fu;
}

static void kernel_append(kernel_out* out, const void* p, size_t n)
{
	LD_CHECK(n <= KERNEL_OUT - out->len);
	memcpy(out->bytes + out->len, p, n);
	out->len += n;
}

/* Memory for a case's inputs, aligned to 64 so the offsets misalign it from every vector width. */
static void* kernel_alloc(dd_arena* a, size_t size)
{
	void* p = dd_arena_alloc(a, size != 0 ? size : 1, 64);
	LD_CHECK(p != NULL);
	return p;
}

static uint8_t* kernel_bytes(dd_arena* a, size_t n, draw_test_rng* s)
{
	uint8_t* v = (uint8_t*)kernel_alloc(a, n);
	for (size_t i = 0; i < n; ++i)
	{
		v[i] = (uint8_t)(draw_test_rng_word(s) & 0xffu);
	}
	return v;
}

static uint16_t* kernel_shorts(dd_arena* a, size_t n, draw_test_rng* s)
{
	uint16_t* v = (uint16_t*)kernel_alloc(a, n * sizeof(uint16_t));
	for (size_t i = 0; i < n; ++i)
	{
		v[i] = (uint16_t)(draw_test_rng_word(s) & 0xffffu);
	}
	return v;
}

static uint32_t* kernel_pixels(dd_arena* a, size_t n, draw_test_rng* s)
{
	uint32_t* v = (uint32_t*)kernel_alloc(a, n * sizeof(uint32_t));
	for (size_t i = 0; i < n; ++i)
	{
		v[i] = draw_test_rng_word(s);
	}
	return v;
}

/* An alpha in 32768ths. Zero and 32768, which leave a pixel alone and replace it, come often. */
static uint16_t kernel_alpha16(draw_test_rng* s)
{
	const uint32_t pick = draw_test_rng_below(s, 10);
	if (pick < 2)
	{
		return 0;
	}
	if (pick < 4)
	{
		return 32768;
	}
	return (uint16_t)(1 + draw_test_rng_below(s, 32767));
}

static uint16_t* kernel_alphas(dd_arena* a, size_t n, draw_test_rng* s)
{
	uint16_t* v = (uint16_t*)kernel_alloc(a, n * sizeof(uint16_t));
	for (size_t i = 0; i < n; ++i)
	{
		v[i] = kernel_alpha16(s);
	}
	return v;
}

static float* kernel_floats(dd_arena* a, size_t n, draw_test_rng* s, float lo, float hi)
{
	float* v = (float*)kernel_alloc(a, n * sizeof(float));
	for (size_t i = 0; i < n; ++i)
	{
		v[i] = draw_test_rng_between(s, lo, hi);
	}
	return v;
}

/* Coverage in blocks of eight: a block is often all zero or all whole, so the whole-group paths run beside the mixed
   ones. */
static void kernel_fill_coverage(uint8_t* coverage, size_t n, draw_test_rng* s)
{
	for (size_t block = 0; block < n; block += 8)
	{
		const uint32_t kind = draw_test_rng_below(s, 5);
		for (size_t i = block; i < n && i < block + 8; ++i)
		{
			if (kind == 0)
			{
				coverage[i] = 0;
			}
			else if (kind == 1)
			{
				coverage[i] = 255;
			}
			else
			{
				coverage[i] = draw_test_rng_below(s, 4) == 0 ? 0 : (uint8_t)(draw_test_rng_word(s) & 0xffu);
			}
		}
	}
}

/* A colour as the blends take it, its channels a little past both ends so that their holding is tested too. */
static draw_solid kernel_solid(draw_test_rng* s, float alpha)
{
	const float r = draw_test_rng_between(s, -0.1f, 1.1f);
	const float g = draw_test_rng_between(s, -0.1f, 1.1f);
	const float b = draw_test_rng_between(s, -0.1f, 1.1f);
	return draw_solid_make(r, g, b, alpha);
}

/* Each trial's tap count: 2, 3 or 4, so the two- and four-tap paths and the generic one all run. */
static int32_t kernel_taps(uint32_t trial)
{
	return (int32_t)(2 + trial % 3);
}

/* The pixels a case draws into: opaque when the run asks for it. */
static uint32_t* kernel_destination_pixels(const kernel_run* run, size_t n, draw_test_rng* s)
{
	uint32_t* v = kernel_pixels(run->arena, n, s);
	if (run->opaque)
	{
		for (size_t i = 0; i < n; ++i)
		{
			v[i] |= 0xff000000u;
		}
	}
	return v;
}

/* blend_mask_rect's destination bytes: the alpha of each pixel, every fourth byte from the start, is 255 when
   opaque. */
static uint8_t* kernel_destination_bytes(const kernel_run* run, size_t n, draw_test_rng* s)
{
	uint8_t* v = kernel_bytes(run->arena, n, s);
	if (run->opaque)
	{
		for (size_t k = 3; k < n; k += 4)
		{
			v[k] = 255;
		}
	}
	return v;
}

static void case_blend_solid(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	uint32_t* dst = kernel_destination_pixels(run, n, s);
	const draw_solid colour = kernel_solid(s, draw_test_rng_between(s, -0.1f, 1.1f));
	const uint32_t a = 1 + draw_test_rng_below(s, 32767);
	run->k->blend_solid(ld_slice_u32_make(dst + c->offset, c->count), &colour, a);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_blend_mask(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	uint32_t* dst = kernel_destination_pixels(run, n, s);
	uint8_t* coverage = (uint8_t*)kernel_alloc(run->arena, n);
	float alpha;
	draw_solid colour;
	kernel_fill_coverage(coverage, n, s);
	alpha = draw_test_rng_below(s, 4) == 0 ? 1.0f : draw_test_rng_between(s, -0.1f, 1.1f);
	colour = kernel_solid(s, alpha);
	run->k->blend_mask(ld_slice_u32_make(dst + c->offset, c->count), ld_view_u8_make(coverage + c->offset, c->count),
	                   &colour);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_blend_mask_rect(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t rows = draw_test_rng_below(s, 4);
	const size_t dst_stride = 4 * (c->count + draw_test_rng_below(s, 3));
	const size_t coverage_stride = c->count + draw_test_rng_below(s, 3);
	/* Rows of pixels start on the four-byte boundary the offset gives them, as a canvas's rows do. */
	const size_t dst_len = 4 * c->offset + dst_stride * rows + 4 * (c->count + KERNEL_GUARD);
	const size_t coverage_len = c->offset + coverage_stride * rows + c->count + KERNEL_GUARD;
	uint8_t* dst = kernel_destination_bytes(run, dst_len, s);
	uint8_t* coverage = (uint8_t*)kernel_alloc(run->arena, coverage_len);
	float alpha;
	draw_solid colour;
	kernel_fill_coverage(coverage, coverage_len, s);
	alpha = draw_test_rng_below(s, 4) == 0 ? 1.0f : draw_test_rng_between(s, -0.1f, 1.1f);
	colour = kernel_solid(s, alpha);
	run->k->blend_mask_rect(dd_slice_u8_make(dst + 4 * c->offset, dst_len - 4 * c->offset), (ptrdiff_t)dst_stride,
	                        dd_view_u8_make(coverage + c->offset, coverage_len - c->offset), (ptrdiff_t)coverage_stride,
	                        c->count, rows, &colour);
	kernel_append(out, dst, dst_len);
}

static void case_blend_alpha(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	uint32_t* dst = kernel_destination_pixels(run, n, s);
	const uint16_t* alpha = kernel_alphas(run->arena, n, s);
	const draw_solid colour = kernel_solid(s, draw_test_rng_between(s, -0.1f, 1.1f));
	run->k->blend_alpha(ld_slice_u32_make(dst + c->offset, c->count), ld_view_u16_make(alpha + c->offset, c->count),
	                    &colour);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_blend_pixels(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	uint32_t* dst = kernel_destination_pixels(run, n, s);
	const uint32_t* src = kernel_pixels(run->arena, n, s);
	const uint16_t* alpha = kernel_alphas(run->arena, n, s);
	run->k->blend_pixels(ld_slice_u32_make(dst + c->offset, c->count), ld_view_u32_make(src + c->offset, c->count),
	                     ld_view_u16_make(alpha + c->offset, c->count));
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_blend_image(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	uint32_t* dst = kernel_destination_pixels(run, n, s);
	const uint32_t* src = kernel_pixels(run->arena, n, s);
	const uint32_t a = draw_test_rng_below(s, 4) == 0 ? 32768u : 1u + draw_test_rng_below(s, 32767);
	const bool has_alpha = draw_test_rng_below(s, 2) == 1;
	run->k->blend_image(ld_slice_u32_make(dst + c->offset, c->count), ld_view_u32_make(src + c->offset, c->count), a,
	                    has_alpha);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_filter_row(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const int32_t taps = kernel_taps(c->trial);
	const uint8_t* row = kernel_bytes(run->arena, c->offset + 260, s);
	const size_t n = c->count * (size_t)taps + 1;
	int32_t* offsets = (int32_t*)kernel_alloc(run->arena, n * sizeof(int32_t));
	const float* weights;
	float* filtered;
	for (size_t i = 0; i < n; ++i)
	{
		offsets[i] = (int32_t)draw_test_rng_below(s, 253);
	}
	weights = kernel_floats(run->arena, n, s, -1.5f, 1.5f);
	filtered = kernel_floats(run->arena, c->count * 4 + KERNEL_GUARD, s, -1.0f, 1.0f);
	run->k->filter_row(ld_slice_f32_make(filtered, c->count * 4), ld_view_u8_make(row + c->offset, 260),
	                   ld_view_i32_make(offsets, n), ld_view_f32_make(weights, n), taps);
	kernel_append(out, filtered, (c->count * 4 + KERNEL_GUARD) * sizeof(float));
}

/* Trials 0 to 8 are each tap count with each alpha mode: none, alpha for opaque pixels, alpha of the filtered ones. */
static void case_filter_column(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const int32_t taps = kernel_taps(c->trial);
	const uint32_t mode = c->trial / 3;
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	const float* row_pointers[4] = {NULL, NULL, NULL, NULL};
	const float* weights;
	float scale;
	uint32_t* pixels;
	uint16_t* alpha;
	for (int32_t j = 0; j < taps; ++j)
	{
		const float* row = kernel_floats(run->arena, c->offset + c->count * 4 + KERNEL_GUARD, s, -20.0f, 300.0f);
		row_pointers[j] = row + c->offset;
	}
	weights = kernel_floats(run->arena, (size_t)taps, s, -0.5f, 1.5f);
	scale = draw_test_rng_between(s, 0.0f, 32768.0f);
	pixels = kernel_pixels(run->arena, n, s);
	alpha = kernel_alphas(run->arena, n, s);
	{
		draw_kernel_rows rows;
		rows.p = row_pointers;
		rows.len = (size_t)taps;
		run->k->filter_column(ld_slice_u32_make(pixels + c->offset, c->count),
		                      mode == 0 ? ld_slice_u16_make(NULL, 0) : ld_slice_u16_make(alpha + c->offset, c->count),
		                      rows, ld_view_f32_make(weights, (size_t)taps), scale, mode == 2);
	}
	kernel_append(out, pixels, n * sizeof(uint32_t));
	if (mode != 0)
	{
		kernel_append(out, alpha, n * sizeof(uint16_t));
	}
}

static void case_nv12_row(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	const uint8_t* luma = kernel_bytes(run->arena, n, s);
	const float* chroma = kernel_floats(run->arena, n * 2, s, -0.25f, 1.25f);
	uint32_t* dst = kernel_pixels(run->arena, n, s);
	const float* matrix = kernel_floats(run->arena, 12, s, -1.5f, 1.5f);
	const float norm = draw_test_rng_between(s, 0.001f, 1.5f);
	run->k->nv12_row(ld_slice_u32_make(dst + c->offset, c->count), ld_view_u8_make(luma + c->offset, n - c->offset),
	                 ld_view_f32_make(chroma + c->offset * 2, (n - c->offset) * 2), matrix, norm);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_p010_row(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	const uint16_t* luma = kernel_shorts(run->arena, n, s);
	const float* chroma = kernel_floats(run->arena, n * 2, s, -0.25f, 1.25f);
	uint32_t* dst = kernel_pixels(run->arena, n, s);
	const float* matrix = kernel_floats(run->arena, 12, s, -1.5f, 1.5f);
	const float norm = draw_test_rng_between(s, 0.001f, 1.5f);
	run->k->p010_row(ld_slice_u32_make(dst + c->offset, c->count), ld_view_u16_make(luma + c->offset, n - c->offset),
	                 ld_view_f32_make(chroma + c->offset * 2, (n - c->offset) * 2), matrix, norm);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_interpolate(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	const uint32_t* first = kernel_pixels(run->arena, n, s);
	const uint32_t* second = kernel_pixels(run->arena, n, s);
	uint32_t* dst = kernel_pixels(run->arena, n, s);
	const uint32_t fraction = c->trial == 0 ? 0u : (c->trial == 1 ? 256u : draw_test_rng_below(s, 257));
	run->k->interpolate(ld_slice_u32_make(dst + c->offset, c->count), ld_view_u32_make(first + c->offset, c->count),
	                    ld_view_u32_make(second + c->offset, c->count), fraction);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_blend_constant(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	uint32_t* pixels = kernel_destination_pixels(run, n, s);
	const uint32_t pick = draw_test_rng_below(s, 10);
	const uint32_t alpha = pick == 0 ? 0u : (pick == 1 ? 255u : draw_test_rng_below(s, 256));
	const uint32_t foreground = (draw_test_rng_word(s) & 0x00ffffffu) | alpha << 24;
	run->k->blend_constant(ld_slice_u32_make(pixels + c->offset, c->count), foreground);
	kernel_append(out, pixels, n * sizeof(uint32_t));
}

/* A translucent layer's pixels: often wholly transparent or wholly opaque, else any alpha. */
static uint32_t* kernel_layer_pixels(const kernel_run* run, size_t n, draw_test_rng* s)
{
	uint32_t* v = kernel_destination_pixels(run, n, s);
	for (size_t i = 0; i < n; ++i)
	{
		const uint32_t pick = draw_test_rng_below(s, 4);
		if (pick == 0)
		{
			v[i] &= 0x00ffffffu;
		}
		else if (pick == 1)
		{
			v[i] |= 0xff000000u;
		}
	}
	return v;
}

/* A float alpha over a layer: zero, whole, past both ends, NaN, small enough that the blend is transparent, or any. */
static float kernel_over_alpha(draw_test_rng* s)
{
	switch (draw_test_rng_below(s, 10))
	{
	case 0: return 0.0f;
	case 1: return 1.0f;
	case 2: return draw_test_rng_between(s, -0.1f, 1.1f);
	case 3: return draw_test_rng_below(s, 2) == 0 ? NAN : 0.00001f;
	default: return draw_test_rng_between(s, 0.0f, 1.0f);
	}
}

static void case_over_colour(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	uint32_t* dst = kernel_layer_pixels(run, n, s);
	uint8_t* coverage = (uint8_t*)kernel_alloc(run->arena, n);
	draw_color colour;
	kernel_fill_coverage(coverage, n, s);
	colour.r = draw_test_rng_between(s, -0.1f, 1.1f);
	colour.g = draw_test_rng_between(s, -0.1f, 1.1f);
	colour.b = draw_test_rng_between(s, -0.1f, 1.1f);
	colour.a = kernel_over_alpha(s);
	run->k->over_colour(ld_slice_u32_make(dst + c->offset, c->count),
	                    c->trial % 3 == 0 ? ld_view_u8_make(NULL, 0) : ld_view_u8_make(coverage + c->offset, c->count),
	                    &colour);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_over_image(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	uint32_t* dst = kernel_layer_pixels(run, n, s);
	const uint32_t* src = kernel_layer_pixels(run, n, s);
	const float a = kernel_over_alpha(s);
	const bool has_alpha = draw_test_rng_below(s, 2) == 1;
	run->k->over_image(ld_slice_u32_make(dst + c->offset, c->count), ld_view_u32_make(src + c->offset, c->count), a,
	                   has_alpha);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

static void case_over_pixels(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	uint32_t* dst = kernel_layer_pixels(run, n, s);
	const uint32_t* src = kernel_pixels(run->arena, n, s);
	const uint16_t* alpha = kernel_alphas(run->arena, n, s);
	run->k->over_pixels(ld_slice_u32_make(dst + c->offset, c->count), ld_view_u32_make(src + c->offset, c->count),
	                    ld_view_u16_make(alpha + c->offset, c->count));
	kernel_append(out, dst, n * sizeof(uint32_t));
}

/* A cube of two to five samples a side, or seventeen, and signals that are often black or white, three a pixel or with a
   fourth beside them as a wide picture has. */
static void case_tone_map_row(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out)
{
	const size_t n = c->offset + c->count + KERNEL_GUARD;
	const int32_t size = c->trial == KERNEL_TRIALS - 1 ? 17 : 2 + (int32_t)(c->trial % 4);
	const size_t step = c->trial % 2 == 0 ? 3 : 4;
	const size_t cube_len = (size_t)size * (size_t)size * (size_t)size * 4;
	const uint16_t* cube = kernel_shorts(run->arena, cube_len, s);
	uint16_t* rgb = kernel_shorts(run->arena, n * step, s);
	uint32_t* dst = kernel_pixels(run->arena, n, s);
	for (size_t i = 0; i < n * step; ++i)
	{
		const uint32_t pick = draw_test_rng_below(s, 10);
		if (pick == 0)
		{
			rgb[i] = 0;
		}
		else if (pick == 1)
		{
			rgb[i] = 0xffffu;
		}
	}
	run->k->tone_map_row(ld_slice_u32_make(dst + c->offset, c->count),
	                     ld_view_u16_make(rgb + c->offset * step, (n - c->offset) * step), step,
	                     ld_view_u16_make(cube, cube_len), size);
	kernel_append(out, dst, n * sizeof(uint32_t));
}

typedef void kernel_case_fn(const kernel_run* run, const kernel_key* c, draw_test_rng* s, kernel_out* out);

static kernel_case_fn* const kernel_cases[KERNEL_COUNT] = {case_blend_solid, case_blend_mask,    case_blend_mask_rect,
                                                           case_blend_alpha, case_blend_pixels,  case_blend_image,
                                                           case_filter_row,  case_filter_column, case_nv12_row,
                                                           case_p010_row,    case_interpolate,   case_blend_constant,
                                                           case_over_colour, case_over_image,    case_over_pixels,
                                                           case_tone_map_row};

/* Runs one case with a fresh generator from its key, its inputs in the arena, which is given back. */
static void kernel_run_case(const kernel_run* run, const kernel_key* c, kernel_out* out)
{
	const dd_arena_mark mark = dd_arena_save(run->arena);
	draw_test_rng s = draw_test_rng_make(kernel_seed(c));
	out->len = 0;
	kernel_cases[c->kernel](run, c, &s, out);
	dd_arena_restore(run->arena, mark);
}

/* Runs every case through both sets and holds the second to the first: one check a kernel, naming its first case
   that differs. */
static void kernel_check_sets(dd_test* t, const draw_kernels* expected, const draw_kernels* actual, bool opaque)
{
	static kernel_out want;
	static kernel_out got;
	dd_arena arena;
	kernel_run expected_run;
	kernel_run actual_run;
	dd_arena_init_growable(&arena, t->alloc, 0);
	expected_run.k = expected;
	expected_run.arena = &arena;
	expected_run.opaque = opaque;
	actual_run = expected_run;
	actual_run.k = actual;
	for (uint32_t kernel = 0; kernel < KERNEL_COUNT; ++kernel)
	{
		char words[300];
		uint64_t mismatches = 0;
		words[0] = '\0';
		for (size_t count = 0; count <= KERNEL_MAX_COUNT; ++count)
		{
			for (size_t offset = 0; offset < KERNEL_OFFSETS; ++offset)
			{
				for (uint32_t trial = 0; trial < KERNEL_TRIALS; ++trial)
				{
					kernel_key c;
					size_t first = 0;
					c.kernel = kernel;
					c.count = count;
					c.offset = offset;
					c.trial = trial;
					kernel_run_case(&expected_run, &c, &want);
					kernel_run_case(&actual_run, &c, &got);
					if (want.len == got.len && memcmp(want.bytes, got.bytes, want.len) == 0)
					{
						continue;
					}
					while (first < want.len && first < got.len && want.bytes[first] == got.bytes[first])
					{
						++first;
					}
					if (mismatches++ == 0)
					{
						(void)snprintf(words, sizeof words,
						               "%s in %s: count %zu offset %zu trial %" PRIu32
						               " differs from %s first at byte %zu",
						               kernel_names[kernel], actual->name, count, offset, trial, expected->name, first);
					}
				}
			}
		}
		dd_test_expect(t, mismatches == 0, words, __FILE__, __LINE__);
	}
	dd_arena_free(&arena);
}

/* The digest of every case of one kernel through a set, in the order count, offset, trial. */
static uint64_t kernel_digest(dd_arena* arena, const draw_kernels* k, uint32_t kernel, bool opaque)
{
	static kernel_out out;
	kernel_run run;
	uint64_t digest = draw_test_digest_start();
	run.k = k;
	run.arena = arena;
	run.opaque = opaque;
	for (size_t count = 0; count <= KERNEL_MAX_COUNT; ++count)
	{
		for (size_t offset = 0; offset < KERNEL_OFFSETS; ++offset)
		{
			for (uint32_t trial = 0; trial < KERNEL_TRIALS; ++trial)
			{
				kernel_key c;
				c.kernel = kernel;
				c.count = count;
				c.offset = offset;
				c.trial = trial;
				kernel_run_case(&run, &c, &out);
				digest = draw_test_digest(digest, dd_view_u8_make(out.bytes, out.len));
			}
		}
	}
	return digest;
}

/* Holds every kernel of a set to the golden digests under prefix. */
static void kernel_check_golden(dd_test* t, const draw_kernels* k, const char* prefix, bool opaque)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	for (uint32_t kernel = 0; kernel < KERNEL_GOLDEN; ++kernel)
	{
		char name[64];
		(void)snprintf(name, sizeof name, "%s.%s", prefix, kernel_names[kernel]);
		draw_test_expect_golden_digest(t, "kernels.digest", name, kernel_digest(&arena, k, kernel, opaque));
	}
	dd_arena_free(&arena);
}

/* ---- The plain set and its twins ---------------------------------------------------------------------------- */

static void sse2_holds_to_plain(dd_test* t)
{
	if (draw_kernels_sse2() == NULL)
	{
		dd_test_skip(t, "this build has no SSE2 set");
		return;
	}
	kernel_check_sets(t, draw_kernels_plain(), draw_kernels_sse2(), false);
}

/* AVX2 is held only where the processor runs it. */
static void avx2_holds_to_plain(dd_test* t)
{
	if (draw_kernels_avx2() == NULL)
	{
		dd_test_skip(t, "this build has no AVX2 set");
		return;
	}
	if ((draw_test_cpu() & DRAW_CPU_AVX2) == 0)
	{
		dd_test_skip(t, "no AVX2 here");
		return;
	}
	kernel_check_sets(t, draw_kernels_plain(), draw_kernels_avx2(), false);
}

static void neon_holds_to_plain(dd_test* t)
{
	if (draw_kernels_neon() == NULL)
	{
		dd_test_skip(t, "this build has no NEON set");
		return;
	}
	kernel_check_sets(t, draw_kernels_plain(), draw_kernels_neon(), false);
}

/* The plain set held to itself: the cases are a function of their keys alone, so a second run writes the same bytes. */
static void cases_reproduce(dd_test* t)
{
	kernel_check_sets(t, draw_kernels_plain(), draw_kernels_plain(), false);
	kernel_check_sets(t, draw_kernels_plain(), draw_kernels_plain(), true);
}

/* ---- Alphas and solids, by hand ------------------------------------------------------------------------------ */

static void alpha_rounds_and_holds(dd_test* t)
{
	const float inf = INFINITY;
	DD_EXPECT_EQ_U64(t, 0, draw_to_alpha(0.0f));
	DD_EXPECT_EQ_U64(t, 0, draw_to_alpha(-0.0f));
	DD_EXPECT_EQ_U64(t, 32768, draw_to_alpha(1.0f));
	DD_EXPECT_EQ_U64(t, 16384, draw_to_alpha(0.5f));
	DD_EXPECT_EQ_U64(t, 0, draw_to_alpha(-1.0f));
	DD_EXPECT_EQ_U64(t, 32768, draw_to_alpha(2.0f));
	DD_EXPECT_EQ_U64(t, 0, draw_to_alpha(NAN));
	DD_EXPECT_EQ_U64(t, 32768, draw_to_alpha(inf));
	DD_EXPECT_EQ_U64(t, 0, draw_to_alpha(-inf));
	/* A half of a 32768th rounds up; a 65536th is that half. */
	DD_EXPECT_EQ_U64(t, 1, draw_to_alpha(0.5f / 32768.0f));
	DD_EXPECT_EQ_U64(t, 1, draw_to_alpha(1.0f / 65536.0f));
	DD_EXPECT_EQ_U64(t, 32768, draw_to_alpha(32767.5f / 32768.0f));
	DD_EXPECT_EQ_U64(t, 32767, draw_to_alpha(32767.0f / 32768.0f));
	DD_EXPECT_EQ_U64(t, 32768, draw_to_alpha(1.0f - 1.0f / 8388608.0f));
}

static void solid_rounds_each_channel(dd_test* t)
{
	const draw_solid red = draw_solid_make(1.0f, 0.0f, 0.0f, 1.0f);
	const draw_solid mixed = draw_solid_make(0.5f, 0.25f, 2.0f, -1.0f);
	const draw_solid nan = draw_solid_make(NAN, NAN, NAN, NAN);
	DD_EXPECT_EQ_U64(t, 0xffff0000u, red.pixel);
	DD_EXPECT_EQ_I64(t, 16320, red.r6);
	DD_EXPECT_EQ_I64(t, 0, red.g6);
	DD_EXPECT_EQ_I64(t, 0, red.b6);
	DD_EXPECT_EQ_U64(t, 32768, red.alpha);
	/* Blue is held to one, green rounds 63.75 up and red 127.5 up; the alpha is held to zero. */
	DD_EXPECT_EQ_U64(t, 0xff8040ffu, mixed.pixel);
	DD_EXPECT_EQ_I64(t, 8160, mixed.r6);
	DD_EXPECT_EQ_I64(t, 4080, mixed.g6);
	DD_EXPECT_EQ_I64(t, 16320, mixed.b6);
	DD_EXPECT_EQ_U64(t, 0, mixed.alpha);
	/* A NaN is held to zero. */
	DD_EXPECT_EQ_U64(t, 0xff000000u, nan.pixel);
	DD_EXPECT_EQ_I64(t, 0, nan.r6);
	DD_EXPECT_EQ_U64(t, 0, nan.alpha);
}

/* Blends worked by hand on the plain set: a whole colour replaces, a zero coverage or alpha leaves a pixel alone. */
static void plain_blends_by_hand(dd_test* t)
{
	const draw_kernels* k = draw_kernels_plain();
	const draw_solid white = draw_solid_make(1.0f, 1.0f, 1.0f, 1.0f);
	uint32_t dst[4] = {0xff102030u, 0xff102030u, 0xff102030u, 0xff102030u};
	const uint8_t coverage[4] = {0, 255, 0, 255};
	const uint16_t alpha[4] = {0, 32768, 0, 32768};
	const uint32_t first[2] = {0x00000000u, 0xff000000u};
	const uint32_t second[2] = {0xfefefefeu, 0xff00ff00u};
	uint32_t mixed[2] = {0, 0};
	k->blend_mask(ld_slice_u32_make(dst, 4), dd_view_u8_make(coverage, 4), &white);
	DD_EXPECT_EQ_U64(t, 0xff102030u, dst[0]);
	DD_EXPECT_EQ_U64(t, 0xffffffffu, dst[1]);
	DD_EXPECT_EQ_U64(t, 0xff102030u, dst[2]);
	k->blend_alpha(ld_slice_u32_make(dst + 2, 2), ld_view_u16_make(alpha + 2, 2), &white);
	DD_EXPECT_EQ_U64(t, 0xff102030u, dst[2]);
	DD_EXPECT_EQ_U64(t, 0xffffffffu, dst[3]);
	/* The ends of an interpolation are its inputs. */
	k->interpolate(ld_slice_u32_make(mixed, 2), ld_view_u32_make(first, 2), ld_view_u32_make(second, 2), 0);
	DD_EXPECT_EQ_U64(t, first[0], mixed[0]);
	DD_EXPECT_EQ_U64(t, first[1], mixed[1]);
	k->interpolate(ld_slice_u32_make(mixed, 2), ld_view_u32_make(first, 2), ld_view_u32_make(second, 2), 256);
	DD_EXPECT_EQ_U64(t, second[0], mixed[0]);
	DD_EXPECT_EQ_U64(t, second[1], mixed[1]);
}

/* The plain set's over_colour is the canvas's draw_blend_over, pixel for pixel, on a translucent canvas: what a layer
   wrote before its rows were kernels. */
static void plain_over_is_the_canvas_blend(dd_test* t)
{
	const draw_kernels* k = draw_kernels_plain();
	draw_test_rng s = draw_test_rng_make(0x0b1e4du);
	uint64_t differ = 0;
	for (uint32_t trial = 0; trial < 4096; ++trial)
	{
		const uint32_t d = draw_test_rng_word(&s);
		const uint32_t pixel = draw_test_rng_below(&s, 3) == 0 ? d & 0x00ffffffu : d;
		const uint8_t m = (uint8_t)(draw_test_rng_word(&s) & 0xffu);
		draw_color c;
		uint8_t want[4];
		uint32_t got = pixel;
		c.r = draw_test_rng_between(&s, -0.1f, 1.1f);
		c.g = draw_test_rng_between(&s, -0.1f, 1.1f);
		c.b = draw_test_rng_between(&s, -0.1f, 1.1f);
		c.a = kernel_over_alpha(&s);
		memcpy(want, &pixel, sizeof want);
		draw_blend_over(want, c, (float)m / 255.0f, false);
		k->over_colour(ld_slice_u32_make(&got, 1), ld_view_u8_make(&m, 1), &c);
		differ += memcmp(want, &got, sizeof want) != 0 ? 1u : 0u;
	}
	DD_EXPECT_EQ_U64(t, 0, differ);
}

/* ---- The selection ------------------------------------------------------------------------------------------ */

static void expect_kernels(dd_test* t, const char* expected, uint32_t cpu, draw_kernels_level level)
{
	char words[200];
	const draw_kernels* k = draw_kernels_select(cpu, level);
	const char* got = k != NULL ? k->name : "none";
	(void)snprintf(words, sizeof words, "cpu 0x%" PRIx32 ", level %d: expected %s, got %s", cpu, (int)level, expected,
	               got);
	dd_test_expect(t, strcmp(expected, got) == 0, words, __FILE__, __LINE__);
}

/* The set each cpu and level select, for the build that runs. Forced levels fall back to plain when the build or the
   processor lacks them. */
static void selection_follows_bits_and_level(dd_test* t)
{
	const bool x64 = draw_kernels_sse2() != NULL;
	const bool arm64 = draw_kernels_neon() != NULL;
	expect_kernels(t, "plain", 0, DRAW_KERNELS_BEST);
	DD_EXPECT(t, draw_kernels_select(0, DRAW_KERNELS_BEST) == draw_kernels_plain());
	expect_kernels(t, "plain", 0, DRAW_KERNELS_PLAIN);
	expect_kernels(t, "plain", DRAW_CPU_AVX2 | DRAW_CPU_SSE2, DRAW_KERNELS_PLAIN);
	DD_EXPECT(t, draw_kernels_avx2() == NULL || x64);
	if (x64)
	{
		expect_kernels(t, "AVX2", DRAW_CPU_AVX2 | DRAW_CPU_SSE2, DRAW_KERNELS_BEST);
		expect_kernels(t, "SSE2", DRAW_CPU_SSE2, DRAW_KERNELS_BEST);
		expect_kernels(t, "SSE2", DRAW_CPU_AVX2 | DRAW_CPU_SSE2, DRAW_KERNELS_SSE2);
		expect_kernels(t, "AVX2", DRAW_CPU_AVX2 | DRAW_CPU_SSE2, DRAW_KERNELS_AVX2);
		expect_kernels(t, "plain", DRAW_CPU_SSE2, DRAW_KERNELS_AVX2);
		expect_kernels(t, "plain", DRAW_CPU_AVX2, DRAW_KERNELS_SSE2);
		expect_kernels(t, "plain", DRAW_CPU_NEON, DRAW_KERNELS_BEST);
		expect_kernels(t, "plain", DRAW_CPU_NEON, DRAW_KERNELS_NEON);
	}
	if (arm64)
	{
		expect_kernels(t, "NEON", DRAW_CPU_NEON, DRAW_KERNELS_BEST);
		expect_kernels(t, "NEON", DRAW_CPU_NEON, DRAW_KERNELS_NEON);
		expect_kernels(t, "plain", DRAW_CPU_AVX2 | DRAW_CPU_SSE2, DRAW_KERNELS_BEST);
		expect_kernels(t, "plain", DRAW_CPU_NEON, DRAW_KERNELS_SSE2);
	}
	if (!x64 && !arm64)
	{
		expect_kernels(t, "plain", DRAW_CPU_AVX2 | DRAW_CPU_SSE2 | DRAW_CPU_NEON, DRAW_KERNELS_BEST);
	}
}

/* ---- Against an earlier implementation's kernels ------------------------------------------------------------ */

/* The earlier implementation's plain kernels, interpolate and blend_constant wrote these cases' bytes. */
static void plain_holds_to_render(dd_test* t)
{
	kernel_check_golden(t, draw_kernels_plain(), "plain", false);
}

/* The earlier implementation's SSE2 and AVX2 sets, on opaque destinations: the same arithmetic, bit for bit. Their
   blend mask kept a translucent destination's alpha, so only opaque destinations compare. */
static void sse2_holds_to_render_on_opaque(dd_test* t)
{
	if (draw_kernels_sse2() == NULL)
	{
		dd_test_skip(t, "this build has no SSE2 set");
		return;
	}
	kernel_check_golden(t, draw_kernels_sse2(), "opaque.sse2", true);
}

static void avx2_holds_to_render_on_opaque(dd_test* t)
{
	if (draw_kernels_avx2() == NULL || (draw_test_cpu() & DRAW_CPU_AVX2) == 0)
	{
		dd_test_skip(t, "no AVX2 here");
		return;
	}
	kernel_check_golden(t, draw_kernels_avx2(), "opaque.avx2", true);
}

/* The values draw_to_alpha and draw_solid_make are held over: the ends and past them, and 4096 from a fixed seed. */
static size_t alpha_values(float* values, size_t cap)
{
	static const float fixed[13] = {0.0f,
	                                -0.0f,
	                                1.0f,
	                                0.5f,
	                                -1.0f,
	                                2.0f,
	                                NAN,
	                                INFINITY,
	                                -INFINITY,
	                                0.5f / 32768.0f,
	                                1.0f / 65536.0f,
	                                32767.5f / 32768.0f,
	                                1.0f - 1.0f / 8388608.0f};
	draw_test_rng s = draw_test_rng_make(0x7a1fau);
	size_t n = 0;
	for (size_t i = 0; i < 13 && n < cap; ++i)
	{
		values[n++] = fixed[i];
	}
	for (size_t i = 0; i < 4096 && n < cap; ++i)
	{
		values[n++] = draw_test_rng_between(&s, -2.0f, 3.0f);
	}
	return n;
}

/* The earlier implementation's to_alpha and make_solid gave these values. */
static void alpha_and_solid_hold_to_render(dd_test* t)
{
	static float values[13 + 4096];
	const size_t n = alpha_values(values, sizeof values / sizeof values[0]);
	uint64_t alpha_digest = draw_test_digest_start();
	uint64_t solid_digest = draw_test_digest_start();
	for (size_t i = 0; i < n; ++i)
	{
		uint8_t bytes[4];
		const uint32_t a = draw_to_alpha(values[i]);
		bytes[0] = (uint8_t)(a & 0xffu);
		bytes[1] = (uint8_t)(a >> 8 & 0xffu);
		bytes[2] = (uint8_t)(a >> 16 & 0xffu);
		bytes[3] = (uint8_t)(a >> 24 & 0xffu);
		alpha_digest = draw_test_digest(alpha_digest, dd_view_u8_make(bytes, sizeof bytes));
	}
	for (size_t i = 0; i < 4096; ++i)
	{
		uint8_t bytes[12];
		const draw_solid s = draw_solid_make(values[i % n], values[(i * 3 + 1) % n], values[(i * 5 + 2) % n],
		                                     values[(i * 7 + 3) % n]);
		const uint16_t b6 = (uint16_t)s.b6;
		const uint16_t g6 = (uint16_t)s.g6;
		const uint16_t r6 = (uint16_t)s.r6;
		bytes[0] = (uint8_t)(s.pixel & 0xffu);
		bytes[1] = (uint8_t)(s.pixel >> 8 & 0xffu);
		bytes[2] = (uint8_t)(s.pixel >> 16 & 0xffu);
		bytes[3] = (uint8_t)(s.pixel >> 24 & 0xffu);
		bytes[4] = (uint8_t)(b6 & 0xffu);
		bytes[5] = (uint8_t)(b6 >> 8);
		bytes[6] = (uint8_t)(g6 & 0xffu);
		bytes[7] = (uint8_t)(g6 >> 8);
		bytes[8] = (uint8_t)(r6 & 0xffu);
		bytes[9] = (uint8_t)(r6 >> 8);
		bytes[10] = (uint8_t)(s.alpha & 0xffu);
		bytes[11] = (uint8_t)(s.alpha >> 8);
		solid_digest = draw_test_digest(solid_digest, dd_view_u8_make(bytes, sizeof bytes));
	}
	draw_test_expect_golden_digest(t, "kernels.digest", "to_alpha", alpha_digest);
	draw_test_expect_golden_digest(t, "kernels.digest", "make_solid", solid_digest);
}

/* ---- Planar pictures ---------------------------------------------------------------------------------------- */

/* The conversion as it was first written, one pixel at a time: each chroma pair interpolated across, then down. */
static float yuv_reference_sample(const uint8_t* row, size_t index, bool wide)
{
	uint16_t value;
	if (!wide)
	{
		return (float)row[index] / 255.0f;
	}
	memcpy(&value, row + index * 2, sizeof value);
	return (float)value / 65535.0f;
}

static void yuv_reference_at(size_t pixel, size_t last, float shift, size_t* first, size_t* second, float* t)
{
	float part = (pixel % 2 != 0 ? 0.25f : -0.25f) + shift * 0.5f;
	*first = pixel / 2;
	if (part < 0.0f)
	{
		if (*first == 0)
		{
			*second = 0;
			*t = 0.0f;
			return;
		}
		--*first;
		part += 1.0f;
	}
	*second = *first < last ? *first + 1 : *first;
	*t = part;
}

static int yuv_reference_byte(const float m[4], float y, float u, float v)
{
	const float f = m[0] * y + m[1] * u + m[2] * v + m[3];
	return f <= 0.0f ? 0 : f >= 1.0f ? 255 : (int)(f * 255.0f + 0.5f);
}

/* The largest difference, over every channel, between the conversion and the reference. */
static int yuv_reference_distance(const dd_image_view* view, const dd_image_view* got)
{
	const draw_yuv_params params = draw_yuv_params_of(view);
	const bool wide = view->format == DD_PIXEL_P010;
	const size_t w = (size_t)view->width;
	const size_t h = (size_t)view->height;
	int worst = 0;
	for (size_t row = 0; row < h; ++row)
	{
		size_t ya;
		size_t yb;
		float ty;
		yuv_reference_at(row, (h - 1) / 2, params.chroma_y, &ya, &yb, &ty);
		const uint8_t* ua = view->chroma + ya * (size_t)view->chroma_stride;
		const uint8_t* ub = view->chroma + yb * (size_t)view->chroma_stride;
		for (size_t x = 0; x < w; ++x)
		{
			size_t xa;
			size_t xb;
			float tx;
			float uv[2];
			yuv_reference_at(x, (w - 1) / 2, params.chroma_x, &xa, &xb, &tx);
			for (size_t i = 0; i < 2; ++i)
			{
				const float a0 = yuv_reference_sample(ua, xa * 2 + i, wide);
				const float a1 = yuv_reference_sample(ua, xb * 2 + i, wide);
				const float b0 = yuv_reference_sample(ub, xa * 2 + i, wide);
				const float b1 = yuv_reference_sample(ub, xb * 2 + i, wide);
				const float top = a0 + (a1 - a0) * tx;
				const float bottom = b0 + (b1 - b0) * tx;
				uv[i] = top + (bottom - top) * ty;
			}
			const float y = yuv_reference_sample(view->pixels + row * (size_t)view->stride, x, wide);
			const uint8_t* pixel = got->pixels + row * (size_t)got->stride + x * 4;
			const int want[3] = {yuv_reference_byte(params.rgb[2], y, uv[0], uv[1]),
			                     yuv_reference_byte(params.rgb[1], y, uv[0], uv[1]),
			                     yuv_reference_byte(params.rgb[0], y, uv[0], uv[1])};
			for (size_t c = 0; c < 3; ++c)
			{
				const int d = abs(want[c] - (int)pixel[c]);
				worst = d > worst ? d : worst;
			}
			worst = pixel[3] != 255 ? 256 : worst;
		}
	}
	return worst;
}

static void yuv_planar_case(dd_test* t, dd_arena* arena, dd_pixel_format format, int32_t width, int32_t height)
{
	static const dd_chroma_siting sitings[] = {DD_CHROMA_CENTRE, DD_CHROMA_LEFT,        DD_CHROMA_TOP_LEFT,
	                                           DD_CHROMA_TOP,    DD_CHROMA_BOTTOM_LEFT, DD_CHROMA_BOTTOM};
	draw_test_rng s = draw_test_rng_make(0x9e3a7u + (uint32_t)width);
	const size_t sample = format == DD_PIXEL_P010 ? 2 : 1;
	const size_t stride = (size_t)width * sample + 6;
	const size_t chroma_stride = ((size_t)width + 1) / 2 * 2 * sample + 4;
	const size_t chroma_rows = ((size_t)height + 1) / 2;
	uint8_t* luma = kernel_bytes(arena, stride * (size_t)height, &s);
	uint8_t* chroma = kernel_bytes(arena, chroma_stride * chroma_rows, &s);
	const draw_kernels* best = draw_kernels_select(draw_test_cpu(), DRAW_KERNELS_BEST);
	char words[160];
	for (size_t i = 0; i < sizeof sitings / sizeof sitings[0]; ++i)
	{
		const dd_image_view view = {.pixels = luma,
		                            .stride = (ptrdiff_t)stride,
		                            .width = width,
		                            .height = height,
		                            .format = format,
		                            .matrix = i % 2 == 0 ? DD_YUV_BT709 : DD_YUV_BT601,
		                            .limited_range = i % 3 != 0,
		                            .siting = sitings[i],
		                            .chroma = chroma,
		                            .chroma_stride = (ptrdiff_t)chroma_stride};
		draw_test_dispatch d;
		dd_image_view plain;
		dd_image_view banded;
		draw_test_dispatch_init(&d, 3, DRAW_TEST_SCRAMBLED);
		if (!DD_EXPECT_OK(t, draw_yuv_bgrx(&view, draw_kernels_plain(), NULL, arena, &plain)) ||
		    !DD_EXPECT_OK(t, draw_yuv_bgrx(&view, best, &d.dispatch, arena, &banded)))
		{
			return;
		}
		const int distance = yuv_reference_distance(&view, &plain);
		(void)snprintf(words, sizeof words, "%s %dx%d siting %d: %d levels from the reference",
		               format == DD_PIXEL_P010 ? "P010" : "NV12", (int)width, (int)height, (int)sitings[i], distance);
		dd_test_expect(t, distance <= 1, words, __FILE__, __LINE__);
		DD_EXPECT(t, height <= 16 || d.tasks > 1); /* a band is 16 rows */
		draw_test_expect_same_pixels(t, plain, banded, words);
	}
}

/* Rows longer than a chunk, of odd width and height, cut into bands that run in any order: every siting stays within
   a level of the per-pixel reference, and every kernel set and dispatch writes the same bytes. */
static void planar_conversion_holds_to_the_reference(dd_test* t)
{
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	yuv_planar_case(t, &arena, DD_PIXEL_NV12, 301, 37);
	yuv_planar_case(t, &arena, DD_PIXEL_P010, 263, 19);
	yuv_planar_case(t, &arena, DD_PIXEL_NV12, 1, 1);
	dd_arena_free(&arena);
}

/* Neutral chroma is the code 128, or 512 in ten bits, and leaves a grey with no tint; black and white of each range are
   0 and 255. */
static void planar_greys_are_neutral(dd_test* t)
{
	static const struct
	{
		dd_pixel_format format;
		bool limited;
		uint16_t luma;
		uint8_t grey;
	} cases[] = {{DD_PIXEL_NV12, true, 16, 0},     {DD_PIXEL_NV12, true, 126, 128}, {DD_PIXEL_NV12, true, 235, 255},
	             {DD_PIXEL_NV12, false, 0, 0},     {DD_PIXEL_NV12, false, 77, 77},  {DD_PIXEL_NV12, false, 255, 255},
	             {DD_PIXEL_P010, true, 64, 0},     {DD_PIXEL_P010, true, 500, 127}, {DD_PIXEL_P010, true, 940, 255},
	             {DD_PIXEL_P010, false, 1023, 255}};
	static const dd_yuv_matrix matrices[] = {DD_YUV_BT601, DD_YUV_BT709, DD_YUV_BT2020};
	dd_arena arena;
	dd_arena_init_growable(&arena, t->alloc, 0);
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const bool wide = cases[i].format == DD_PIXEL_P010;
		const uint16_t luma10 = (uint16_t)(cases[i].luma << 6);
		const uint16_t chroma10[2] = {512 << 6, 512 << 6};
		const uint8_t luma8 = (uint8_t)cases[i].luma;
		const uint8_t chroma8[2] = {128, 128};
		for (size_t m = 0; m < sizeof matrices / sizeof matrices[0]; ++m)
		{
			const dd_image_view view = {.pixels = wide ? (const uint8_t*)&luma10 : &luma8,
			                            .stride = 2,
			                            .width = 1,
			                            .height = 1,
			                            .format = cases[i].format,
			                            .matrix = matrices[m],
			                            .limited_range = cases[i].limited,
			                            .chroma = wide ? (const uint8_t*)chroma10 : chroma8,
			                            .chroma_stride = 4};
			dd_image_view got;
			if (DD_EXPECT_OK(t, draw_yuv_bgrx(&view, draw_kernels_plain(), NULL, &arena, &got)))
			{
				DD_EXPECT_EQ_U64(t, cases[i].grey, got.pixels[0]);
				DD_EXPECT_EQ_U64(t, cases[i].grey, got.pixels[1]);
				DD_EXPECT_EQ_U64(t, cases[i].grey, got.pixels[2]);
			}
		}
	}
	dd_arena_free(&arena);
}

static const dd_test_case kernel_cases_list[] = {
	{"selection_follows_bits_and_level", selection_follows_bits_and_level},
	{"alpha_rounds_and_holds", alpha_rounds_and_holds},
	{"solid_rounds_each_channel", solid_rounds_each_channel},
	{"plain_blends_by_hand", plain_blends_by_hand},
	{"plain_over_is_the_canvas_blend", plain_over_is_the_canvas_blend},
	{"cases_reproduce", cases_reproduce},
	{"sse2_holds_to_plain", sse2_holds_to_plain},
	{"avx2_holds_to_plain", avx2_holds_to_plain},
	{"neon_holds_to_plain", neon_holds_to_plain},
	{"planar_conversion_holds_to_the_reference", planar_conversion_holds_to_the_reference},
	{"planar_greys_are_neutral", planar_greys_are_neutral},
};

const dd_test_suite draw_kernel_suite = {"draw.kernels", kernel_cases_list,
                                         sizeof kernel_cases_list / sizeof kernel_cases_list[0]};

static const dd_test_case kernel_golden_cases[] = {
	{"plain_holds_to_render", plain_holds_to_render},
	{"sse2_holds_to_render_on_opaque", sse2_holds_to_render_on_opaque},
	{"avx2_holds_to_render_on_opaque", avx2_holds_to_render_on_opaque},
	{"alpha_and_solid_hold_to_render", alpha_and_solid_hold_to_render},
};

const dd_test_suite draw_kernel_golden_suite = {"golden.draw.kernels", kernel_golden_cases,
                                                sizeof kernel_golden_cases / sizeof kernel_golden_cases[0]};

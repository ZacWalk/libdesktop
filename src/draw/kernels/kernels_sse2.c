// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the SSE2 pixel kernels, the x64 baseline, four pixels a step. Each lane takes the arithmetic of the plain
// set (kernels_plain.c), so the bytes are the same; a remainder shorter than a group is the plain set's.

#include "../kernels.h"

#include <emmintrin.h>
#include <string.h>

typedef struct sse2_pair
{
	__m128i lo;
	__m128i hi;
} sse2_pair;

static __m128i sse2_load(const void* p)
{
	return _mm_loadu_si128((const __m128i*)p);
}

static void sse2_store(void* p, const __m128i v)
{
	_mm_storeu_si128((__m128i*)p, v);
}

static __m128i sse2_load32(const void* p)
{
	uint32_t v;
	memcpy(&v, p, sizeof v);
	return _mm_cvtsi32_si128((int32_t)v);
}

static __m128i sse2_select(const __m128i mask, const __m128i yes, const __m128i no)
{
	return _mm_or_si128(_mm_and_si128(mask, yes), _mm_andnot_si128(mask, no));
}

// Whether the eight sixteen-bit lanes of v are all zero. A loadl leaves the upper four at zero, so this asks the lower
// four.
static bool sse2_all_zero(const __m128i v)
{
	return _mm_movemask_epi8(_mm_cmpeq_epi16(v, _mm_setzero_si128())) == 0xffff;
}

// Four alphas, one a pixel, each across its pixel's four lanes: pixels 0 and 1 in lo, pixels 2 and 3 in hi.
static sse2_pair sse2_spread(const __m128i a4)
{
	const __m128i pairs = _mm_unpacklo_epi16(a4, a4);
	sse2_pair p;
	p.lo = _mm_unpacklo_epi32(pairs, pairs);
	p.hi = _mm_unpackhi_epi32(pairs, pairs);
	return p;
}

// Channels of two pixels in sixteen-bit lanes, blended towards s6 at a, which is below 32768.
static __m128i sse2_blend_lanes(const __m128i d, const __m128i s6, const __m128i a)
{
	const __m128i d6 = _mm_slli_epi16(d, 6);
	const __m128i product = _mm_mulhi_epi16(_mm_slli_epi16(_mm_sub_epi16(s6, d6), 1), a);
	return _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(d6, product), _mm_set1_epi16(32)), 6);
}

// Four pixels blended: lo and hi take pixels 0 and 1, then 2 and 3, each with its own towards and alpha.
static __m128i sse2_blend_quad(const __m128i d, const __m128i s6_lo, const __m128i s6_hi, const __m128i a_lo,
                               const __m128i a_hi)
{
	const __m128i zero = _mm_setzero_si128();
	const __m128i lo = sse2_blend_lanes(_mm_unpacklo_epi8(d, zero), s6_lo, a_lo);
	const __m128i hi = sse2_blend_lanes(_mm_unpackhi_epi8(d, zero), s6_hi, a_hi);
	return _mm_or_si128(_mm_packus_epi16(lo, hi), _mm_set1_epi32((int32_t)0xff000000u));
}

// Pixels whose alpha is zero keep the destination, alpha byte and all, as the plain set leaves them.
static __m128i sse2_keep_untouched(const __m128i d, const __m128i a_lo, const __m128i a_hi, const __m128i result)
{
	const __m128i zero = _mm_setzero_si128();
	return sse2_select(_mm_packs_epi16(_mm_cmpeq_epi16(a_lo, zero), _mm_cmpeq_epi16(a_hi, zero)), d, result);
}

static __m128i sse2_solid_lanes(const draw_solid* c)
{
	return _mm_setr_epi16(c->b6, c->g6, c->r6, 0, c->b6, c->g6, c->r6, 0);
}

static void sse2_blend_solid_n(uint32_t* restrict dst, size_t count, const draw_solid* restrict c, uint32_t a)
{
	const __m128i s6 = sse2_solid_lanes(c);
	const __m128i av = _mm_set1_epi16((int16_t)a);
	size_t i = 0;
	for (; i + 4 <= count; i += 4)
	{
		sse2_store(dst + i, sse2_blend_quad(sse2_load(dst + i), s6, s6, av, av));
	}
	if (i < count)
	{
		draw_kernels_plain()->blend_solid(ld_slice_u32_make(dst + i, count - i), c, a);
	}
}

// A row of bytes under coverage: four pixels a step, the plain set for the rest.
static void sse2_mask_row(uint8_t* restrict dst, const uint8_t* restrict coverage, size_t count,
                          const draw_solid* restrict c)
{
	const __m128i s6 = sse2_solid_lanes(c);
	const __m128i alpha = _mm_set1_epi16((int16_t)c->alpha);
	const __m128i whole = _mm_set1_epi32((int32_t)c->pixel);
	const __m128i zero = _mm_setzero_si128();
	const bool opaque = c->alpha == DRAW_ALPHA_ONE;
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		uint32_t m4;
		memcpy(&m4, coverage + i, sizeof m4);
		if (m4 == 0)
		{
			continue;
		}
		if (m4 == 0xffffffffu && opaque)
		{
			sse2_store(dst + 4 * i, whole);
			continue;
		}

		const __m128i m = _mm_cvtsi32_si128((int32_t)m4);
		const __m128i pairs = _mm_unpacklo_epi8(m, m);
		// Each pixel's coverage across its four bytes. Zero coverage keeps the pixel, whatever its scaled alpha, as the
		// plain set keeps it.
		const __m128i each = _mm_unpacklo_epi16(pairs, pairs);
		const sse2_pair scaled = sse2_spread(pairs);
		const __m128i lo = _mm_mulhi_epu16(scaled.lo, alpha);
		const __m128i hi = _mm_mulhi_epu16(scaled.hi, alpha);
		const __m128i d = sse2_load(dst + 4 * i);
		__m128i result = sse2_select(_mm_cmpeq_epi8(each, zero), d, sse2_blend_quad(d, s6, s6, lo, hi));
		if (opaque)
		{
			result = sse2_select(_mm_cmpeq_epi8(each, _mm_set1_epi8(-1)), whole, result);
		}
		sse2_store(dst + 4 * i, result);
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_mask_rect(ld_slice_u8_make(dst + 4 * i, 4 * (count - i)), 0,
		                                      ld_view_u8_make(coverage + i, count - i), 0, count - i, 1, c);
	}
}

static void sse2_blend_mask_n(uint32_t* restrict dst, const uint8_t* restrict coverage, size_t count,
                              const draw_solid* restrict c)
{
	sse2_mask_row((uint8_t*)dst, coverage, count, c);
}

static void sse2_blend_mask_rect_n(uint8_t* restrict dst, ptrdiff_t dst_stride, const uint8_t* restrict coverage,
                                   ptrdiff_t coverage_stride, size_t count, size_t rows, const draw_solid* restrict c)
{
	for (size_t y = 0; y < rows; ++y)
	{
		sse2_mask_row(dst + (ptrdiff_t)y * dst_stride, coverage + (ptrdiff_t)y * coverage_stride, count, c);
	}
}

static void sse2_blend_alpha_n(uint32_t* restrict dst, const uint16_t* restrict alpha, size_t count,
                               const draw_solid* restrict c)
{
	const __m128i s6 = sse2_solid_lanes(c);
	const __m128i whole = _mm_set1_epi32((int32_t)c->pixel);
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		const __m128i a4 = _mm_loadl_epi64((const __m128i*)(const void*)(alpha + i));
		if (sse2_all_zero(a4))
		{
			continue;
		}

		const __m128i at_one = _mm_cmpeq_epi16(a4, _mm_set1_epi16(INT16_MIN)); // 32768 in a sixteen-bit lane
		const __m128i full = _mm_unpacklo_epi16(at_one, at_one);
		const sse2_pair s = sse2_spread(_mm_sub_epi16(a4, _mm_srli_epi16(a4, 15)));
		const __m128i d = sse2_load(dst + i);
		sse2_store(dst + i, sse2_select(full, whole,
		                                sse2_keep_untouched(d, s.lo, s.hi, sse2_blend_quad(d, s6, s6, s.lo, s.hi))));
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_alpha(ld_slice_u32_make(dst + i, count - i), ld_view_u16_make(alpha + i, count - i),
		                                  c);
	}
}

static void sse2_blend_pixels_n(uint32_t* restrict dst, const uint32_t* restrict src, const uint16_t* restrict alpha,
                                size_t count)
{
	const __m128i zero = _mm_setzero_si128();
	const __m128i opaque = _mm_set1_epi32((int32_t)0xff000000u);
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		const __m128i a4 = _mm_loadl_epi64((const __m128i*)(const void*)(alpha + i));
		if (sse2_all_zero(a4))
		{
			continue;
		}

		const __m128i at_one = _mm_cmpeq_epi16(a4, _mm_set1_epi16(INT16_MIN));
		const __m128i full = _mm_unpacklo_epi16(at_one, at_one);
		const sse2_pair s_alpha = sse2_spread(_mm_sub_epi16(a4, _mm_srli_epi16(a4, 15)));
		const __m128i s = sse2_load(src + i);
		const __m128i s6_lo = _mm_slli_epi16(_mm_unpacklo_epi8(s, zero), 6);
		const __m128i s6_hi = _mm_slli_epi16(_mm_unpackhi_epi8(s, zero), 6);
		const __m128i d = sse2_load(dst + i);
		const __m128i blended = sse2_keep_untouched(d, s_alpha.lo, s_alpha.hi,
		                                            sse2_blend_quad(d, s6_lo, s6_hi, s_alpha.lo, s_alpha.hi));
		sse2_store(dst + i, sse2_select(full, _mm_or_si128(s, opaque), blended));
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_pixels(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i),
		                                   ld_view_u16_make(alpha + i, count - i));
	}
}

static void sse2_blend_image_n(uint32_t* restrict dst, const uint32_t* restrict src, size_t count, uint32_t a,
                               bool has_alpha)
{
	const __m128i zero = _mm_setzero_si128();
	const __m128i opaque = _mm_set1_epi32((int32_t)0xff000000u);
	const __m128i av = _mm_set1_epi16((int16_t)a);
	size_t i = 0;

	if (!has_alpha && a >= (uint32_t)DRAW_ALPHA_ONE)
	{
		for (; i + 4 <= count; i += 4)
		{
			sse2_store(dst + i, _mm_or_si128(sse2_load(src + i), opaque));
		}
		for (; i < count; ++i)
		{
			dst[i] = src[i] | 0xff000000u;
		}
		return;
	}

	for (; i + 4 <= count; i += 4)
	{
		const __m128i s = sse2_load(src + i);
		const __m128i s6_lo = _mm_slli_epi16(_mm_unpacklo_epi8(s, zero), 6);
		const __m128i s6_hi = _mm_slli_epi16(_mm_unpackhi_epi8(s, zero), 6);

		if (!has_alpha)
		{
			sse2_store(dst + i, sse2_blend_quad(sse2_load(dst + i), s6_lo, s6_hi, av, av));
			continue;
		}

		// Each pixel's alpha byte doubled into sixteen bits across its four lanes, scaled by a.
		const __m128i doubled_lo = _mm_unpacklo_epi8(s, s);
		const __m128i doubled_hi = _mm_unpackhi_epi8(s, s);
		const __m128i lo = _mm_mulhi_epu16(_mm_shufflehi_epi16(_mm_shufflelo_epi16(doubled_lo, 0xff), 0xff), av);
		const __m128i hi = _mm_mulhi_epu16(_mm_shufflehi_epi16(_mm_shufflelo_epi16(doubled_hi, 0xff), 0xff), av);
		const __m128i d = sse2_load(dst + i);
		__m128i result = sse2_keep_untouched(d, lo, hi, sse2_blend_quad(d, s6_lo, s6_hi, lo, hi));

		if (a == (uint32_t)DRAW_ALPHA_ONE)
		{
			result = sse2_select(_mm_cmpeq_epi32(_mm_and_si128(s, opaque), opaque), s, result);
		}
		sse2_store(dst + i, result);
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_image(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i),
		                                  a, has_alpha);
	}
}

// One pixel's four bytes as four floats.
static __m128 sse2_load_pixel(const uint8_t* p)
{
	const __m128i zero = _mm_setzero_si128();
	return _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(sse2_load32(p), zero), zero));
}

static void sse2_filter_row_taps(float* restrict out, const uint8_t* restrict row, const int32_t* restrict offsets,
                                 const float* restrict weights, int32_t taps, size_t count)
{
	for (size_t i = 0; i < count; ++i)
	{
		__m128 acc = _mm_setzero_ps();
		for (int32_t t = 0; t < taps; ++t)
		{
			const size_t k = i * (size_t)taps + (size_t)t;
			acc = _mm_add_ps(acc, _mm_mul_ps(sse2_load_pixel(row + offsets[k]), _mm_set1_ps(weights[k])));
		}
		_mm_storeu_ps(out + i * 4, acc);
	}
}

static void sse2_filter_row_n(float* restrict out, const uint8_t* restrict row, size_t row_len,
                              const int32_t* restrict offsets, const float* restrict weights, int32_t taps,
                              size_t count)
{
	if (taps == 2 || taps == 4)
	{
		sse2_filter_row_taps(out, row, offsets, weights, taps, count);
		return;
	}
	draw_kernels_plain()->filter_row(ld_slice_f32_make(out, count * 4), ld_view_u8_make(row, row_len),
	                                 ld_view_i32_make(offsets, count * (size_t)taps),
	                                 ld_view_f32_make(weights, count * (size_t)taps), taps);
}

static void sse2_filter_column_n(uint32_t* restrict out, uint16_t* restrict alpha, const float* const* restrict rows,
                                 const float* restrict weights, int32_t taps, size_t count, float scale, bool has_alpha)
{
	const __m128 zero = _mm_setzero_ps();
	const __m128 top = _mm_set1_ps(255.0f);

	for (size_t i = 0; i < count; ++i)
	{
		__m128 acc = _mm_setzero_ps();
		for (int32_t j = 0; j < taps; ++j)
		{
			acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(rows[j] + i * 4), _mm_set1_ps(weights[j])));
		}

		acc = _mm_min_ps(_mm_max_ps(acc, zero), top);
		const __m128i ints = _mm_cvttps_epi32(acc);
		const __m128i words = _mm_packs_epi32(ints, ints);
		uint32_t pixel = (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(words, words));

		if (alpha != NULL)
		{
			alpha[i] = draw_kernel_filtered_alpha(_mm_cvtss_f32(_mm_shuffle_ps(acc, acc, _MM_SHUFFLE(3, 3, 3, 3))),
			                                      scale, has_alpha);
		}
		else
		{
			pixel |= 0xff000000u;
		}
		out[i] = pixel;
	}
}

// Four pixels' channels, each already truncated to an int, as opaque BGRA; the bytes saturate as the plain set clamps.
static __m128i sse2_pack_bgr(const __m128i b, const __m128i g, const __m128i r)
{
	const __m128i bytes = _mm_packus_epi16(_mm_packs_epi32(b, g), _mm_packs_epi32(r, _mm_set1_epi32(255)));
	const __m128i bg = _mm_unpacklo_epi8(bytes, _mm_srli_si128(bytes, 4));
	const __m128i ra = _mm_unpacklo_epi8(_mm_srli_si128(bytes, 8), _mm_srli_si128(bytes, 12));
	return _mm_unpacklo_epi16(bg, ra);
}

// One channel of four pixels: row m[0..3] of the matrix, rounded and held to a byte as the plain set holds it.
static __m128i sse2_yuv_channel(const __m128 y, const __m128 u, const __m128 v, const float* row)
{
	__m128 f = _mm_mul_ps(_mm_set1_ps(row[0]), y);
	f = _mm_add_ps(f, _mm_mul_ps(_mm_set1_ps(row[1]), u));
	f = _mm_add_ps(f, _mm_mul_ps(_mm_set1_ps(row[2]), v));
	f = _mm_add_ps(f, _mm_set1_ps(row[3]));
	const __m128 scaled = _mm_add_ps(_mm_mul_ps(f, _mm_set1_ps(255.0f)), _mm_set1_ps(0.5f));
	return _mm_cvttps_epi32(_mm_min_ps(_mm_max_ps(scaled, _mm_setzero_ps()), _mm_set1_ps(255.0f)));
}

// Four pixels from their luma, in floats, and their four u and v pairs.
static __m128i sse2_convert_yuv4(const __m128 y, const float* chroma, const float* m)
{
	const __m128 lo = _mm_loadu_ps(chroma);
	const __m128 hi = _mm_loadu_ps(chroma + 4);
	const __m128 u = _mm_shuffle_ps(lo, hi, _MM_SHUFFLE(2, 0, 2, 0));
	const __m128 v = _mm_shuffle_ps(lo, hi, _MM_SHUFFLE(3, 1, 3, 1));
	const __m128i b = sse2_yuv_channel(y, u, v, m + 8);
	const __m128i g = sse2_yuv_channel(y, u, v, m + 4);
	const __m128i r = sse2_yuv_channel(y, u, v, m + 0);
	return sse2_pack_bgr(b, g, r);
}

static void sse2_nv12_row_n(uint32_t* restrict dst, const uint8_t* restrict luma, const float* restrict chroma,
                            size_t count, const float* restrict m, float norm)
{
	const __m128i zero = _mm_setzero_si128();
	const __m128 n = _mm_set1_ps(norm);
	const size_t quads = count / 4;

	for (size_t q = 0; q < quads; ++q)
	{
		const size_t x = q * 4;
		const __m128 y = _mm_mul_ps(_mm_cvtepi32_ps(
										_mm_unpacklo_epi16(_mm_unpacklo_epi8(sse2_load32(luma + x), zero), zero)),
		                            n);
		sse2_store(dst + x, sse2_convert_yuv4(y, chroma + x * 2, m));
	}

	const size_t done = quads * 4;
	if (done < count)
	{
		draw_kernels_plain()->nv12_row(ld_slice_u32_make(dst + done, count - done),
		                               ld_view_u8_make(luma + done, count - done),
		                               ld_view_f32_make(chroma + done * 2, (count - done) * 2), m, norm);
	}
}

static void sse2_p010_row_n(uint32_t* restrict dst, const uint16_t* restrict luma, const float* restrict chroma,
                            size_t count, const float* restrict m, float norm)
{
	const __m128i zero = _mm_setzero_si128();
	const __m128 n = _mm_set1_ps(norm);
	const size_t quads = count / 4;

	for (size_t q = 0; q < quads; ++q)
	{
		const size_t x = q * 4;
		const __m128i y16 = _mm_loadl_epi64((const __m128i*)(const void*)(luma + x));
		const __m128 y = _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(y16, zero)), n);
		sse2_store(dst + x, sse2_convert_yuv4(y, chroma + x * 2, m));
	}

	const size_t done = quads * 4;
	if (done < count)
	{
		draw_kernels_plain()->p010_row(ld_slice_u32_make(dst + done, count - done),
		                               ld_view_u16_make(luma + done, count - done),
		                               ld_view_f32_make(chroma + done * 2, (count - done) * 2), m, norm);
	}
}

static __m128 sse2_lerp(const __m128 a, const __m128 c, const __m128 t)
{
	return _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(c, a), t));
}

// The four RGBA samples of one corner of a cube cell, as floats.
static __m128 sse2_cube_sample(const uint16_t* p)
{
	return _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_loadl_epi64((const __m128i*)(const void*)p), _mm_setzero_si128()));
}

// One axis of four pixels located in the cube, as the plain set locates it: the sample below each signal, held below
// the last, and how far the signal lies towards the next.
static __m128 sse2_locate_in_cube(const uint16_t* s, const size_t step, const __m128 scale, const __m128i top,
                                  int32_t* index)
{
	const __m128 x = _mm_mul_ps(_mm_cvtepi32_ps(_mm_setr_epi32(s[0], s[step], s[step * 2], s[step * 3])), scale);
	const __m128i below = _mm_cvttps_epi32(x);
	const __m128i held = sse2_select(_mm_cmpgt_epi32(below, top), top, below);
	_mm_storeu_si128((__m128i*)(void*)index, held);
	return _mm_sub_ps(x, _mm_cvtepi32_ps(held));
}

// Four pixels a step: the cell of each is located four at a time, then each pixel's three channels and its fourth are
// blended together in one vector. The fourth is dropped, and the bytes come out as the plain set rounds them; a sum
// is never negative, so the saturating packs hold it at 255 as the plain set does.
static void sse2_tone_map_row_n(uint32_t* restrict dst, const uint16_t* restrict rgb, size_t step,
                                const uint16_t* restrict cube, int32_t size, size_t count)
{
	const int32_t last = size - 1;
	const __m128 scale = _mm_set1_ps((float)last / 65535.0f);
	const __m128 to_byte = _mm_set1_ps(255.0f / 65535.0f);
	const __m128 half = _mm_set1_ps(0.5f);
	const __m128i top = _mm_set1_epi32(last - 1);
	const size_t step_g = (size_t)size * 4;
	const size_t step_b = step_g * (size_t)size;
	const size_t quads = count / 4;

	for (size_t q = 0; q < quads; ++q)
	{
		const uint16_t* const s = rgb + q * 4 * step;
		int32_t ir[4];
		int32_t ig[4];
		int32_t ib[4];
		float wr[4];
		float wg[4];
		float wb[4];
		_mm_storeu_ps(wr, sse2_locate_in_cube(s, step, scale, top, ir));
		_mm_storeu_ps(wg, sse2_locate_in_cube(s + 1, step, scale, top, ig));
		_mm_storeu_ps(wb, sse2_locate_in_cube(s + 2, step, scale, top, ib));

		__m128i channels[4];
		for (size_t k = 0; k < 4; ++k)
		{
			const uint16_t* const c = cube + ((size_t)ib[k] * step_b + (size_t)ig[k] * step_g + (size_t)ir[k] * 4);
			const __m128 r = _mm_set1_ps(wr[k]);
			const __m128 g = _mm_set1_ps(wg[k]);
			const __m128 x00 = sse2_lerp(sse2_cube_sample(c), sse2_cube_sample(c + 4), r);
			const __m128 x10 = sse2_lerp(sse2_cube_sample(c + step_g), sse2_cube_sample(c + step_g + 4), r);
			const __m128 x01 = sse2_lerp(sse2_cube_sample(c + step_b), sse2_cube_sample(c + step_b + 4), r);
			const __m128 x11 = sse2_lerp(sse2_cube_sample(c + step_b + step_g),
			                             sse2_cube_sample(c + step_b + step_g + 4), r);
			const __m128 v = sse2_lerp(sse2_lerp(x00, x10, g), sse2_lerp(x01, x11, g), _mm_set1_ps(wb[k]));
			channels[k] = _mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(v, to_byte), half));
		}

		// RGBA bytes a pixel, turned to BGR with an opaque fourth.
		const __m128i bytes = _mm_packus_epi16(_mm_packs_epi32(channels[0], channels[1]),
		                                       _mm_packs_epi32(channels[2], channels[3]));
		const __m128i red_blue = _mm_and_si128(bytes, _mm_set1_epi32(0x00ff00ff));
		const __m128i green = _mm_and_si128(bytes, _mm_set1_epi32(0x0000ff00));
		const __m128i blue_red = _mm_shufflelo_epi16(_mm_shufflehi_epi16(red_blue, 0xb1), 0xb1);
		sse2_store(dst + q * 4, _mm_or_si128(_mm_or_si128(blue_red, green), _mm_set1_epi32((int32_t)0xff000000u)));
	}

	const size_t done = quads * 4;
	if (done < count)
	{
		draw_kernels_plain()->tone_map_row(ld_slice_u32_make(dst + done, count - done),
		                                   ld_view_u16_make(rgb + done * step, (count - done) * step), step,
		                                   ld_view_u16_make(cube, (size_t)size * (size_t)size * (size_t)size * 4),
		                                   size);
	}
}

// The weighted sum of two pixels' channels, in sixteen bits: each word takes a's weight and b's, rounded, then a shift.
static __m128i sse2_interpolate_words(const __m128i a, const __m128i b, const __m128i a_weight, const __m128i b_weight)
{
	const __m128i sum = _mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(a, a_weight), _mm_mullo_epi16(b, b_weight)),
	                                  _mm_set1_epi16(128));
	return _mm_srli_epi16(sum, 8);
}

static void sse2_interpolate_n(uint32_t* restrict destination, const uint32_t* first, const uint32_t* second,
                               size_t count, uint32_t fraction)
{
	LD_CHECK(fraction <= 256);
	const __m128i zero = _mm_setzero_si128();
	const __m128i second_weight = _mm_set1_epi16((int16_t)fraction);
	const __m128i first_weight = _mm_set1_epi16((int16_t)(256 - fraction));
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		const __m128i f = sse2_load(first + i);
		const __m128i s = sse2_load(second + i);
		const __m128i lo = sse2_interpolate_words(_mm_unpacklo_epi8(f, zero), _mm_unpacklo_epi8(s, zero), first_weight,
		                                          second_weight);
		const __m128i hi = sse2_interpolate_words(_mm_unpackhi_epi8(f, zero), _mm_unpackhi_epi8(s, zero), first_weight,
		                                          second_weight);
		sse2_store(destination + i, _mm_packus_epi16(lo, hi));
	}

	if (i < count)
	{
		draw_kernels_plain()->interpolate(ld_slice_u32_make(destination + i, count - i),
		                                  ld_view_u32_make(first + i, count - i),
		                                  ld_view_u32_make(second + i, count - i), fraction);
	}
}

// x / 255 for every sum a blend makes, which is at most 65152: exact on that range.
static __m128i sse2_divide_by_255(const __m128i value)
{
	return _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(value, _mm_set1_epi16(1)), _mm_srli_epi16(value, 8)), 8);
}

static void sse2_blend_constant_n(uint32_t* restrict pixels, size_t count, uint32_t foreground)
{
	const uint32_t alpha = foreground >> 24;
	if (alpha == 0)
	{
		return;
	}

	const __m128i zero = _mm_setzero_si128();
	const __m128i alpha_words = _mm_set1_epi16((int16_t)alpha);
	const __m128i inverse = _mm_set1_epi16((int16_t)(255 - alpha));
	const __m128i rounding = _mm_set1_epi16(127);
	const __m128i foreground_words = _mm_setr_epi16((int16_t)(foreground >> 16 & 0xffu),
	                                                (int16_t)(foreground >> 8 & 0xffu), (int16_t)(foreground & 0xffu),
	                                                255, (int16_t)(foreground >> 16 & 0xffu),
	                                                (int16_t)(foreground >> 8 & 0xffu), (int16_t)(foreground & 0xffu),
	                                                255);
	const __m128i opaque = _mm_set1_epi32((int32_t)0xff000000u);
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		const __m128i bg = sse2_load(pixels + i);
		const __m128i lo = sse2_divide_by_255(
			_mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(bg, zero), inverse),
		                                _mm_mullo_epi16(foreground_words, alpha_words)),
		                  rounding));
		const __m128i hi = sse2_divide_by_255(
			_mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(bg, zero), inverse),
		                                _mm_mullo_epi16(foreground_words, alpha_words)),
		                  rounding));
		sse2_store(pixels + i, _mm_or_si128(_mm_packus_epi16(lo, hi), opaque));
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_constant(ld_slice_u32_make(pixels + i, count - i), foreground);
	}
}

// ---- Over a translucent canvas: four pixels' channels a vector each, in float ----------------------------------------

// Four lanes of draw_to_byte: v times 255, and a half, held to 0 to 255 - max takes a NaN to 0 - and truncated.
static __m128i sse2_to_byte(const __m128 v)
{
	const __m128 x = _mm_add_ps(_mm_mul_ps(v, _mm_set1_ps(255.0f)), _mm_set1_ps(0.5f));
	return _mm_cvttps_epi32(_mm_min_ps(_mm_max_ps(x, _mm_setzero_ps()), _mm_set1_ps(255.0f)));
}

static __m128 sse2_channel(const __m128i pixels, const int shift)
{
	return _mm_cvtepi32_ps(_mm_and_si128(_mm_srli_epi32(pixels, shift), _mm_set1_epi32(0xff)));
}

// Four pixels of the plain set's plain_over: each lane the same float operations in the same order.
static __m128i sse2_over4(const __m128i d, const __m128 sb, const __m128 sg, const __m128 sr, const __m128 sa,
                          const __m128i whole, const bool bytes)
{
	const __m128 k255 = _mm_set1_ps(255.0f);
	const __m128 da = _mm_div_ps(_mm_cvtepi32_ps(_mm_srli_epi32(d, 24)), k255);
	const __m128 inv = _mm_mul_ps(da, _mm_sub_ps(_mm_set1_ps(1.0f), sa));
	const __m128 out_a = _mm_add_ps(sa, inv);
	__m128 db = sse2_channel(d, 0);
	__m128 dg = sse2_channel(d, 8);
	__m128 dr = sse2_channel(d, 16);
	if (!bytes)
	{
		db = _mm_div_ps(db, k255);
		dg = _mm_div_ps(dg, k255);
		dr = _mm_div_ps(dr, k255);
	}
	__m128 b = _mm_div_ps(_mm_add_ps(_mm_mul_ps(sb, sa), _mm_mul_ps(db, inv)), out_a);
	__m128 g = _mm_div_ps(_mm_add_ps(_mm_mul_ps(sg, sa), _mm_mul_ps(dg, inv)), out_a);
	__m128 r = _mm_div_ps(_mm_add_ps(_mm_mul_ps(sr, sa), _mm_mul_ps(dr, inv)), out_a);
	if (bytes)
	{
		b = _mm_div_ps(b, k255);
		g = _mm_div_ps(g, k255);
		r = _mm_div_ps(r, k255);
	}
	__m128i blended = _mm_or_si128(_mm_or_si128(sse2_to_byte(b), _mm_slli_epi32(sse2_to_byte(g), 8)),
	                               _mm_or_si128(_mm_slli_epi32(sse2_to_byte(r), 16),
	                                            _mm_slli_epi32(sse2_to_byte(out_a), 24)));
	blended = _mm_andnot_si128(_mm_castps_si128(_mm_cmple_ps(out_a, _mm_set1_ps(0.0001f))), blended);
	const __m128i full = _mm_castps_si128(_mm_cmpge_ps(sa, _mm_set1_ps(1.0f)));
	const __m128i some = _mm_castps_si128(_mm_cmpgt_ps(sa, _mm_setzero_ps()));
	return sse2_select(some, sse2_select(full, whole, blended), d);
}

static bool sse2_none_over(const __m128 sa)
{
	return _mm_movemask_ps(_mm_cmpgt_ps(sa, _mm_setzero_ps())) == 0;
}

static void sse2_over_colour_n(uint32_t* restrict dst, const uint8_t* restrict coverage, size_t count,
                               const draw_color* restrict c)
{
	const uint32_t whole_pixel = (uint32_t)draw_to_byte(c->b) | (uint32_t)draw_to_byte(c->g) << 8 |
	                             (uint32_t)draw_to_byte(c->r) << 16 | 0xff000000u;
	const __m128i whole = _mm_set1_epi32((int32_t)whole_pixel);
	const __m128 cb = _mm_set1_ps(c->b);
	const __m128 cg = _mm_set1_ps(c->g);
	const __m128 cr = _mm_set1_ps(c->r);
	const __m128 ca = _mm_set1_ps(c->a);
	const __m128i zero = _mm_setzero_si128();
	size_t i = 0;
	for (; i + 4 <= count; i += 4)
	{
		__m128 sa = ca;
		if (coverage != NULL)
		{
			const __m128i m = _mm_unpacklo_epi16(_mm_unpacklo_epi8(sse2_load32(coverage + i), zero), zero);
			sa = _mm_mul_ps(ca, _mm_div_ps(_mm_cvtepi32_ps(m), _mm_set1_ps(255.0f)));
		}
		if (sse2_none_over(sa))
		{
			continue;
		}
		sse2_store(dst + i, sse2_over4(sse2_load(dst + i), cb, cg, cr, sa, whole, false));
	}
	if (i < count)
	{
		draw_kernels_plain()->over_colour(ld_slice_u32_make(dst + i, count - i),
		                                  coverage != NULL ? ld_view_u8_make(coverage + i, count - i)
		                                                   : ld_view_u8_make(NULL, 0),
		                                  c);
	}
}

static void sse2_over_image_n(uint32_t* restrict dst, const uint32_t* restrict src, size_t count, float a,
                              bool has_alpha)
{
	const __m128 av = _mm_set1_ps(a);
	const __m128i opaque = _mm_set1_epi32((int32_t)0xff000000u);
	size_t i = 0;
	for (; i + 4 <= count; i += 4)
	{
		const __m128i s = sse2_load(src + i);
		const __m128 sa = has_alpha
		                      ? _mm_mul_ps(_mm_div_ps(_mm_cvtepi32_ps(_mm_srli_epi32(s, 24)), _mm_set1_ps(255.0f)), av)
		                      : av;
		if (sse2_none_over(sa))
		{
			continue;
		}
		sse2_store(dst + i, sse2_over4(sse2_load(dst + i), sse2_channel(s, 0), sse2_channel(s, 8), sse2_channel(s, 16),
		                               sa, _mm_or_si128(s, opaque), true));
	}
	if (i < count)
	{
		draw_kernels_plain()->over_image(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i), a,
		                                 has_alpha);
	}
}

static void sse2_over_pixels_n(uint32_t* restrict dst, const uint32_t* restrict src, const uint16_t* restrict alpha,
                               size_t count)
{
	const __m128i opaque = _mm_set1_epi32((int32_t)0xff000000u);
	size_t i = 0;
	for (; i + 4 <= count; i += 4)
	{
		const __m128i a4 = _mm_unpacklo_epi16(_mm_loadl_epi64((const __m128i*)(const void*)(alpha + i)),
		                                      _mm_setzero_si128());
		const __m128 sa = _mm_div_ps(_mm_cvtepi32_ps(a4), _mm_set1_ps((float)DRAW_ALPHA_ONE));
		if (sse2_none_over(sa))
		{
			continue;
		}
		const __m128i s = sse2_load(src + i);
		sse2_store(dst + i, sse2_over4(sse2_load(dst + i), sse2_channel(s, 0), sse2_channel(s, 8), sse2_channel(s, 16),
		                               sa, _mm_or_si128(s, opaque), true));
	}
	if (i < count)
	{
		draw_kernels_plain()->over_pixels(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i),
		                                  ld_view_u16_make(alpha + i, count - i));
	}
}

// The table's kernels: each takes its rows as slices and views, checks they hold what it reads and writes, and runs the
// set's own loop over them.

static void sse2_blend_solid(dd_slice_u32 dst, const draw_solid* c, uint32_t a)
{
	sse2_blend_solid_n(dst.p, dst.len, c, a);
}

static void sse2_blend_mask(dd_slice_u32 dst, dd_view_u8 coverage, const draw_solid* c)
{
	LD_CHECK(coverage.len >= dst.len);
	sse2_blend_mask_n(dst.p, coverage.p, dst.len, c);
}

static void sse2_blend_mask_rect(dd_slice_u8 dst, ptrdiff_t dst_stride, dd_view_u8 coverage, ptrdiff_t coverage_stride,
                                 size_t count, size_t rows, const draw_solid* c)
{
	draw_kernels_check_rect(dst.len, dst_stride, coverage.len, coverage_stride, count, rows);
	sse2_blend_mask_rect_n(dst.p, dst_stride, coverage.p, coverage_stride, count, rows, c);
}

static void sse2_blend_alpha(dd_slice_u32 dst, dd_view_u16 alpha, const draw_solid* c)
{
	LD_CHECK(alpha.len >= dst.len);
	sse2_blend_alpha_n(dst.p, alpha.p, dst.len, c);
}

static void sse2_blend_pixels(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha)
{
	LD_CHECK(src.len >= dst.len && alpha.len >= dst.len);
	sse2_blend_pixels_n(dst.p, src.p, alpha.p, dst.len);
}

static void sse2_blend_image(dd_slice_u32 dst, dd_view_u32 src, uint32_t a, bool has_alpha)
{
	LD_CHECK(src.len >= dst.len);
	sse2_blend_image_n(dst.p, src.p, dst.len, a, has_alpha);
}

static void sse2_filter_row(dd_slice_f32 out, dd_view_u8 row, dd_view_i32 offsets, dd_view_f32 weights, int32_t taps)
{
	draw_kernels_check_filter_row(out.len, offsets, weights.len, row.len, taps);
	sse2_filter_row_n(out.p, row.p, row.len, offsets.p, weights.p, taps, out.len / 4);
}

static void sse2_filter_column(dd_slice_u32 out, dd_slice_u16 alpha, draw_kernel_rows rows, dd_view_f32 weights,
                               float scale, bool has_alpha)
{
	LD_CHECK(rows.len == weights.len && rows.len <= 4 && (alpha.p == NULL || alpha.len >= out.len));
	sse2_filter_column_n(out.p, alpha.p, rows.p, weights.p, (int32_t)rows.len, out.len, scale, has_alpha);
}

static void sse2_nv12_row(dd_slice_u32 dst, dd_view_u8 luma, dd_view_f32 chroma, const float* matrix, float norm)
{
	LD_CHECK(luma.len >= dst.len && chroma.len / 2 >= dst.len);
	sse2_nv12_row_n(dst.p, luma.p, chroma.p, dst.len, matrix, norm);
}

static void sse2_p010_row(dd_slice_u32 dst, dd_view_u16 luma, dd_view_f32 chroma, const float* matrix, float norm)
{
	LD_CHECK(luma.len >= dst.len && chroma.len / 2 >= dst.len);
	sse2_p010_row_n(dst.p, luma.p, chroma.p, dst.len, matrix, norm);
}

static void sse2_tone_map_row(dd_slice_u32 dst, dd_view_u16 rgb, size_t step, dd_view_u16 cube, int32_t size)
{
	draw_kernels_check_tone_map(dst.len, rgb.len, step, cube.len, size);
	sse2_tone_map_row_n(dst.p, rgb.p, step, cube.p, size, dst.len);
}

static void sse2_interpolate(dd_slice_u32 destination, dd_view_u32 first, dd_view_u32 second, uint32_t fraction)
{
	LD_CHECK(first.len >= destination.len && second.len >= destination.len);
	sse2_interpolate_n(destination.p, first.p, second.p, destination.len, fraction);
}

static void sse2_blend_constant(dd_slice_u32 pixels, uint32_t foreground)
{
	sse2_blend_constant_n(pixels.p, pixels.len, foreground);
}

static void sse2_over_colour(dd_slice_u32 dst, dd_view_u8 coverage, const draw_color* c)
{
	LD_CHECK(coverage.p == NULL || coverage.len >= dst.len);
	sse2_over_colour_n(dst.p, coverage.p, dst.len, c);
}

static void sse2_over_image(dd_slice_u32 dst, dd_view_u32 src, float a, bool has_alpha)
{
	LD_CHECK(src.len >= dst.len);
	sse2_over_image_n(dst.p, src.p, dst.len, a, has_alpha);
}

static void sse2_over_pixels(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha)
{
	LD_CHECK(src.len >= dst.len && alpha.len >= dst.len);
	sse2_over_pixels_n(dst.p, src.p, alpha.p, dst.len);
}

static const draw_kernels sse2_kernels = {
	.name = "SSE2",
	.blend_solid = sse2_blend_solid,
	.blend_mask = sse2_blend_mask,
	.blend_mask_rect = sse2_blend_mask_rect,
	.blend_alpha = sse2_blend_alpha,
	.blend_pixels = sse2_blend_pixels,
	.blend_image = sse2_blend_image,
	.filter_row = sse2_filter_row,
	.filter_column = sse2_filter_column,
	.nv12_row = sse2_nv12_row,
	.p010_row = sse2_p010_row,
	.tone_map_row = sse2_tone_map_row,
	.interpolate = sse2_interpolate,
	.blend_constant = sse2_blend_constant,
	.over_colour = sse2_over_colour,
	.over_image = sse2_over_image,
	.over_pixels = sse2_over_pixels,
};

const draw_kernels* draw_kernels_sse2(void)
{
	return &sse2_kernels;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the AVX2 pixel kernels, eight pixels a step, compiled for AVX2 alone and reached only once the processor
// says it has it. Each lane takes the plain set's arithmetic, so the bytes are the same; a remainder is the SSE2 set's.

#include "../kernels.h"

#include <immintrin.h>
#include <string.h>

typedef struct avx2_pair
{
	__m256i lo;
	__m256i hi;
} avx2_pair;

static __m256i avx2_load(const void* p)
{
	return _mm256_loadu_si256((const __m256i*)p);
}

static void avx2_store(void* p, const __m256i v)
{
	_mm256_storeu_si256((__m256i*)p, v);
}

static __m128i avx2_load32(const void* p)
{
	uint32_t v;
	memcpy(&v, p, sizeof v);
	return _mm_cvtsi32_si128((int32_t)v);
}

static __m256i avx2_select(const __m256i mask, const __m256i yes, const __m256i no)
{
	return _mm256_blendv_epi8(no, yes, mask);
}

// Channels of eight pixels in sixteen-bit lanes, blended towards s6 at a, which is below 32768.
static __m256i avx2_blend_lanes(const __m256i d, const __m256i s6, const __m256i a)
{
	const __m256i d6 = _mm256_slli_epi16(d, 6);
	const __m256i product = _mm256_mulhi_epi16(_mm256_slli_epi16(_mm256_sub_epi16(s6, d6), 1), a);
	return _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(d6, product), _mm256_set1_epi16(32)), 6);
}

// Eight pixels blended. The low halves of the two 128-bit lanes hold pixels 0, 1, 4 and 5, the high halves 2, 3, 6 and
// 7, as avx2_spread lays out the alphas; the result is in pixel order.
static __m256i avx2_blend_octet(const __m256i d, const __m256i s6_lo, const __m256i s6_hi, const __m256i a_lo,
                                const __m256i a_hi)
{
	const __m256i zero = _mm256_setzero_si256();
	const __m256i lo = avx2_blend_lanes(_mm256_unpacklo_epi8(d, zero), s6_lo, a_lo);
	const __m256i hi = avx2_blend_lanes(_mm256_unpackhi_epi8(d, zero), s6_hi, a_hi);
	return _mm256_or_si256(_mm256_packus_epi16(lo, hi), _mm256_set1_epi32((int32_t)0xff000000u));
}

// Eight sixteen-bit alphas, in pixel order, spread across their pixels' lanes in the layout avx2_blend_octet takes.
static avx2_pair avx2_spread(const __m128i a8)
{
	const __m128i first = _mm_unpacklo_epi16(a8, a8);
	const __m128i second = _mm_unpackhi_epi16(a8, a8);
	avx2_pair p;
	p.lo = _mm256_setr_m128i(_mm_unpacklo_epi32(first, first), _mm_unpacklo_epi32(second, second));
	p.hi = _mm256_setr_m128i(_mm_unpackhi_epi32(first, first), _mm_unpackhi_epi32(second, second));
	return p;
}

// Eight sixteen-bit flags, in pixel order, as a 32-bit mask a pixel.
static __m256i avx2_pixel_mask(const __m128i flags)
{
	return _mm256_setr_m128i(_mm_unpacklo_epi16(flags, flags), _mm_unpackhi_epi16(flags, flags));
}

// Pixels whose alpha is zero keep the destination, alpha byte and all, as the plain set leaves them.
static __m256i avx2_keep_untouched(const __m256i d, const __m256i a_lo, const __m256i a_hi, const __m256i result)
{
	const __m256i zero = _mm256_setzero_si256();
	return avx2_select(_mm256_packs_epi16(_mm256_cmpeq_epi16(a_lo, zero), _mm256_cmpeq_epi16(a_hi, zero)), d, result);
}

static __m256i avx2_solid_lanes(const draw_solid* c)
{
	return _mm256_setr_epi16(c->b6, c->g6, c->r6, 0, c->b6, c->g6, c->r6, 0, c->b6, c->g6, c->r6, 0, c->b6, c->g6,
	                         c->r6, 0);
}

static void avx2_blend_solid_n(uint32_t* restrict dst, size_t count, const draw_solid* restrict c, uint32_t a)
{
	const __m256i s6 = avx2_solid_lanes(c);
	const __m256i av = _mm256_set1_epi16((int16_t)a);
	size_t i = 0;
	for (; i + 8 <= count; i += 8)
	{
		avx2_store(dst + i, avx2_blend_octet(avx2_load(dst + i), s6, s6, av, av));
	}
	if (i < count)
	{
		draw_kernels_sse2()->blend_solid(ld_slice_u32_make(dst + i, count - i), c, a);
	}
}

// Eight pixels under eight coverage bytes. A zero byte keeps its pixel, and a whole byte of an opaque colour replaces
// it.
static void avx2_mask_octet(uint8_t* restrict dst, const uint8_t* restrict coverage, const __m256i s6,
                            const __m128i alpha, const __m256i whole, const bool opaque)
{
	const __m128i zero = _mm_setzero_si128();
	const __m128i m = _mm_loadl_epi64((const __m128i*)(const void*)coverage);
	if ((_mm_movemask_epi8(_mm_cmpeq_epi8(m, zero)) & 0xff) == 0xff)
	{
		return;
	}
	if (opaque && (_mm_movemask_epi8(_mm_cmpeq_epi8(m, _mm_set1_epi8(-1))) & 0xff) == 0xff)
	{
		avx2_store(dst, whole);
		return;
	}

	const __m128i pairs = _mm_unpacklo_epi8(m, m);
	// Each pixel's coverage across its four bytes: zero coverage keeps the pixel, as the plain set keeps it.
	const __m256i each = _mm256_setr_m128i(_mm_unpacklo_epi16(pairs, pairs), _mm_unpackhi_epi16(pairs, pairs));
	const avx2_pair s = avx2_spread(_mm_mulhi_epu16(pairs, alpha));
	const __m256i d = avx2_load(dst);
	__m256i result = avx2_select(_mm256_cmpeq_epi8(each, _mm256_setzero_si256()), d,
	                             avx2_blend_octet(d, s6, s6, s.lo, s.hi));
	if (opaque)
	{
		result = avx2_select(_mm256_cmpeq_epi8(each, _mm256_set1_epi8(-1)), whole, result);
	}
	avx2_store(dst, result);
}

// A row of bytes under coverage: eight pixels a step, then the SSE2 set for the rest.
static void avx2_mask_row(uint8_t* restrict dst, const uint8_t* restrict coverage, size_t count,
                          const draw_solid* restrict c)
{
	const __m256i s6 = avx2_solid_lanes(c);
	const __m128i alpha = _mm_set1_epi16((int16_t)c->alpha);
	const __m256i whole = _mm256_set1_epi32((int32_t)c->pixel);
	const bool opaque = c->alpha == DRAW_ALPHA_ONE;
	size_t i = 0;

	for (; i + 8 <= count; i += 8)
	{
		avx2_mask_octet(dst + 4 * i, coverage + i, s6, alpha, whole, opaque);
	}
	if (i < count)
	{
		draw_kernels_sse2()->blend_mask_rect(ld_slice_u8_make(dst + 4 * i, 4 * (count - i)), 0,
		                                     ld_view_u8_make(coverage + i, count - i), 0, count - i, 1, c);
	}
}

static void avx2_blend_mask_n(uint32_t* restrict dst, const uint8_t* restrict coverage, size_t count,
                              const draw_solid* restrict c)
{
	avx2_mask_row((uint8_t*)dst, coverage, count, c);
}

static void avx2_blend_mask_rect_n(uint8_t* restrict dst, ptrdiff_t dst_stride, const uint8_t* restrict coverage,
                                   ptrdiff_t coverage_stride, size_t count, size_t rows, const draw_solid* restrict c)
{
	for (size_t y = 0; y < rows; ++y)
	{
		avx2_mask_row(dst + (ptrdiff_t)y * dst_stride, coverage + (ptrdiff_t)y * coverage_stride, count, c);
	}
}

static void avx2_blend_alpha_n(uint32_t* restrict dst, const uint16_t* restrict alpha, size_t count,
                               const draw_solid* restrict c)
{
	const __m256i s6 = avx2_solid_lanes(c);
	const __m256i whole = _mm256_set1_epi32((int32_t)c->pixel);
	size_t i = 0;

	for (; i + 8 <= count; i += 8)
	{
		const __m128i a8 = _mm_loadu_si128((const __m128i*)(const void*)(alpha + i));
		if (_mm_testz_si128(a8, a8))
		{
			continue;
		}

		const __m256i full = avx2_pixel_mask(_mm_cmpeq_epi16(a8, _mm_set1_epi16(INT16_MIN)));
		const avx2_pair s = avx2_spread(_mm_sub_epi16(a8, _mm_srli_epi16(a8, 15)));
		const __m256i d = avx2_load(dst + i);
		avx2_store(dst + i, avx2_select(full, whole,
		                                avx2_keep_untouched(d, s.lo, s.hi, avx2_blend_octet(d, s6, s6, s.lo, s.hi))));
	}

	if (i < count)
	{
		draw_kernels_sse2()->blend_alpha(ld_slice_u32_make(dst + i, count - i), ld_view_u16_make(alpha + i, count - i),
		                                 c);
	}
}

static void avx2_blend_pixels_n(uint32_t* restrict dst, const uint32_t* restrict src, const uint16_t* restrict alpha,
                                size_t count)
{
	const __m256i zero = _mm256_setzero_si256();
	const __m256i opaque = _mm256_set1_epi32((int32_t)0xff000000u);
	size_t i = 0;

	for (; i + 8 <= count; i += 8)
	{
		const __m128i a8 = _mm_loadu_si128((const __m128i*)(const void*)(alpha + i));
		if (_mm_testz_si128(a8, a8))
		{
			continue;
		}

		const __m256i full = avx2_pixel_mask(_mm_cmpeq_epi16(a8, _mm_set1_epi16(INT16_MIN)));
		const avx2_pair s_alpha = avx2_spread(_mm_sub_epi16(a8, _mm_srli_epi16(a8, 15)));
		const __m256i s = avx2_load(src + i);
		const __m256i s6_lo = _mm256_slli_epi16(_mm256_unpacklo_epi8(s, zero), 6);
		const __m256i s6_hi = _mm256_slli_epi16(_mm256_unpackhi_epi8(s, zero), 6);
		const __m256i d = avx2_load(dst + i);
		const __m256i blended = avx2_keep_untouched(d, s_alpha.lo, s_alpha.hi,
		                                            avx2_blend_octet(d, s6_lo, s6_hi, s_alpha.lo, s_alpha.hi));
		avx2_store(dst + i, avx2_select(full, _mm256_or_si256(s, opaque), blended));
	}

	if (i < count)
	{
		draw_kernels_sse2()->blend_pixels(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i),
		                                  ld_view_u16_make(alpha + i, count - i));
	}
}

static void avx2_blend_image_n(uint32_t* restrict dst, const uint32_t* restrict src, size_t count, uint32_t a,
                               bool has_alpha)
{
	const __m256i zero = _mm256_setzero_si256();
	const __m256i opaque = _mm256_set1_epi32((int32_t)0xff000000u);
	const __m256i av = _mm256_set1_epi16((int16_t)a);
	size_t i = 0;

	if (!has_alpha && a >= (uint32_t)DRAW_ALPHA_ONE)
	{
		for (; i + 8 <= count; i += 8)
		{
			avx2_store(dst + i, _mm256_or_si256(avx2_load(src + i), opaque));
		}
		if (i < count)
		{
			draw_kernels_sse2()->blend_image(ld_slice_u32_make(dst + i, count - i),
			                                 ld_view_u32_make(src + i, count - i), a, has_alpha);
		}
		return;
	}

	for (; i + 8 <= count; i += 8)
	{
		const __m256i s = avx2_load(src + i);
		const __m256i s6_lo = _mm256_slli_epi16(_mm256_unpacklo_epi8(s, zero), 6);
		const __m256i s6_hi = _mm256_slli_epi16(_mm256_unpackhi_epi8(s, zero), 6);

		if (!has_alpha)
		{
			avx2_store(dst + i, avx2_blend_octet(avx2_load(dst + i), s6_lo, s6_hi, av, av));
			continue;
		}

		// Each pixel's alpha byte doubled into sixteen bits across its four lanes, scaled by a.
		const __m256i doubled_lo = _mm256_unpacklo_epi8(s, s);
		const __m256i doubled_hi = _mm256_unpackhi_epi8(s, s);
		const __m256i lo = _mm256_mulhi_epu16(_mm256_shufflehi_epi16(_mm256_shufflelo_epi16(doubled_lo, 0xff), 0xff),
		                                      av);
		const __m256i hi = _mm256_mulhi_epu16(_mm256_shufflehi_epi16(_mm256_shufflelo_epi16(doubled_hi, 0xff), 0xff),
		                                      av);
		const __m256i d = avx2_load(dst + i);
		__m256i result = avx2_keep_untouched(d, lo, hi, avx2_blend_octet(d, s6_lo, s6_hi, lo, hi));

		if (a == (uint32_t)DRAW_ALPHA_ONE)
		{
			result = avx2_select(_mm256_cmpeq_epi32(_mm256_and_si256(s, opaque), opaque), s, result);
		}
		avx2_store(dst + i, result);
	}

	if (i < count)
	{
		draw_kernels_sse2()->blend_image(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i), a,
		                                 has_alpha);
	}
}

// The tap count is a constant at every call of the two- and four-tap kernels, so the loop over taps unrolls. The
// arithmetic and its order are the same at each tap count.
#if defined(_MSC_VER)
#define DRAW_AVX2_INLINE static __forceinline
#else
#define DRAW_AVX2_INLINE static inline __attribute__((always_inline))
#endif

// Two pixels' four bytes each, as eight floats: pixel i in the low half and pixel i + 1 in the high half.
DRAW_AVX2_INLINE void avx2_filter_row_taps(float* restrict out, const uint8_t* restrict row, size_t row_len,
                                           const int32_t* restrict offsets, const float* restrict weights, int32_t taps,
                                           size_t count)
{
	size_t i = 0;

	for (; i + 2 <= count; i += 2)
	{
		__m256 acc = _mm256_setzero_ps();
		for (int32_t t = 0; t < taps; ++t)
		{
			const size_t k0 = i * (size_t)taps + (size_t)t;
			const size_t k1 = (i + 1) * (size_t)taps + (size_t)t;
			const __m128i first = avx2_load32(row + offsets[k0]);
			const __m128i second = avx2_load32(row + offsets[k1]);
			const __m256 pixels = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_unpacklo_epi32(first, second)));
			const __m256 w = _mm256_setr_m128(_mm_set1_ps(weights[k0]), _mm_set1_ps(weights[k1]));
			acc = _mm256_add_ps(acc, _mm256_mul_ps(pixels, w));
		}
		_mm256_storeu_ps(out + i * 4, acc);
	}

	if (i < count)
	{
		draw_kernels_sse2()->filter_row(ld_slice_f32_make(out + i * 4, (count - i) * 4), ld_view_u8_make(row, row_len),
		                                ld_view_i32_make(offsets + i * (size_t)taps, (count - i) * (size_t)taps),
		                                ld_view_f32_make(weights + i * (size_t)taps, (count - i) * (size_t)taps), taps);
	}
}

static void avx2_filter_row_2(float* restrict out, const uint8_t* restrict row, size_t row_len,
                              const int32_t* restrict offsets, const float* restrict weights, size_t count)
{
	avx2_filter_row_taps(out, row, row_len, offsets, weights, 2, count);
}

static void avx2_filter_row_4(float* restrict out, const uint8_t* restrict row, size_t row_len,
                              const int32_t* restrict offsets, const float* restrict weights, size_t count)
{
	avx2_filter_row_taps(out, row, row_len, offsets, weights, 4, count);
}

static void avx2_filter_row_n(float* restrict out, const uint8_t* restrict row, size_t row_len,
                              const int32_t* restrict offsets, const float* restrict weights, int32_t taps,
                              size_t count)
{
	if (taps == 2)
	{
		avx2_filter_row_2(out, row, row_len, offsets, weights, count);
		return;
	}
	if (taps == 4)
	{
		avx2_filter_row_4(out, row, row_len, offsets, weights, count);
		return;
	}
	draw_kernels_sse2()->filter_row(ld_slice_f32_make(out, count * 4), ld_view_u8_make(row, row_len),
	                                ld_view_i32_make(offsets, count * (size_t)taps),
	                                ld_view_f32_make(weights, count * (size_t)taps), taps);
}

// One pixel from its four float channels: truncated and held as bytes, with alpha from the fourth when it is wanted.
static uint32_t avx2_column_pixel(const __m128 acc, uint16_t* alpha, size_t i, float scale, bool has_alpha)
{
	const __m128i ints = _mm_cvttps_epi32(acc);
	const __m128i words = _mm_packs_epi32(ints, ints);
	uint32_t pixel = (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(words, words));
	if (alpha != NULL)
	{
		alpha[i] = draw_kernel_filtered_alpha(_mm_cvtss_f32(_mm_shuffle_ps(acc, acc, _MM_SHUFFLE(3, 3, 3, 3))), scale,
		                                      has_alpha);
	}
	else
	{
		pixel |= 0xff000000u;
	}
	return pixel;
}

// The opaque column of two or four taps, four pixels a step, each pixel's channels summed in tap order.
DRAW_AVX2_INLINE void avx2_filter_column_opaque_taps(uint32_t* restrict out, const float* const* restrict rows,
                                                     const float* restrict weights, int32_t taps, size_t count)
{
	const __m256 zero = _mm256_setzero_ps();
	const __m256 top = _mm256_set1_ps(255.0f);
	const __m128i opaque_mask = _mm_set1_epi32((int32_t)0xff000000u);
	__m256 w[4];
	for (int32_t j = 0; j < taps; ++j)
	{
		w[j] = _mm256_set1_ps(weights[j]);
	}

	size_t i = 0;
	for (; i + 4 <= count; i += 4)
	{
		const size_t off0 = i * 4;
		const size_t off1 = off0 + 8;
		__m256 acc0 = _mm256_mul_ps(_mm256_loadu_ps(rows[0] + off0), w[0]);
		__m256 acc1 = _mm256_mul_ps(_mm256_loadu_ps(rows[0] + off1), w[0]);
		for (int32_t j = 1; j < taps; ++j)
		{
			acc0 = _mm256_add_ps(acc0, _mm256_mul_ps(_mm256_loadu_ps(rows[j] + off0), w[j]));
			acc1 = _mm256_add_ps(acc1, _mm256_mul_ps(_mm256_loadu_ps(rows[j] + off1), w[j]));
		}

		acc0 = _mm256_min_ps(_mm256_max_ps(acc0, zero), top);
		acc1 = _mm256_min_ps(_mm256_max_ps(acc1, zero), top);
		const __m256i i0 = _mm256_cvttps_epi32(acc0);
		const __m256i i1 = _mm256_cvttps_epi32(acc1);
		// _mm256_packs_epi32 packs within each 128-bit lane, leaving [p0, p2 | p1, p3]; the permute puts them in order.
		const __m256i words = _mm256_permute4x64_epi64(_mm256_packs_epi32(i0, i1), _MM_SHUFFLE(3, 1, 2, 0));
		const __m128i bytes = _mm_packus_epi16(_mm256_castsi256_si128(words), _mm256_extracti128_si256(words, 1));
		_mm_storeu_si128((__m128i*)(void*)(out + i), _mm_or_si128(bytes, opaque_mask));
	}

	const __m128 zero128 = _mm_setzero_ps();
	const __m128 top128 = _mm_set1_ps(255.0f);
	for (; i < count; ++i)
	{
		__m128 acc = _mm_mul_ps(_mm_loadu_ps(rows[0] + i * 4), _mm256_castps256_ps128(w[0]));
		for (int32_t j = 1; j < taps; ++j)
		{
			acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(rows[j] + i * 4), _mm256_castps256_ps128(w[j])));
		}
		acc = _mm_min_ps(_mm_max_ps(acc, zero128), top128);
		out[i] = avx2_column_pixel(acc, NULL, i, 0.0f, false);
	}
}

static void avx2_filter_column_opaque_2(uint32_t* restrict out, const float* const* restrict rows,
                                        const float* restrict weights, size_t count)
{
	avx2_filter_column_opaque_taps(out, rows, weights, 2, count);
}

static void avx2_filter_column_opaque_4(uint32_t* restrict out, const float* const* restrict rows,
                                        const float* restrict weights, size_t count)
{
	avx2_filter_column_opaque_taps(out, rows, weights, 4, count);
}

static void avx2_filter_column_n(uint32_t* restrict out, uint16_t* restrict alpha, const float* const* restrict rows,
                                 const float* restrict weights, int32_t taps, size_t count, float scale, bool has_alpha)
{
	if (alpha == NULL && taps == 2)
	{
		avx2_filter_column_opaque_2(out, rows, weights, count);
		return;
	}
	if (alpha == NULL && taps == 4)
	{
		avx2_filter_column_opaque_4(out, rows, weights, count);
		return;
	}

	const __m256 zero = _mm256_setzero_ps();
	const __m256 top = _mm256_set1_ps(255.0f);
	size_t i = 0;

	for (; i + 2 <= count; i += 2)
	{
		__m256 acc = _mm256_setzero_ps();
		for (int32_t j = 0; j < taps; ++j)
		{
			acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_loadu_ps(rows[j] + i * 4), _mm256_set1_ps(weights[j])));
		}

		acc = _mm256_min_ps(_mm256_max_ps(acc, zero), top);
		out[i] = avx2_column_pixel(_mm256_castps256_ps128(acc), alpha, i, scale, has_alpha);
		out[i + 1] = avx2_column_pixel(_mm256_extractf128_ps(acc, 1), alpha, i + 1, scale, has_alpha);
	}

	const __m128 zero128 = _mm_setzero_ps();
	const __m128 top128 = _mm_set1_ps(255.0f);
	for (; i < count; ++i)
	{
		__m128 acc = _mm_setzero_ps();
		for (int32_t j = 0; j < taps; ++j)
		{
			acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(rows[j] + i * 4), _mm_set1_ps(weights[j])));
		}
		acc = _mm_min_ps(_mm_max_ps(acc, zero128), top128);
		out[i] = avx2_column_pixel(acc, alpha, i, scale, has_alpha);
	}
}

// Four pixels' channels, each already truncated to an int, as opaque BGRA, saturating as the plain set clamps.
static __m128i avx2_pack_bgr(const __m128i b, const __m128i g, const __m128i r)
{
	const __m128i bytes = _mm_packus_epi16(_mm_packs_epi32(b, g), _mm_packs_epi32(r, _mm_set1_epi32(255)));
	const __m128i bg = _mm_unpacklo_epi8(bytes, _mm_srli_si128(bytes, 4));
	const __m128i ra = _mm_unpacklo_epi8(_mm_srli_si128(bytes, 8), _mm_srli_si128(bytes, 12));
	return _mm_unpacklo_epi16(bg, ra);
}

// One channel of eight pixels: row m[0..3] of the matrix, rounded and held to a byte as the plain set holds it.
static __m256i avx2_yuv_channel(const __m256 y, const __m256 u, const __m256 v, const float* row)
{
	__m256 f = _mm256_mul_ps(_mm256_set1_ps(row[0]), y);
	f = _mm256_add_ps(f, _mm256_mul_ps(_mm256_set1_ps(row[1]), u));
	f = _mm256_add_ps(f, _mm256_mul_ps(_mm256_set1_ps(row[2]), v));
	f = _mm256_add_ps(f, _mm256_set1_ps(row[3]));
	const __m256 scaled = _mm256_add_ps(_mm256_mul_ps(f, _mm256_set1_ps(255.0f)), _mm256_set1_ps(0.5f));
	return _mm256_cvttps_epi32(_mm256_min_ps(_mm256_max_ps(scaled, _mm256_setzero_ps()), _mm256_set1_ps(255.0f)));
}

// Eight pixels from their luma, in floats, and their eight u and v pairs; stores them in pixel order.
static void avx2_convert_yuv8(uint32_t* dst, const __m256 y, const float* chroma, const float* m)
{
	const __m256 lo = _mm256_loadu_ps(chroma);
	const __m256 hi = _mm256_loadu_ps(chroma + 8);
	// Within each lane the shuffle takes pixels 0, 1, 4, 5 then 2, 3, 6, 7; the permute puts the pairs in order.
	const __m256 u = _mm256_castpd_ps(
		_mm256_permute4x64_pd(_mm256_castps_pd(_mm256_shuffle_ps(lo, hi, _MM_SHUFFLE(2, 0, 2, 0))), 0xd8));
	const __m256 v = _mm256_castpd_ps(
		_mm256_permute4x64_pd(_mm256_castps_pd(_mm256_shuffle_ps(lo, hi, _MM_SHUFFLE(3, 1, 3, 1))), 0xd8));
	const __m256i b = avx2_yuv_channel(y, u, v, m + 8);
	const __m256i g = avx2_yuv_channel(y, u, v, m + 4);
	const __m256i r = avx2_yuv_channel(y, u, v, m + 0);
	_mm_storeu_si128((__m128i*)(void*)dst,
	                 avx2_pack_bgr(_mm256_castsi256_si128(b), _mm256_castsi256_si128(g), _mm256_castsi256_si128(r)));
	_mm_storeu_si128((__m128i*)(void*)(dst + 4),
	                 avx2_pack_bgr(_mm256_extracti128_si256(b, 1), _mm256_extracti128_si256(g, 1),
	                               _mm256_extracti128_si256(r, 1)));
}

static void avx2_nv12_row_n(uint32_t* restrict dst, const uint8_t* restrict luma, const float* restrict chroma,
                            size_t count, const float* restrict m, float norm)
{
	const __m256 n = _mm256_set1_ps(norm);
	const size_t octets = count / 8;

	for (size_t o = 0; o < octets; ++o)
	{
		const size_t x = o * 8;
		const __m256 y = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(
										   _mm_loadl_epi64((const __m128i*)(const void*)(luma + x)))),
		                               n);
		avx2_convert_yuv8(dst + x, y, chroma + x * 2, m);
	}

	const size_t done = octets * 8;
	if (done < count)
	{
		draw_kernels_sse2()->nv12_row(ld_slice_u32_make(dst + done, count - done),
		                              ld_view_u8_make(luma + done, count - done),
		                              ld_view_f32_make(chroma + done * 2, (count - done) * 2), m, norm);
	}
}

static void avx2_p010_row_n(uint32_t* restrict dst, const uint16_t* restrict luma, const float* restrict chroma,
                            size_t count, const float* restrict m, float norm)
{
	const __m256 n = _mm256_set1_ps(norm);
	const size_t octets = count / 8;

	for (size_t o = 0; o < octets; ++o)
	{
		const size_t x = o * 8;
		const __m256 y = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(
										   _mm_loadu_si128((const __m128i*)(const void*)(luma + x)))),
		                               n);
		avx2_convert_yuv8(dst + x, y, chroma + x * 2, m);
	}

	const size_t done = octets * 8;
	if (done < count)
	{
		draw_kernels_sse2()->p010_row(ld_slice_u32_make(dst + done, count - done),
		                              ld_view_u16_make(luma + done, count - done),
		                              ld_view_f32_make(chroma + done * 2, (count - done) * 2), m, norm);
	}
}

// The weighted sum of two pixels' channels, in sixteen bits, rounded and shifted down.
static __m256i avx2_interpolate_words(const __m256i a, const __m256i b, const __m256i a_weight, const __m256i b_weight)
{
	const __m256i sum = _mm256_add_epi16(_mm256_add_epi16(_mm256_mullo_epi16(a, a_weight),
	                                                      _mm256_mullo_epi16(b, b_weight)),
	                                     _mm256_set1_epi16(128));
	return _mm256_srli_epi16(sum, 8);
}

static void avx2_interpolate_n(uint32_t* restrict destination, const uint32_t* first, const uint32_t* second,
                               size_t count, uint32_t fraction)
{
	LD_CHECK(fraction <= 256);
	const __m256i zero = _mm256_setzero_si256();
	const __m256i second_weight = _mm256_set1_epi16((int16_t)fraction);
	const __m256i first_weight = _mm256_set1_epi16((int16_t)(256 - fraction));
	size_t i = 0;

	for (; i + 8 <= count; i += 8)
	{
		const __m256i f = avx2_load(first + i);
		const __m256i s = avx2_load(second + i);
		const __m256i lo = avx2_interpolate_words(_mm256_unpacklo_epi8(f, zero), _mm256_unpacklo_epi8(s, zero),
		                                          first_weight, second_weight);
		const __m256i hi = avx2_interpolate_words(_mm256_unpackhi_epi8(f, zero), _mm256_unpackhi_epi8(s, zero),
		                                          first_weight, second_weight);
		avx2_store(destination + i, _mm256_packus_epi16(lo, hi));
	}

	if (i < count)
	{
		draw_kernels_sse2()->interpolate(ld_slice_u32_make(destination + i, count - i),
		                                 ld_view_u32_make(first + i, count - i),
		                                 ld_view_u32_make(second + i, count - i), fraction);
	}
}

// x / 255 for every sum a blend makes, which is at most 65152: exact on that range.
static __m256i avx2_divide_by_255(const __m256i value)
{
	return _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(value, _mm256_set1_epi16(1)),
	                                          _mm256_srli_epi16(value, 8)),
	                         8);
}

static void avx2_blend_constant_n(uint32_t* restrict pixels, size_t count, uint32_t foreground)
{
	const uint32_t alpha = foreground >> 24;
	if (alpha == 0)
	{
		return;
	}

	const __m256i zero = _mm256_setzero_si256();
	const __m256i alpha_words = _mm256_set1_epi16((int16_t)alpha);
	const __m256i inverse = _mm256_set1_epi16((int16_t)(255 - alpha));
	const __m256i rounding = _mm256_set1_epi16(127);
	const __m256i foreground_words = _mm256_setr_epi16(
		(int16_t)(foreground >> 16 & 0xffu), (int16_t)(foreground >> 8 & 0xffu), (int16_t)(foreground & 0xffu), 255,
		(int16_t)(foreground >> 16 & 0xffu), (int16_t)(foreground >> 8 & 0xffu), (int16_t)(foreground & 0xffu), 255,
		(int16_t)(foreground >> 16 & 0xffu), (int16_t)(foreground >> 8 & 0xffu), (int16_t)(foreground & 0xffu), 255,
		(int16_t)(foreground >> 16 & 0xffu), (int16_t)(foreground >> 8 & 0xffu), (int16_t)(foreground & 0xffu), 255);
	const __m256i opaque = _mm256_set1_epi32((int32_t)0xff000000u);
	size_t i = 0;

	for (; i + 8 <= count; i += 8)
	{
		const __m256i bg = avx2_load(pixels + i);
		const __m256i lo = avx2_divide_by_255(
			_mm256_add_epi16(_mm256_add_epi16(_mm256_mullo_epi16(_mm256_unpacklo_epi8(bg, zero), inverse),
		                                      _mm256_mullo_epi16(foreground_words, alpha_words)),
		                     rounding));
		const __m256i hi = avx2_divide_by_255(
			_mm256_add_epi16(_mm256_add_epi16(_mm256_mullo_epi16(_mm256_unpackhi_epi8(bg, zero), inverse),
		                                      _mm256_mullo_epi16(foreground_words, alpha_words)),
		                     rounding));
		avx2_store(pixels + i, _mm256_or_si256(_mm256_packus_epi16(lo, hi), opaque));
	}

	if (i < count)
	{
		draw_kernels_sse2()->blend_constant(ld_slice_u32_make(pixels + i, count - i), foreground);
	}
}

// ---- Over a translucent canvas: eight pixels' channels a vector each, in float ---------------------------------------

// Eight lanes of draw_to_byte: v times 255, and a half, held to 0 to 255 - max takes a NaN to 0 - and truncated.
static __m256i avx2_to_byte(const __m256 v)
{
	const __m256 x = _mm256_add_ps(_mm256_mul_ps(v, _mm256_set1_ps(255.0f)), _mm256_set1_ps(0.5f));
	return _mm256_cvttps_epi32(_mm256_min_ps(_mm256_max_ps(x, _mm256_setzero_ps()), _mm256_set1_ps(255.0f)));
}

static __m256 avx2_channel(const __m256i pixels, const int shift)
{
	return _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(pixels, shift), _mm256_set1_epi32(0xff)));
}

// Eight pixels of the plain set's plain_over: each lane the same float operations in the same order.
static __m256i avx2_over8(const __m256i d, const __m256 sb, const __m256 sg, const __m256 sr, const __m256 sa,
                          const __m256i whole, const bool bytes)
{
	const __m256 k255 = _mm256_set1_ps(255.0f);
	const __m256 da = _mm256_div_ps(_mm256_cvtepi32_ps(_mm256_srli_epi32(d, 24)), k255);
	const __m256 inv = _mm256_mul_ps(da, _mm256_sub_ps(_mm256_set1_ps(1.0f), sa));
	const __m256 out_a = _mm256_add_ps(sa, inv);
	__m256 db = avx2_channel(d, 0);
	__m256 dg = avx2_channel(d, 8);
	__m256 dr = avx2_channel(d, 16);
	if (!bytes)
	{
		db = _mm256_div_ps(db, k255);
		dg = _mm256_div_ps(dg, k255);
		dr = _mm256_div_ps(dr, k255);
	}
	__m256 b = _mm256_div_ps(_mm256_add_ps(_mm256_mul_ps(sb, sa), _mm256_mul_ps(db, inv)), out_a);
	__m256 g = _mm256_div_ps(_mm256_add_ps(_mm256_mul_ps(sg, sa), _mm256_mul_ps(dg, inv)), out_a);
	__m256 r = _mm256_div_ps(_mm256_add_ps(_mm256_mul_ps(sr, sa), _mm256_mul_ps(dr, inv)), out_a);
	if (bytes)
	{
		b = _mm256_div_ps(b, k255);
		g = _mm256_div_ps(g, k255);
		r = _mm256_div_ps(r, k255);
	}
	__m256i blended = _mm256_or_si256(_mm256_or_si256(avx2_to_byte(b), _mm256_slli_epi32(avx2_to_byte(g), 8)),
	                                  _mm256_or_si256(_mm256_slli_epi32(avx2_to_byte(r), 16),
	                                                  _mm256_slli_epi32(avx2_to_byte(out_a), 24)));
	blended = _mm256_andnot_si256(_mm256_castps_si256(_mm256_cmp_ps(out_a, _mm256_set1_ps(0.0001f), _CMP_LE_OQ)),
	                              blended);
	const __m256i full = _mm256_castps_si256(_mm256_cmp_ps(sa, _mm256_set1_ps(1.0f), _CMP_GE_OQ));
	const __m256i some = _mm256_castps_si256(_mm256_cmp_ps(sa, _mm256_setzero_ps(), _CMP_GT_OQ));
	return avx2_select(some, avx2_select(full, whole, blended), d);
}

static bool avx2_none_over(const __m256 sa)
{
	return _mm256_movemask_ps(_mm256_cmp_ps(sa, _mm256_setzero_ps(), _CMP_GT_OQ)) == 0;
}

static void avx2_over_colour_n(uint32_t* restrict dst, const uint8_t* restrict coverage, size_t count,
                               const draw_color* restrict c)
{
	const uint32_t whole_pixel = (uint32_t)draw_to_byte(c->b) | (uint32_t)draw_to_byte(c->g) << 8 |
	                             (uint32_t)draw_to_byte(c->r) << 16 | 0xff000000u;
	const __m256i whole = _mm256_set1_epi32((int32_t)whole_pixel);
	const __m256 cb = _mm256_set1_ps(c->b);
	const __m256 cg = _mm256_set1_ps(c->g);
	const __m256 cr = _mm256_set1_ps(c->r);
	const __m256 ca = _mm256_set1_ps(c->a);
	size_t i = 0;
	for (; i + 8 <= count; i += 8)
	{
		__m256 sa = ca;
		if (coverage != NULL)
		{
			const __m256i m = _mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)(const void*)(coverage + i)));
			sa = _mm256_mul_ps(ca, _mm256_div_ps(_mm256_cvtepi32_ps(m), _mm256_set1_ps(255.0f)));
		}
		if (avx2_none_over(sa))
		{
			continue;
		}
		avx2_store(dst + i, avx2_over8(avx2_load(dst + i), cb, cg, cr, sa, whole, false));
	}
	if (i < count)
	{
		draw_kernels_plain()->over_colour(ld_slice_u32_make(dst + i, count - i),
		                                  coverage != NULL ? ld_view_u8_make(coverage + i, count - i)
		                                                   : ld_view_u8_make(NULL, 0),
		                                  c);
	}
}

static void avx2_over_image_n(uint32_t* restrict dst, const uint32_t* restrict src, size_t count, float a,
                              bool has_alpha)
{
	const __m256 av = _mm256_set1_ps(a);
	const __m256i opaque = _mm256_set1_epi32((int32_t)0xff000000u);
	size_t i = 0;
	for (; i + 8 <= count; i += 8)
	{
		const __m256i s = avx2_load(src + i);
		const __m256 sa = has_alpha ? _mm256_mul_ps(_mm256_div_ps(_mm256_cvtepi32_ps(_mm256_srli_epi32(s, 24)),
		                                                          _mm256_set1_ps(255.0f)),
		                                            av)
		                            : av;
		if (avx2_none_over(sa))
		{
			continue;
		}
		avx2_store(dst + i, avx2_over8(avx2_load(dst + i), avx2_channel(s, 0), avx2_channel(s, 8), avx2_channel(s, 16),
		                               sa, _mm256_or_si256(s, opaque), true));
	}
	if (i < count)
	{
		draw_kernels_plain()->over_image(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i), a,
		                                 has_alpha);
	}
}

static void avx2_over_pixels_n(uint32_t* restrict dst, const uint32_t* restrict src, const uint16_t* restrict alpha,
                               size_t count)
{
	const __m256i opaque = _mm256_set1_epi32((int32_t)0xff000000u);
	size_t i = 0;
	for (; i + 8 <= count; i += 8)
	{
		const __m256i a8 = _mm256_cvtepu16_epi32(_mm_loadu_si128((const __m128i*)(const void*)(alpha + i)));
		const __m256 sa = _mm256_div_ps(_mm256_cvtepi32_ps(a8), _mm256_set1_ps((float)DRAW_ALPHA_ONE));
		if (avx2_none_over(sa))
		{
			continue;
		}
		const __m256i s = avx2_load(src + i);
		avx2_store(dst + i, avx2_over8(avx2_load(dst + i), avx2_channel(s, 0), avx2_channel(s, 8), avx2_channel(s, 16),
		                               sa, _mm256_or_si256(s, opaque), true));
	}
	if (i < count)
	{
		draw_kernels_plain()->over_pixels(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i),
		                                  ld_view_u16_make(alpha + i, count - i));
	}
}

// The table's kernels: each takes its rows as slices and views, checks they hold what it reads and writes, and runs the
// set's own loop over them.

static void avx2_blend_solid(dd_slice_u32 dst, const draw_solid* c, uint32_t a)
{
	avx2_blend_solid_n(dst.p, dst.len, c, a);
}

static void avx2_blend_mask(dd_slice_u32 dst, dd_view_u8 coverage, const draw_solid* c)
{
	LD_CHECK(coverage.len >= dst.len);
	avx2_blend_mask_n(dst.p, coverage.p, dst.len, c);
}

static void avx2_blend_mask_rect(dd_slice_u8 dst, ptrdiff_t dst_stride, dd_view_u8 coverage, ptrdiff_t coverage_stride,
                                 size_t count, size_t rows, const draw_solid* c)
{
	draw_kernels_check_rect(dst.len, dst_stride, coverage.len, coverage_stride, count, rows);
	avx2_blend_mask_rect_n(dst.p, dst_stride, coverage.p, coverage_stride, count, rows, c);
}

static void avx2_blend_alpha(dd_slice_u32 dst, dd_view_u16 alpha, const draw_solid* c)
{
	LD_CHECK(alpha.len >= dst.len);
	avx2_blend_alpha_n(dst.p, alpha.p, dst.len, c);
}

static void avx2_blend_pixels(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha)
{
	LD_CHECK(src.len >= dst.len && alpha.len >= dst.len);
	avx2_blend_pixels_n(dst.p, src.p, alpha.p, dst.len);
}

static void avx2_blend_image(dd_slice_u32 dst, dd_view_u32 src, uint32_t a, bool has_alpha)
{
	LD_CHECK(src.len >= dst.len);
	avx2_blend_image_n(dst.p, src.p, dst.len, a, has_alpha);
}

static void avx2_filter_row(dd_slice_f32 out, dd_view_u8 row, dd_view_i32 offsets, dd_view_f32 weights, int32_t taps)
{
	draw_kernels_check_filter_row(out.len, offsets, weights.len, row.len, taps);
	avx2_filter_row_n(out.p, row.p, row.len, offsets.p, weights.p, taps, out.len / 4);
}

static void avx2_filter_column(dd_slice_u32 out, dd_slice_u16 alpha, draw_kernel_rows rows, dd_view_f32 weights,
                               float scale, bool has_alpha)
{
	LD_CHECK(rows.len == weights.len && rows.len <= 4 && (alpha.p == NULL || alpha.len >= out.len));
	avx2_filter_column_n(out.p, alpha.p, rows.p, weights.p, (int32_t)rows.len, out.len, scale, has_alpha);
}

static void avx2_nv12_row(dd_slice_u32 dst, dd_view_u8 luma, dd_view_f32 chroma, const float* matrix, float norm)
{
	LD_CHECK(luma.len >= dst.len && chroma.len / 2 >= dst.len);
	avx2_nv12_row_n(dst.p, luma.p, chroma.p, dst.len, matrix, norm);
}

static void avx2_p010_row(dd_slice_u32 dst, dd_view_u16 luma, dd_view_f32 chroma, const float* matrix, float norm)
{
	LD_CHECK(luma.len >= dst.len && chroma.len / 2 >= dst.len);
	avx2_p010_row_n(dst.p, luma.p, chroma.p, dst.len, matrix, norm);
}

static void avx2_interpolate(dd_slice_u32 destination, dd_view_u32 first, dd_view_u32 second, uint32_t fraction)
{
	LD_CHECK(first.len >= destination.len && second.len >= destination.len);
	avx2_interpolate_n(destination.p, first.p, second.p, destination.len, fraction);
}

static void avx2_blend_constant(dd_slice_u32 pixels, uint32_t foreground)
{
	avx2_blend_constant_n(pixels.p, pixels.len, foreground);
}

static void avx2_over_colour(dd_slice_u32 dst, dd_view_u8 coverage, const draw_color* c)
{
	LD_CHECK(coverage.p == NULL || coverage.len >= dst.len);
	avx2_over_colour_n(dst.p, coverage.p, dst.len, c);
}

static void avx2_over_image(dd_slice_u32 dst, dd_view_u32 src, float a, bool has_alpha)
{
	LD_CHECK(src.len >= dst.len);
	avx2_over_image_n(dst.p, src.p, dst.len, a, has_alpha);
}

static void avx2_over_pixels(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha)
{
	LD_CHECK(src.len >= dst.len && alpha.len >= dst.len);
	avx2_over_pixels_n(dst.p, src.p, alpha.p, dst.len);
}

// A cell of the cube is gathered pixel by pixel, which the wider vector does not speed, so this is the SSE2 form.
static void avx2_tone_map_row(dd_slice_u32 dst, dd_view_u16 rgb, size_t step, dd_view_u16 cube, int32_t size)
{
	draw_kernels_sse2()->tone_map_row(dst, rgb, step, cube, size);
}

static const draw_kernels avx2_kernels = {
	.name = "AVX2",
	.blend_solid = avx2_blend_solid,
	.blend_mask = avx2_blend_mask,
	.blend_mask_rect = avx2_blend_mask_rect,
	.blend_alpha = avx2_blend_alpha,
	.blend_pixels = avx2_blend_pixels,
	.blend_image = avx2_blend_image,
	.filter_row = avx2_filter_row,
	.filter_column = avx2_filter_column,
	.nv12_row = avx2_nv12_row,
	.p010_row = avx2_p010_row,
	.tone_map_row = avx2_tone_map_row,
	.interpolate = avx2_interpolate,
	.blend_constant = avx2_blend_constant,
	.over_colour = avx2_over_colour,
	.over_image = avx2_over_image,
	.over_pixels = avx2_over_pixels,
};

const draw_kernels* draw_kernels_avx2(void)
{
	return &avx2_kernels;
}

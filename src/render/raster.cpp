// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The software renderer's pixel kernels in plain C++, SSE2 and NEON, and the choice of the best of them; AVX2
// is raster_avx2.cpp. A blend is (d * 64 + ((s * 64 - d * 64) * a >> 15) + 32) >> 6 a channel, a in 32768ths, which
// SSE2 and AVX2 reach with a doubled mulhi and NEON with vqdmulh: every implementation draws the same bytes.

#include "raster.h"

#include <cstring>

#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#include "libdesktop/core/cpu_features.h"
#define LIBDESKTOP_RASTER_SSE2 1
#endif

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define LIBDESKTOP_RASTER_NEON 1
#endif

namespace render::raster
{
	solid make_solid(const float r, const float g, const float b, const float a)
	{
		const auto byte = [](const float f)
		{
			const auto i = static_cast<int>(f * 255.0f + 0.5f);
			return static_cast<uint32_t>(i < 0 ? 0 : (i > 255 ? 255 : i));
		};
		const auto q6 = [](const float f)
		{
			const auto i = static_cast<int>(f * 255.0f * 64.0f + 0.5f);
			return static_cast<int16_t>(i < 0 ? 0 : (i > 16320 ? 16320 : i));
		};

		solid s;
		s.pixel = byte(b) | byte(g) << 8 | byte(r) << 16 | 0xff000000u;
		s.b6 = q6(b);
		s.g6 = q6(g);
		s.r6 = q6(r);
		s.alpha = static_cast<uint16_t>(to_alpha(a));
		return s;
	}
}

namespace
{
	using render::raster::alpha_one;
	using render::raster::solid;

	uint32_t load_u32(const void* p)
	{
		uint32_t v;
		memcpy(&v, p, sizeof(v));
		return v;
	}

	//////////////////////////////////////////////////////////////////////////////////////////////
	// Plain C++: the reference the others match, and what a processor without them runs.
	//////////////////////////////////////////////////////////////////////////////////////////////

	uint32_t blend_channel(const uint32_t d, const int s6, const int a)
	{
		const auto d6 = static_cast<int>(d) << 6;
		return static_cast<uint32_t>((d6 + (((s6 - d6) * a) >> 15) + 32) >> 6);
	}

	uint32_t blend_pixel(const uint32_t d, const int b6, const int g6, const int r6, const int a)
	{
		return blend_channel(d & 0xff, b6, a) | blend_channel(d >> 8 & 0xff, g6, a) << 8 |
		       blend_channel(d >> 16 & 0xff, r6, a) << 16 | 0xff000000u;
	}

	// A source pixel at alpha a, from 0 to 32768.
	uint32_t blend_source(const uint32_t d, const uint32_t s, const uint32_t a)
	{
		if (a == 0) return d;
		if (a >= alpha_one) return s | 0xff000000u;
		return blend_pixel(d, static_cast<int>(s & 0xff) << 6, static_cast<int>(s >> 8 & 0xff) << 6,
		                   static_cast<int>(s >> 16 & 0xff) << 6, static_cast<int>(a));
	}

	// A coverage byte times an alpha, as mulhi_epu16 of the byte doubled into sixteen bits takes it.
	uint32_t scale_alpha(const uint32_t byte, const uint32_t a)
	{
		return (byte * 257u * a) >> 16;
	}

	void plain_blend_solid(uint32_t* const dst, const int count, const solid& c, const uint32_t a)
	{
		for (auto i = 0; i < count; ++i) dst[i] = blend_pixel(dst[i], c.b6, c.g6, c.r6, static_cast<int>(a));
	}

	void plain_blend_mask(uint32_t* const dst, const uint8_t* const coverage, const int count, const solid& c)
	{
		for (auto i = 0; i < count; ++i)
		{
			const uint32_t m = coverage[i];
			if (m == 0) continue;
			if (m == 255 && c.alpha == alpha_one) dst[i] = c.pixel;
			else dst[i] = blend_pixel(dst[i], c.b6, c.g6, c.r6, static_cast<int>(scale_alpha(m, c.alpha)));
		}
	}

	void plain_blend_mask_rect(uint8_t* const dst, const ptrdiff_t dst_stride, const uint8_t* const coverage,
	                           const ptrdiff_t coverage_stride, const int count, const int rows, const solid& c)
	{
		for (auto y = 0; y < rows; ++y)
			plain_blend_mask(reinterpret_cast<uint32_t*>(dst + y * dst_stride), coverage + y * coverage_stride, count,
			                 c);
	}

	void plain_blend_alpha(uint32_t* const dst, const uint16_t* const alpha, const int count, const solid& c)
	{
		for (auto i = 0; i < count; ++i)
		{
			const uint32_t a = alpha[i];
			if (a == 0) continue;
			if (a >= alpha_one) dst[i] = c.pixel;
			else dst[i] = blend_pixel(dst[i], c.b6, c.g6, c.r6, static_cast<int>(a));
		}
	}

	void plain_blend_pixels(uint32_t* const dst, const uint32_t* const src, const uint16_t* const alpha,
	                        const int count)
	{
		for (auto i = 0; i < count; ++i) dst[i] = blend_source(dst[i], src[i], alpha[i]);
	}

	void plain_blend_image(uint32_t* const dst, const uint32_t* const src, const int count, const uint32_t a,
	                       const bool has_alpha)
	{
		for (auto i = 0; i < count; ++i)
		{
			const auto s = src[i];

			if (!has_alpha)
			{
				dst[i] = blend_source(dst[i], s, a);
				continue;
			}

			const auto sa = s >> 24;
			dst[i] = sa == 255 && a == alpha_one ? s : blend_source(dst[i], s, scale_alpha(sa, a));
		}
	}

	void plain_filter_row(float* const out, const uint8_t* const row, const int* const offsets,
	                      const float* const weights, const int taps, const int count)
	{
		for (auto i = 0; i < count; ++i)
		{
			float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};

			for (auto t = 0; t < taps; ++t)
			{
				const auto* const p = row + offsets[i * taps + t];
				const auto w = weights[i * taps + t];
				for (auto c = 0; c < 4; ++c) acc[c] = acc[c] + static_cast<float>(p[c]) * w;
			}

			for (auto c = 0; c < 4; ++c) out[i * 4 + c] = acc[c];
		}
	}

	uint16_t filtered_alpha(const float a, const float scale, const bool has_alpha)
	{
		const auto v = (has_alpha ? a * scale : scale) + 0.5f;
		const auto i = static_cast<int>(v);
		return static_cast<uint16_t>(i < 0 ? 0 : (i > static_cast<int>(alpha_one) ? alpha_one : i));
	}

	void plain_filter_column(uint32_t* const out, uint16_t* const alpha, const float* const* const rows,
	                         const float* const weights, const int taps, const int count, const float scale,
	                         const bool has_alpha)
	{
		for (auto i = 0; i < count; ++i)
		{
			float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};

			for (auto j = 0; j < taps; ++j)
			{
				for (auto c = 0; c < 4; ++c) acc[c] = acc[c] + rows[j][i * 4 + c] * weights[j];
			}

			uint32_t pixel = 0;
			for (auto c = 0; c < 4; ++c)
			{
				acc[c] = acc[c] < 0.0f ? 0.0f : (acc[c] > 255.0f ? 255.0f : acc[c]);
				pixel |= static_cast<uint32_t>(static_cast<int>(acc[c])) << (8 * c);
			}

			if (alpha) alpha[i] = filtered_alpha(acc[3], scale, has_alpha);
			else pixel |= 0xff000000u;
			out[i] = pixel;
		}
	}

	uint32_t yuv_byte(const float f)
	{
		const auto i = static_cast<int>(f * 255.0f + 0.5f);
		return static_cast<uint32_t>(i < 0 ? 0 : (i > 255 ? 255 : i));
	}

	template <typename Sample>
	void plain_yuv_row(uint32_t* const dst, const Sample* const luma, const Sample* const chroma, const int count,
	                   const float* const m, const float norm)
	{
		for (auto x = 0; x < count; ++x)
		{
			const auto cx = (x >> 1) * 2;
			const auto y = static_cast<float>(luma[x]) * norm;
			const auto u = static_cast<float>(chroma[cx]) * norm;
			const auto v = static_cast<float>(chroma[cx + 1]) * norm;

			const auto b = yuv_byte(m[8] * y + m[9] * u + m[10] * v + m[11]);
			const auto g = yuv_byte(m[4] * y + m[5] * u + m[6] * v + m[7]);
			const auto r = yuv_byte(m[0] * y + m[1] * u + m[2] * v + m[3]);
			dst[x] = b | g << 8 | r << 16 | 0xff000000u;
		}
	}

	void plain_nv12_row(uint32_t* const dst, const uint8_t* const luma, const uint8_t* const chroma, const int count,
	                    const float* const m, const float norm)
	{
		plain_yuv_row(dst, luma, chroma, count, m, norm);
	}

	void plain_p010_row(uint32_t* const dst, const uint16_t* const luma, const uint16_t* const chroma, const int count,
	                    const float* const m, const float norm)
	{
		plain_yuv_row(dst, luma, chroma, count, m, norm);
	}

	// A row's last few pixels through a kernel that takes them in groups: copied out to whole groups, converted, and
	// copied back, so they take the arithmetic every other pixel took.
	template <int Group, typename Sample, typename Convert>
	void yuv_tail(uint32_t* const dst, const Sample* const luma, const Sample* const chroma, const int count,
	              Convert&& convert)
	{
		if (count <= 0) return;
		Sample y[Group] = {};
		Sample c[Group + 2] = {};
		uint32_t out[Group];
		memcpy(y, luma, sizeof(Sample) * static_cast<size_t>(count));
		memcpy(c, chroma, sizeof(Sample) * static_cast<size_t>((count + 1) / 2 * 2));
		convert(out, y, c);
		memcpy(dst, out, sizeof(uint32_t) * static_cast<size_t>(count));
	}

	constexpr render::raster::kernels plain_kernels{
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
	};

#if defined(LIBDESKTOP_RASTER_SSE2)
	//////////////////////////////////////////////////////////////////////////////////////////////
	// SSE2, the x86-64 baseline: four pixels at a time.
	//////////////////////////////////////////////////////////////////////////////////////////////

	// Channels of two pixels in sixteen-bit lanes, blended towards s6 at a (below 32768).
	__m128i blend_lanes(const __m128i d, const __m128i s6, const __m128i a)
	{
		const auto d6 = _mm_slli_epi16(d, 6);
		const auto product = _mm_mulhi_epi16(_mm_slli_epi16(_mm_sub_epi16(s6, d6), 1), a);
		return _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(d6, product), _mm_set1_epi16(32)), 6);
	}

	// Four sixteen-bit alphas, one a pixel, each across its pixel's four lanes: pixels 0 and 1, then 2 and 3.
	void spread_alphas(const __m128i a4, __m128i& lo, __m128i& hi)
	{
		const auto pairs = _mm_unpacklo_epi16(a4, a4);
		lo = _mm_unpacklo_epi32(pairs, pairs);
		hi = _mm_unpackhi_epi32(pairs, pairs);
	}

	// Four pixels blended towards s6 (or each source's own channels) at alphas lo and hi.
	__m128i blend_quad(const __m128i d, const __m128i s6_lo, const __m128i s6_hi, const __m128i a_lo,
	                   const __m128i a_hi)
	{
		const auto zero = _mm_setzero_si128();
		const auto lo = blend_lanes(_mm_unpacklo_epi8(d, zero), s6_lo, a_lo);
		const auto hi = blend_lanes(_mm_unpackhi_epi8(d, zero), s6_hi, a_hi);
		return _mm_or_si128(_mm_packus_epi16(lo, hi), _mm_set1_epi32(static_cast<int>(0xff000000u)));
	}

	__m128i select(const __m128i mask, const __m128i yes, const __m128i no)
	{
		return _mm_or_si128(_mm_and_si128(mask, yes), _mm_andnot_si128(mask, no));
	}

	// Pixels whose alpha is nothing left as they were, alpha byte and all, as the plain blends leave them: whether a
	// pixel shares a vector with others must not change it.
	__m128i keep_untouched(const __m128i d, const __m128i a_lo, const __m128i a_hi, const __m128i result)
	{
		const auto zero = _mm_setzero_si128();
		return select(_mm_packs_epi16(_mm_cmpeq_epi16(a_lo, zero), _mm_cmpeq_epi16(a_hi, zero)), d, result);
	}

	__m128i solid_lanes(const solid& c)
	{
		return _mm_setr_epi16(c.b6, c.g6, c.r6, 0, c.b6, c.g6, c.r6, 0);
	}

	void sse2_blend_solid(uint32_t* const dst, const int count, const solid& c, const uint32_t a)
	{
		const auto s6 = solid_lanes(c);
		const auto av = _mm_set1_epi16(static_cast<short>(a));
		auto i = 0;

		for (; i + 4 <= count; i += 4)
		{
			auto* const p = reinterpret_cast<__m128i*>(dst + i);
			_mm_storeu_si128(p, blend_quad(_mm_loadu_si128(p), s6, s6, av, av));
		}

		plain_blend_solid(dst + i, count - i, c, a);
	}

	void sse2_blend_mask(uint32_t* const dst, const uint8_t* const coverage, const int count, const solid& c)
	{
		const auto s6 = solid_lanes(c);
		const auto alpha = _mm_set1_epi16(static_cast<short>(c.alpha));
		const auto whole = _mm_set1_epi32(static_cast<int>(c.pixel));
		const auto opaque = c.alpha == alpha_one;
		auto i = 0;

		for (; i + 4 <= count; i += 4)
		{
			const auto m4 = load_u32(coverage + i);
			if (m4 == 0) continue;

			auto* const p = reinterpret_cast<__m128i*>(dst + i);
			if (m4 == 0xffffffffu && opaque)
			{
				_mm_storeu_si128(p, whole);
				continue;
			}

			const auto m = _mm_cvtsi32_si128(static_cast<int>(m4));
			__m128i lo;
			__m128i hi;
			spread_alphas(_mm_unpacklo_epi8(m, m), lo, hi);
			lo = _mm_mulhi_epu16(lo, alpha);
			hi = _mm_mulhi_epu16(hi, alpha);
			const auto d = _mm_loadu_si128(p);
			auto result = keep_untouched(d, lo, hi, blend_quad(d, s6, s6, lo, hi));

			if (opaque)
			{
				const auto full = _mm_cmpeq_epi8(m, _mm_set1_epi8(-1));
				const auto full16 = _mm_unpacklo_epi8(full, full);
				result = select(_mm_unpacklo_epi16(full16, full16), whole, result);
			}

			_mm_storeu_si128(p, result);
		}

		plain_blend_mask(dst + i, coverage + i, count - i, c);
	}

	void sse2_blend_mask_rect(uint8_t* const dst, const ptrdiff_t dst_stride, const uint8_t* const coverage,
	                          const ptrdiff_t coverage_stride, const int count, const int rows, const solid& c)
	{
		for (auto y = 0; y < rows; ++y)
			sse2_blend_mask(reinterpret_cast<uint32_t*>(dst + y * dst_stride), coverage + y * coverage_stride, count,
			                c);
	}

	// Four alphas from 0 to 32768: the pixels at 32768 as a mask, the rest held under it for the blend.
	void split_alphas(const __m128i a4, __m128i& full, __m128i& lo, __m128i& hi)
	{
		const auto at_one = _mm_cmpeq_epi16(a4, _mm_set1_epi16(static_cast<short>(0x8000)));
		full = _mm_unpacklo_epi16(at_one, at_one);
		spread_alphas(_mm_sub_epi16(a4, _mm_srli_epi16(a4, 15)), lo, hi);
	}

	void sse2_blend_alpha(uint32_t* const dst, const uint16_t* const alpha, const int count, const solid& c)
	{
		const auto s6 = solid_lanes(c);
		const auto whole = _mm_set1_epi32(static_cast<int>(c.pixel));
		auto i = 0;

		for (; i + 4 <= count; i += 4)
		{
			const auto a4 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(alpha + i));
			if (_mm_cvtsi128_si64(a4) == 0) continue;

			__m128i full;
			__m128i lo;
			__m128i hi;
			split_alphas(a4, full, lo, hi);
			auto* const p = reinterpret_cast<__m128i*>(dst + i);
			const auto d = _mm_loadu_si128(p);
			_mm_storeu_si128(p, select(full, whole, keep_untouched(d, lo, hi, blend_quad(d, s6, s6, lo, hi))));
		}

		plain_blend_alpha(dst + i, alpha + i, count - i, c);
	}

	void sse2_blend_pixels(uint32_t* const dst, const uint32_t* const src, const uint16_t* const alpha, const int count)
	{
		const auto zero = _mm_setzero_si128();
		const auto opaque = _mm_set1_epi32(static_cast<int>(0xff000000u));
		auto i = 0;

		for (; i + 4 <= count; i += 4)
		{
			const auto a4 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(alpha + i));
			if (_mm_cvtsi128_si64(a4) == 0) continue;

			__m128i full;
			__m128i lo;
			__m128i hi;
			split_alphas(a4, full, lo, hi);
			const auto s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
			const auto s6_lo = _mm_slli_epi16(_mm_unpacklo_epi8(s, zero), 6);
			const auto s6_hi = _mm_slli_epi16(_mm_unpackhi_epi8(s, zero), 6);
			auto* const p = reinterpret_cast<__m128i*>(dst + i);
			const auto d = _mm_loadu_si128(p);
			const auto blended = keep_untouched(d, lo, hi, blend_quad(d, s6_lo, s6_hi, lo, hi));
			_mm_storeu_si128(p, select(full, _mm_or_si128(s, opaque), blended));
		}

		plain_blend_pixels(dst + i, src + i, alpha + i, count - i);
	}

	void sse2_blend_image(uint32_t* const dst, const uint32_t* const src, const int count, const uint32_t a,
	                      const bool has_alpha)
	{
		const auto zero = _mm_setzero_si128();
		const auto opaque = _mm_set1_epi32(static_cast<int>(0xff000000u));
		const auto av = _mm_set1_epi16(static_cast<short>(a));
		auto i = 0;

		if (!has_alpha && a >= alpha_one)
		{
			for (; i < count; ++i) dst[i] = src[i] | 0xff000000u;
			return;
		}

		for (; i + 4 <= count; i += 4)
		{
			const auto s = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
			auto* const p = reinterpret_cast<__m128i*>(dst + i);
			const auto s6_lo = _mm_slli_epi16(_mm_unpacklo_epi8(s, zero), 6);
			const auto s6_hi = _mm_slli_epi16(_mm_unpackhi_epi8(s, zero), 6);

			if (!has_alpha)
			{
				_mm_storeu_si128(p, blend_quad(_mm_loadu_si128(p), s6_lo, s6_hi, av, av));
				continue;
			}

			// Each pixel's alpha byte doubled into sixteen bits across its four lanes, scaled by a.
			const auto doubled_lo = _mm_unpacklo_epi8(s, s);
			const auto doubled_hi = _mm_unpackhi_epi8(s, s);
			const auto lo = _mm_mulhi_epu16(_mm_shufflehi_epi16(_mm_shufflelo_epi16(doubled_lo, 0xff), 0xff), av);
			const auto hi = _mm_mulhi_epu16(_mm_shufflehi_epi16(_mm_shufflelo_epi16(doubled_hi, 0xff), 0xff), av);
			const auto d = _mm_loadu_si128(p);
			auto result = keep_untouched(d, lo, hi, blend_quad(d, s6_lo, s6_hi, lo, hi));

			if (a == alpha_one) result = select(_mm_cmpeq_epi32(_mm_and_si128(s, opaque), opaque), s, result);
			_mm_storeu_si128(p, result);
		}

		plain_blend_image(dst + i, src + i, count - i, a, has_alpha);
	}

	__m128 load_pixel_ps(const uint8_t* const p)
	{
		const auto zero = _mm_setzero_si128();
		const auto bytes = _mm_cvtsi32_si128(static_cast<int>(load_u32(p)));
		return _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(bytes, zero), zero));
	}

	template <int Taps>
	void sse2_filter_row_taps(float* const out, const uint8_t* const row, const int* const offsets,
	                          const float* const weights, const int count)
	{
		for (auto i = 0; i < count; ++i)
		{
			auto acc = _mm_setzero_ps();

			for (auto t = 0; t < Taps; ++t)
			{
				acc = _mm_add_ps(acc, _mm_mul_ps(load_pixel_ps(row + offsets[i * Taps + t]),
				                                 _mm_set1_ps(weights[i * Taps + t])));
			}

			_mm_storeu_ps(out + static_cast<ptrdiff_t>(i) * 4, acc);
		}
	}

	void sse2_filter_row(float* const out, const uint8_t* const row, const int* const offsets,
	                     const float* const weights, const int taps, const int count)
	{
		if (taps == 2) sse2_filter_row_taps<2>(out, row, offsets, weights, count);
		else if (taps == 4) sse2_filter_row_taps<4>(out, row, offsets, weights, count);
		else plain_filter_row(out, row, offsets, weights, taps, count);
	}

	void sse2_filter_column(uint32_t* const out, uint16_t* const alpha, const float* const* const rows,
	                        const float* const weights, const int taps, const int count, const float scale,
	                        const bool has_alpha)
	{
		const auto top = _mm_set1_ps(255.0f);
		const auto zero = _mm_setzero_ps();

		for (auto i = 0; i < count; ++i)
		{
			auto acc = _mm_setzero_ps();
			for (auto j = 0; j < taps; ++j)
				acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(rows[j] + static_cast<ptrdiff_t>(i) * 4),
				                                 _mm_set1_ps(weights[j])));

			acc = _mm_min_ps(_mm_max_ps(acc, zero), top);
			const auto ints = _mm_cvttps_epi32(acc);
			const auto words = _mm_packs_epi32(ints, ints);
			auto pixel = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));

			if (alpha)
			{
				alpha[i] = filtered_alpha(_mm_cvtss_f32(_mm_shuffle_ps(acc, acc, _MM_SHUFFLE(3, 3, 3, 3))), scale,
				                          has_alpha);
			}
			else
			{
				pixel |= 0xff000000u;
			}

			out[i] = pixel;
		}
	}

	// Four pixels' channels, truncated, as opaque BGRA: bytes saturate as yuv_byte clamps.
	__m128i pack_bgr(const __m128i b, const __m128i g, const __m128i r)
	{
		const auto bytes = _mm_packus_epi16(_mm_packs_epi32(b, g), _mm_packs_epi32(r, _mm_set1_epi32(255)));
		const auto bg = _mm_unpacklo_epi8(bytes, _mm_srli_si128(bytes, 4));
		const auto ra = _mm_unpacklo_epi8(_mm_srli_si128(bytes, 8), _mm_srli_si128(bytes, 12));
		return _mm_unpacklo_epi16(bg, ra);
	}

	// Four pixels from their luma and the two chroma pairs they share, each already in floats.
	__m128i convert_yuv4(const __m128 y, const __m128 chroma, const float* const m)
	{
		const auto u = _mm_shuffle_ps(chroma, chroma, _MM_SHUFFLE(2, 2, 0, 0));
		const auto v = _mm_shuffle_ps(chroma, chroma, _MM_SHUFFLE(3, 3, 1, 1));
		const auto scale = _mm_set1_ps(255.0f);
		const auto half = _mm_set1_ps(0.5f);

		const auto channel = [&](const int row)
		{
			auto f = _mm_mul_ps(_mm_set1_ps(m[row * 4 + 0]), y);
			f = _mm_add_ps(f, _mm_mul_ps(_mm_set1_ps(m[row * 4 + 1]), u));
			f = _mm_add_ps(f, _mm_mul_ps(_mm_set1_ps(m[row * 4 + 2]), v));
			f = _mm_add_ps(f, _mm_set1_ps(m[row * 4 + 3]));
			return _mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(f, scale), half));
		};

		return pack_bgr(channel(2), channel(1), channel(0));
	}

	void sse2_nv12_quads(uint32_t* const dst, const uint8_t* const luma, const uint8_t* const chroma, const int quads,
	                     const float* const m, const float norm)
	{
		const auto zero = _mm_setzero_si128();
		const auto n = _mm_set1_ps(norm);

		for (auto q = 0; q < quads; ++q)
		{
			const auto x = q * 4;
			const auto y8 = _mm_cvtsi32_si128(static_cast<int>(load_u32(luma + x)));
			const auto c8 = _mm_cvtsi32_si128(static_cast<int>(load_u32(chroma + x)));
			const auto y = _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(y8, zero), zero)), n);
			const auto c = _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(c8, zero), zero)), n);
			_mm_storeu_si128(reinterpret_cast<__m128i*>(dst + x), convert_yuv4(y, c, m));
		}
	}

	void sse2_nv12_row(uint32_t* const dst, const uint8_t* const luma, const uint8_t* const chroma, const int count,
	                   const float* const m, const float norm)
	{
		const auto whole = count / 4;
		sse2_nv12_quads(dst, luma, chroma, whole, m, norm);
		const auto done = whole * 4;
		yuv_tail<4>(dst + done, luma + done, chroma + done, count - done,
		            [&](uint32_t* const out, const uint8_t* const y, const uint8_t* const c)
		{ sse2_nv12_quads(out, y, c, 1, m, norm); });
	}

	void sse2_p010_quads(uint32_t* const dst, const uint16_t* const luma, const uint16_t* const chroma, const int quads,
	                     const float* const m, const float norm)
	{
		const auto zero = _mm_setzero_si128();
		const auto n = _mm_set1_ps(norm);

		for (auto q = 0; q < quads; ++q)
		{
			const auto x = q * 4;
			const auto y16 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(luma + x));
			const auto c16 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(chroma + x));
			const auto y = _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(y16, zero)), n);
			const auto c = _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(c16, zero)), n);
			_mm_storeu_si128(reinterpret_cast<__m128i*>(dst + x), convert_yuv4(y, c, m));
		}
	}

	void sse2_p010_row(uint32_t* const dst, const uint16_t* const luma, const uint16_t* const chroma, const int count,
	                   const float* const m, const float norm)
	{
		const auto whole = count / 4;
		sse2_p010_quads(dst, luma, chroma, whole, m, norm);
		const auto done = whole * 4;
		yuv_tail<4>(dst + done, luma + done, chroma + done, count - done,
		            [&](uint32_t* const out, const uint16_t* const y, const uint16_t* const c)
		{ sse2_p010_quads(out, y, c, 1, m, norm); });
	}

	constexpr render::raster::kernels sse2_kernels{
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
	};
#endif

#if defined(LIBDESKTOP_RASTER_NEON)
	//////////////////////////////////////////////////////////////////////////////////////////////
	// NEON, the AArch64 baseline: four pixels at a time, each step as the SSE2 one.
	//////////////////////////////////////////////////////////////////////////////////////////////

	// vqdmulh doubles the product before taking its high half, which is the 32768ths the plain blend divides by.
	int16x8_t neon_blend_lanes(const int16x8_t d, const int16x8_t s6, const int16x8_t a)
	{
		const auto d6 = vshlq_n_s16(d, 6);
		const auto product = vqdmulhq_s16(vsubq_s16(s6, d6), a);
		return vshrq_n_s16(vaddq_s16(vaddq_s16(d6, product), vdupq_n_s16(32)), 6);
	}

	int16x8_t widen(const uint8x8_t bytes)
	{
		return vreinterpretq_s16_u16(vmovl_u8(bytes));
	}

	uint8x16_t neon_blend_quad(const uint8x16_t d, const int16x8_t s6_lo, const int16x8_t s6_hi, const int16x8_t a_lo,
	                           const int16x8_t a_hi)
	{
		const auto lo = neon_blend_lanes(widen(vget_low_u8(d)), s6_lo, a_lo);
		const auto hi = neon_blend_lanes(widen(vget_high_u8(d)), s6_hi, a_hi);
		const auto packed = vcombine_u8(vqmovun_s16(lo), vqmovun_s16(hi));
		return vorrq_u8(packed, vreinterpretq_u8_u32(vdupq_n_u32(0xff000000u)));
	}

	// Four alphas, each across its pixel's four lanes: pixels 0 and 1, then 2 and 3.
	void neon_spread(const uint16x4_t a4, int16x8_t& lo, int16x8_t& hi)
	{
		lo = vreinterpretq_s16_u16(vcombine_u16(vdup_lane_u16(a4, 0), vdup_lane_u16(a4, 1)));
		hi = vreinterpretq_s16_u16(vcombine_u16(vdup_lane_u16(a4, 2), vdup_lane_u16(a4, 3)));
	}

	// One flag a pixel, sixteen bits each, as a 32-bit mask a pixel.
	uint32x4_t neon_pixel_mask(const uint16x4_t flags)
	{
		const auto pairs = vzip_u16(flags, flags);
		return vreinterpretq_u32_u16(vcombine_u16(pairs.val[0], pairs.val[1]));
	}

	// Pixels whose alpha is nothing left as they were, alpha byte and all, as the plain blends leave them.
	uint8x16_t neon_keep_untouched(const uint8x16_t d, const int16x8_t a_lo, const int16x8_t a_hi,
	                               const uint8x16_t result)
	{
		const auto none = vcombine_u8(vmovn_u16(vceqq_s16(a_lo, vdupq_n_s16(0))),
		                              vmovn_u16(vceqq_s16(a_hi, vdupq_n_s16(0))));
		return vbslq_u8(none, d, result);
	}

	int16x8_t neon_solid_lanes(const solid& c)
	{
		const int16_t lanes[8] = {c.b6, c.g6, c.r6, 0, c.b6, c.g6, c.r6, 0};
		return vld1q_s16(lanes);
	}

	uint16x4_t neon_scale_alpha(const uint16x4_t doubled, const uint16_t a)
	{
		return vshrn_n_u32(vmull_u16(doubled, vdup_n_u16(a)), 16);
	}

	void neon_blend_solid(uint32_t* const dst, const int count, const solid& c, const uint32_t a)
	{
		const auto s6 = neon_solid_lanes(c);
		const auto av = vdupq_n_s16(static_cast<int16_t>(a));
		auto i = 0;

		for (; i + 4 <= count; i += 4)
		{
			auto* const p = reinterpret_cast<uint8_t*>(dst + i);
			vst1q_u8(p, neon_blend_quad(vld1q_u8(p), s6, s6, av, av));
		}

		plain_blend_solid(dst + i, count - i, c, a);
	}

	void neon_blend_mask(uint32_t* const dst, const uint8_t* const coverage, const int count, const solid& c)
	{
		const auto s6 = neon_solid_lanes(c);
		const auto whole = vreinterpretq_u8_u32(vdupq_n_u32(c.pixel));
		const auto opaque = c.alpha == alpha_one;
		auto i = 0;

		for (; i + 4 <= count; i += 4)
		{
			const auto m4 = load_u32(coverage + i);
			if (m4 == 0) continue;

			auto* const p = reinterpret_cast<uint8_t*>(dst + i);
			if (m4 == 0xffffffffu && opaque)
			{
				vst1q_u8(p, whole);
				continue;
			}

			const auto m = vreinterpret_u8_u32(vdup_n_u32(m4));
			const auto doubled = vreinterpret_u16_u8(vzip_u8(m, m).val[0]);
			int16x8_t lo;
			int16x8_t hi;
			neon_spread(neon_scale_alpha(doubled, c.alpha), lo, hi);
			const auto d = vld1q_u8(p);
			auto result = neon_keep_untouched(d, lo, hi, neon_blend_quad(d, s6, s6, lo, hi));

			if (opaque)
			{
				const auto full = neon_pixel_mask(vceq_u16(doubled, vdup_n_u16(0xffff)));
				result = vbslq_u8(vreinterpretq_u8_u32(full), whole, result);
			}

			vst1q_u8(p, result);
		}

		plain_blend_mask(dst + i, coverage + i, count - i, c);
	}

	void neon_blend_mask_rect(uint8_t* const dst, const ptrdiff_t dst_stride, const uint8_t* const coverage,
	                          const ptrdiff_t coverage_stride, const int count, const int rows, const solid& c)
	{
		for (auto y = 0; y < rows; ++y)
			neon_blend_mask(reinterpret_cast<uint32_t*>(dst + y * dst_stride), coverage + y * coverage_stride, count,
			                c);
	}

	void neon_split_alphas(const uint16x4_t a4, uint8x16_t& full, int16x8_t& lo, int16x8_t& hi)
	{
		full = vreinterpretq_u8_u32(neon_pixel_mask(vceq_u16(a4, vdup_n_u16(0x8000))));
		neon_spread(vsub_u16(a4, vshr_n_u16(a4, 15)), lo, hi);
	}

	void neon_blend_alpha(uint32_t* const dst, const uint16_t* const alpha, const int count, const solid& c)
	{
		const auto s6 = neon_solid_lanes(c);
		const auto whole = vreinterpretq_u8_u32(vdupq_n_u32(c.pixel));
		auto i = 0;

		for (; i + 4 <= count; i += 4)
		{
			const auto a4 = vld1_u16(alpha + i);
			if (vget_lane_u64(vreinterpret_u64_u16(a4), 0) == 0) continue;

			uint8x16_t full;
			int16x8_t lo;
			int16x8_t hi;
			neon_split_alphas(a4, full, lo, hi);
			auto* const p = reinterpret_cast<uint8_t*>(dst + i);
			const auto d = vld1q_u8(p);
			vst1q_u8(p, vbslq_u8(full, whole, neon_keep_untouched(d, lo, hi, neon_blend_quad(d, s6, s6, lo, hi))));
		}

		plain_blend_alpha(dst + i, alpha + i, count - i, c);
	}

	void neon_blend_pixels(uint32_t* const dst, const uint32_t* const src, const uint16_t* const alpha, const int count)
	{
		const auto opaque = vreinterpretq_u8_u32(vdupq_n_u32(0xff000000u));
		auto i = 0;

		for (; i + 4 <= count; i += 4)
		{
			const auto a4 = vld1_u16(alpha + i);
			if (vget_lane_u64(vreinterpret_u64_u16(a4), 0) == 0) continue;

			uint8x16_t full;
			int16x8_t lo;
			int16x8_t hi;
			neon_split_alphas(a4, full, lo, hi);
			const auto s = vld1q_u8(reinterpret_cast<const uint8_t*>(src + i));
			const auto s6_lo = vshlq_n_s16(widen(vget_low_u8(s)), 6);
			const auto s6_hi = vshlq_n_s16(widen(vget_high_u8(s)), 6);
			auto* const p = reinterpret_cast<uint8_t*>(dst + i);
			const auto d = vld1q_u8(p);
			const auto blended = neon_keep_untouched(d, lo, hi, neon_blend_quad(d, s6_lo, s6_hi, lo, hi));
			vst1q_u8(p, vbslq_u8(full, vorrq_u8(s, opaque), blended));
		}

		plain_blend_pixels(dst + i, src + i, alpha + i, count - i);
	}

	void neon_blend_image(uint32_t* const dst, const uint32_t* const src, const int count, const uint32_t a,
	                      const bool has_alpha)
	{
		const auto av = vdupq_n_s16(static_cast<int16_t>(a));
		auto i = 0;

		if (!has_alpha && a >= alpha_one)
		{
			for (; i < count; ++i) dst[i] = src[i] | 0xff000000u;
			return;
		}

		for (; i + 4 <= count; i += 4)
		{
			const auto s = vld1q_u8(reinterpret_cast<const uint8_t*>(src + i));
			auto* const p = reinterpret_cast<uint8_t*>(dst + i);
			const auto s6_lo = vshlq_n_s16(widen(vget_low_u8(s)), 6);
			const auto s6_hi = vshlq_n_s16(widen(vget_high_u8(s)), 6);

			if (!has_alpha)
			{
				vst1q_u8(p, neon_blend_quad(vld1q_u8(p), s6_lo, s6_hi, av, av));
				continue;
			}

			const auto source_alpha = vmovn_u32(vshrq_n_u32(vreinterpretq_u32_u8(s), 24));
			int16x8_t lo;
			int16x8_t hi;
			neon_spread(neon_scale_alpha(vmul_n_u16(source_alpha, 257), static_cast<uint16_t>(a)), lo, hi);
			const auto d = vld1q_u8(p);
			auto result = neon_keep_untouched(d, lo, hi, neon_blend_quad(d, s6_lo, s6_hi, lo, hi));

			if (a == alpha_one)
			{
				const auto full = vceqq_u32(vandq_u32(vreinterpretq_u32_u8(s), vdupq_n_u32(0xff000000u)),
				                            vdupq_n_u32(0xff000000u));
				result = vbslq_u8(vreinterpretq_u8_u32(full), s, result);
			}

			vst1q_u8(p, result);
		}

		plain_blend_image(dst + i, src + i, count - i, a, has_alpha);
	}

	float32x4_t neon_load_pixel(const uint8_t* const p)
	{
		const auto bytes = vreinterpret_u8_u32(vdup_n_u32(load_u32(p)));
		return vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(bytes))));
	}

	void neon_filter_row(float* const out, const uint8_t* const row, const int* const offsets,
	                     const float* const weights, const int taps, const int count)
	{
		for (auto i = 0; i < count; ++i)
		{
			auto acc = vdupq_n_f32(0.0f);
			for (auto t = 0; t < taps; ++t)
				acc = vaddq_f32(acc, vmulq_n_f32(neon_load_pixel(row + offsets[i * taps + t]), weights[i * taps + t]));
			vst1q_f32(out + static_cast<ptrdiff_t>(i) * 4, acc);
		}
	}

	void neon_filter_column(uint32_t* const out, uint16_t* const alpha, const float* const* const rows,
	                        const float* const weights, const int taps, const int count, const float scale,
	                        const bool has_alpha)
	{
		for (auto i = 0; i < count; ++i)
		{
			auto acc = vdupq_n_f32(0.0f);
			for (auto j = 0; j < taps; ++j)
				acc = vaddq_f32(acc, vmulq_n_f32(vld1q_f32(rows[j] + static_cast<ptrdiff_t>(i) * 4), weights[j]));

			acc = vminq_f32(vmaxq_f32(acc, vdupq_n_f32(0.0f)), vdupq_n_f32(255.0f));
			const auto ints = vcvtq_u32_f32(acc);
			const auto bytes = vqmovn_u16(vcombine_u16(vqmovn_u32(ints), vqmovn_u32(ints)));
			auto pixel = vget_lane_u32(vreinterpret_u32_u8(bytes), 0);

			if (alpha) alpha[i] = filtered_alpha(vgetq_lane_f32(acc, 3), scale, has_alpha);
			else pixel |= 0xff000000u;

			out[i] = pixel;
		}
	}

	uint8x8_t neon_yuv_channel(const float32x4_t y_lo, const float32x4_t y_hi, const float32x4_t u_lo,
	                           const float32x4_t u_hi, const float32x4_t v_lo, const float32x4_t v_hi,
	                           const float* const row)
	{
		const auto convert = [row](const float32x4_t y, const float32x4_t u, const float32x4_t v)
		{
			auto f = vmulq_n_f32(y, row[0]);
			f = vaddq_f32(f, vmulq_n_f32(u, row[1]));
			f = vaddq_f32(f, vmulq_n_f32(v, row[2]));
			f = vaddq_f32(f, vdupq_n_f32(row[3]));
			return vcvtq_s32_f32(vaddq_f32(vmulq_n_f32(f, 255.0f), vdupq_n_f32(0.5f)));
		};

		const auto lo = vqmovn_s32(convert(y_lo, u_lo, v_lo));
		const auto hi = vqmovn_s32(convert(y_hi, u_hi, v_hi));
		return vqmovun_s16(vcombine_s16(lo, hi));
	}

	// Eight pixels: luma and the four chroma pairs they share, each already widened to 32 bits.
	void neon_yuv8(uint32_t* const dst, const uint32x4_t y_lo, const uint32x4_t y_hi, const uint16x4_t u4,
	               const uint16x4_t v4, const float* const m, const float norm)
	{
		const auto u_pairs = vzip_u16(u4, u4);
		const auto v_pairs = vzip_u16(v4, v4);
		const auto to_float = [norm](const uint32x4_t x)
		{
			return vmulq_n_f32(vcvtq_f32_u32(x), norm);
		};
		const auto yl = to_float(y_lo);
		const auto yh = to_float(y_hi);
		const auto ul = to_float(vmovl_u16(u_pairs.val[0]));
		const auto uh = to_float(vmovl_u16(u_pairs.val[1]));
		const auto vl = to_float(vmovl_u16(v_pairs.val[0]));
		const auto vh = to_float(vmovl_u16(v_pairs.val[1]));

		uint8x8x4_t pixels;
		pixels.val[0] = neon_yuv_channel(yl, yh, ul, uh, vl, vh, m + 8);
		pixels.val[1] = neon_yuv_channel(yl, yh, ul, uh, vl, vh, m + 4);
		pixels.val[2] = neon_yuv_channel(yl, yh, ul, uh, vl, vh, m + 0);
		pixels.val[3] = vdup_n_u8(255);
		vst4_u8(reinterpret_cast<uint8_t*>(dst), pixels);
	}

	void neon_nv12_octets(uint32_t* const dst, const uint8_t* const luma, const uint8_t* const chroma, const int octets,
	                      const float* const m, const float norm)
	{
		for (auto o = 0; o < octets; ++o)
		{
			const auto x = o * 8;
			const auto y16 = vmovl_u8(vld1_u8(luma + x));
			const auto split = vuzp_u8(vld1_u8(chroma + x), vld1_u8(chroma + x));
			const auto u = vget_low_u16(vmovl_u8(split.val[0]));
			const auto v = vget_low_u16(vmovl_u8(split.val[1]));
			neon_yuv8(dst + x, vmovl_u16(vget_low_u16(y16)), vmovl_u16(vget_high_u16(y16)), u, v, m, norm);
		}
	}

	void neon_nv12_row(uint32_t* const dst, const uint8_t* const luma, const uint8_t* const chroma, const int count,
	                   const float* const m, const float norm)
	{
		const auto whole = count / 8;
		neon_nv12_octets(dst, luma, chroma, whole, m, norm);
		const auto done = whole * 8;
		yuv_tail<8>(dst + done, luma + done, chroma + done, count - done,
		            [&](uint32_t* const out, const uint8_t* const y, const uint8_t* const c)
		{ neon_nv12_octets(out, y, c, 1, m, norm); });
	}

	void neon_p010_octets(uint32_t* const dst, const uint16_t* const luma, const uint16_t* const chroma,
	                      const int octets, const float* const m, const float norm)
	{
		for (auto o = 0; o < octets; ++o)
		{
			const auto x = o * 8;
			const auto y16 = vld1q_u16(luma + x);
			const auto split = vuzpq_u16(vld1q_u16(chroma + x), vld1q_u16(chroma + x));
			neon_yuv8(dst + x, vmovl_u16(vget_low_u16(y16)), vmovl_u16(vget_high_u16(y16)), vget_low_u16(split.val[0]),
			          vget_low_u16(split.val[1]), m, norm);
		}
	}

	void neon_p010_row(uint32_t* const dst, const uint16_t* const luma, const uint16_t* const chroma, const int count,
	                   const float* const m, const float norm)
	{
		const auto whole = count / 8;
		neon_p010_octets(dst, luma, chroma, whole, m, norm);
		const auto done = whole * 8;
		yuv_tail<8>(dst + done, luma + done, chroma + done, count - done,
		            [&](uint32_t* const out, const uint16_t* const y, const uint16_t* const c)
		{ neon_p010_octets(out, y, c, 1, m, norm); });
	}

	constexpr render::raster::kernels neon_kernels{
		.name = "NEON",
		.blend_solid = neon_blend_solid,
		.blend_mask = neon_blend_mask,
		.blend_mask_rect = neon_blend_mask_rect,
		.blend_alpha = neon_blend_alpha,
		.blend_pixels = neon_blend_pixels,
		.blend_image = neon_blend_image,
		.filter_row = neon_filter_row,
		.filter_column = neon_filter_column,
		.nv12_row = neon_nv12_row,
		.p010_row = neon_p010_row,
	};
#endif
}

namespace render::raster
{
	const kernels& plain()
	{
		return plain_kernels;
	}

#if defined(LIBDESKTOP_RASTER_SSE2)
	const kernels& sse2()
	{
		return sse2_kernels;
	}
#endif

#if defined(LIBDESKTOP_RASTER_NEON)
	const kernels& neon()
	{
		return neon_kernels;
	}
#endif

	std::span<const kernels* const> available()
	{
		static const auto list = []
		{
			struct implementations
			{
				const kernels* items[4] = {};
				size_t count = 0;
			} result;

			result.items[result.count++] = &plain_kernels;
#if defined(LIBDESKTOP_RASTER_SSE2)
			result.items[result.count++] = &sse2_kernels;
			if (core::detail::has_avx2()) result.items[result.count++] = &avx2();
#endif
#if defined(LIBDESKTOP_RASTER_NEON)
			result.items[result.count++] = &neon_kernels;
#endif
			return result;
		}();

		return {list.items, list.count};
	}

	const kernels& best()
	{
		static const kernels* const chosen = available().back();
		return *chosen;
	}
}

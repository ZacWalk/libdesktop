// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The software renderer's pixel kernels in AVX2, eight pixels at a time, compiled for AVX2 alone and reached
// only once the processor says it has it. Each lane takes the SSE2 kernel's steps, so the bytes are the same. Nothing
// here is inline and shared with other files, which the linker could otherwise hand to code that runs everywhere.

#include "raster.h"

#if defined(_M_X64) || defined(__x86_64__)

#include <cstring>
#include <immintrin.h>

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

	uint64_t load_u64(const void* p)
	{
		uint64_t v;
		memcpy(&v, p, sizeof(v));
		return v;
	}

	__m256i blend_lanes(const __m256i d, const __m256i s6, const __m256i a)
	{
		const auto d6 = _mm256_slli_epi16(d, 6);
		const auto product = _mm256_mulhi_epi16(_mm256_slli_epi16(_mm256_sub_epi16(s6, d6), 1), a);
		return _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(d6, product), _mm256_set1_epi16(32)), 6);
	}

	// Eight pixels blended: the low halves of each 128-bit lane hold pixels 0, 1, 4 and 5, the high halves 2, 3, 6
	// and 7, as the alphas spread by spread_alphas are laid out.
	__m256i blend_octet(const __m256i d, const __m256i s6_lo, const __m256i s6_hi, const __m256i a_lo,
	                    const __m256i a_hi)
	{
		const auto zero = _mm256_setzero_si256();
		const auto lo = blend_lanes(_mm256_unpacklo_epi8(d, zero), s6_lo, a_lo);
		const auto hi = blend_lanes(_mm256_unpackhi_epi8(d, zero), s6_hi, a_hi);
		return _mm256_or_si256(_mm256_packus_epi16(lo, hi), _mm256_set1_epi32(static_cast<int>(0xff000000u)));
	}

	void spread_alphas(const __m128i a8, __m256i& lo, __m256i& hi)
	{
		const auto first = _mm_unpacklo_epi16(a8, a8);
		const auto second = _mm_unpackhi_epi16(a8, a8);
		lo = _mm256_setr_m128i(_mm_unpacklo_epi32(first, first), _mm_unpacklo_epi32(second, second));
		hi = _mm256_setr_m128i(_mm_unpackhi_epi32(first, first), _mm_unpackhi_epi32(second, second));
	}

	// Eight sixteen-bit flags as a 32-bit mask a pixel, in pixel order.
	__m256i pixel_mask(const __m128i flags)
	{
		return _mm256_setr_m128i(_mm_unpacklo_epi16(flags, flags), _mm_unpackhi_epi16(flags, flags));
	}

	__m256i select(const __m256i mask, const __m256i yes, const __m256i no)
	{
		return _mm256_blendv_epi8(no, yes, mask);
	}

	// Pixels whose alpha is nothing left as they were, alpha byte and all, as the plain blends leave them.
	__m256i keep_untouched(const __m256i d, const __m256i a_lo, const __m256i a_hi, const __m256i result)
	{
		const auto zero = _mm256_setzero_si256();
		return select(_mm256_packs_epi16(_mm256_cmpeq_epi16(a_lo, zero), _mm256_cmpeq_epi16(a_hi, zero)), d, result);
	}

	__m256i solid_lanes(const solid& c)
	{
		return _mm256_setr_epi16(c.b6, c.g6, c.r6, 0, c.b6, c.g6, c.r6, 0, c.b6, c.g6, c.r6, 0, c.b6, c.g6, c.r6, 0);
	}

	void avx2_blend_solid(uint32_t* const dst, const int count, const solid& c, const uint32_t a)
	{
		const auto s6 = solid_lanes(c);
		const auto av = _mm256_set1_epi16(static_cast<short>(a));
		auto i = 0;

		for (; i + 8 <= count; i += 8)
		{
			auto* const p = reinterpret_cast<__m256i*>(dst + i);
			_mm256_storeu_si256(p, blend_octet(_mm256_loadu_si256(p), s6, s6, av, av));
		}

		render::raster::sse2().blend_solid(dst + i, count - i, c, a);
	}

	// Eight pixels through their coverage bytes, the colour's lanes, alpha and pixel made once for the draw.
	void mask_octet(uint32_t* const dst, const uint64_t m8, const __m256i s6, const __m128i alpha, const __m256i whole,
	                const bool opaque)
	{
		if (m8 == 0) return;

		auto* const p = reinterpret_cast<__m256i*>(dst);
		if (m8 == ~uint64_t{0} && opaque)
		{
			_mm256_storeu_si256(p, whole);
			return;
		}

		const auto m = _mm_cvtsi64_si128(static_cast<long long>(m8));
		const auto doubled = _mm_unpacklo_epi8(m, m);
		__m256i lo;
		__m256i hi;
		spread_alphas(_mm_mulhi_epu16(doubled, alpha), lo, hi);
		const auto d = _mm256_loadu_si256(p);
		auto result = keep_untouched(d, lo, hi, blend_octet(d, s6, s6, lo, hi));
		if (opaque) result = select(pixel_mask(_mm_cmpeq_epi16(doubled, _mm_set1_epi16(-1))), whole, result);
		_mm256_storeu_si256(p, result);
	}

	// Four pixels through their coverage bytes in the low half of the lanes octets take, as the SSE2 kernel does.
	void mask_quad(uint32_t* const dst, const uint32_t m4, const __m256i s6, const __m128i alpha, const __m256i whole,
	               const bool opaque)
	{
		if (m4 == 0) return;

		auto* const p = reinterpret_cast<__m128i*>(dst);
		if (m4 == 0xffffffffu && opaque)
		{
			_mm_storeu_si128(p, _mm256_castsi256_si128(whole));
			return;
		}

		const auto m = _mm_cvtsi32_si128(static_cast<int>(m4));
		const auto doubled = _mm_unpacklo_epi8(m, m);
		__m256i lo;
		__m256i hi;
		spread_alphas(_mm_mulhi_epu16(doubled, alpha), lo, hi);
		const auto d = _mm256_castsi128_si256(_mm_loadu_si128(p));
		auto result = keep_untouched(d, lo, hi, blend_octet(d, s6, s6, lo, hi));
		if (opaque) result = select(pixel_mask(_mm_cmpeq_epi16(doubled, _mm_set1_epi16(-1))), whole, result);
		_mm_storeu_si128(p, _mm256_castsi256_si128(result));
	}

	// The plain kernel's arithmetic, for the last pixels of a row.
	uint32_t blend_channel(const uint32_t d, const int s6, const int a)
	{
		const auto d6 = static_cast<int>(d) << 6;
		return static_cast<uint32_t>((d6 + (((s6 - d6) * a) >> 15) + 32) >> 6);
	}

	void mask_pixels(uint32_t* const dst, const uint8_t* const coverage, const int count, const solid& c)
	{
		for (auto i = 0; i < count; ++i)
		{
			const uint32_t m = coverage[i];
			if (m == 0) continue;
			if (m == 255 && c.alpha == alpha_one)
			{
				dst[i] = c.pixel;
				continue;
			}

			const auto a = static_cast<int>((m * 257u * c.alpha) >> 16);
			const auto d = dst[i];
			dst[i] = blend_channel(d & 0xff, c.b6, a) | blend_channel(d >> 8 & 0xff, c.g6, a) << 8 |
			         blend_channel(d >> 16 & 0xff, c.r6, a) << 16 | 0xff000000u;
		}
	}

	// A row eight pixels at a time, then four, then one: no call to another kernel for a glyph's narrow rows.
	void mask_row(uint32_t* const dst, const uint8_t* const coverage, const int count, const solid& c, const __m256i s6,
	              const __m128i alpha, const __m256i whole)
	{
		const auto opaque = c.alpha == alpha_one;
		auto i = 0;
		for (; i + 8 <= count; i += 8) mask_octet(dst + i, load_u64(coverage + i), s6, alpha, whole, opaque);

		if (i + 4 <= count)
		{
			mask_quad(dst + i, load_u32(coverage + i), s6, alpha, whole, opaque);
			i += 4;
		}

		mask_pixels(dst + i, coverage + i, count - i, c);
	}

	void avx2_blend_mask(uint32_t* const dst, const uint8_t* const coverage, const int count, const solid& c)
	{
		mask_row(dst, coverage, count, c, solid_lanes(c), _mm_set1_epi16(static_cast<short>(c.alpha)),
		         _mm256_set1_epi32(static_cast<int>(c.pixel)));
	}

	void avx2_blend_mask_rect(uint8_t* const dst, const ptrdiff_t dst_stride, const uint8_t* const coverage,
	                          const ptrdiff_t coverage_stride, const int count, const int rows, const solid& c)
	{
		const auto s6 = solid_lanes(c);
		const auto alpha = _mm_set1_epi16(static_cast<short>(c.alpha));
		const auto whole = _mm256_set1_epi32(static_cast<int>(c.pixel));

		for (auto y = 0; y < rows; ++y)
		{
			mask_row(reinterpret_cast<uint32_t*>(dst + y * dst_stride), coverage + y * coverage_stride, count, c, s6,
			         alpha, whole);
		}
	}

	void split_alphas(const __m128i a8, __m256i& full, __m256i& lo, __m256i& hi)
	{
		full = pixel_mask(_mm_cmpeq_epi16(a8, _mm_set1_epi16(static_cast<short>(0x8000))));
		spread_alphas(_mm_sub_epi16(a8, _mm_srli_epi16(a8, 15)), lo, hi);
	}

	void avx2_blend_alpha(uint32_t* const dst, const uint16_t* const alpha, const int count, const solid& c)
	{
		const auto s6 = solid_lanes(c);
		const auto whole = _mm256_set1_epi32(static_cast<int>(c.pixel));
		auto i = 0;

		for (; i + 8 <= count; i += 8)
		{
			const auto a8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(alpha + i));
			if (_mm_testz_si128(a8, a8)) continue;

			__m256i full;
			__m256i lo;
			__m256i hi;
			split_alphas(a8, full, lo, hi);
			auto* const p = reinterpret_cast<__m256i*>(dst + i);
			const auto d = _mm256_loadu_si256(p);
			_mm256_storeu_si256(p, select(full, whole, keep_untouched(d, lo, hi, blend_octet(d, s6, s6, lo, hi))));
		}

		render::raster::sse2().blend_alpha(dst + i, alpha + i, count - i, c);
	}

	void avx2_blend_pixels(uint32_t* const dst, const uint32_t* const src, const uint16_t* const alpha, const int count)
	{
		const auto zero = _mm256_setzero_si256();
		const auto opaque = _mm256_set1_epi32(static_cast<int>(0xff000000u));
		auto i = 0;

		for (; i + 8 <= count; i += 8)
		{
			const auto a8 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(alpha + i));
			if (_mm_testz_si128(a8, a8)) continue;

			__m256i full;
			__m256i lo;
			__m256i hi;
			split_alphas(a8, full, lo, hi);
			const auto s = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i));
			const auto s6_lo = _mm256_slli_epi16(_mm256_unpacklo_epi8(s, zero), 6);
			const auto s6_hi = _mm256_slli_epi16(_mm256_unpackhi_epi8(s, zero), 6);
			auto* const p = reinterpret_cast<__m256i*>(dst + i);
			const auto d = _mm256_loadu_si256(p);
			const auto blended = keep_untouched(d, lo, hi, blend_octet(d, s6_lo, s6_hi, lo, hi));
			_mm256_storeu_si256(p, select(full, _mm256_or_si256(s, opaque), blended));
		}

		render::raster::sse2().blend_pixels(dst + i, src + i, alpha + i, count - i);
	}

	void avx2_blend_image(uint32_t* const dst, const uint32_t* const src, const int count, const uint32_t a,
	                      const bool has_alpha)
	{
		const auto zero = _mm256_setzero_si256();
		const auto opaque = _mm256_set1_epi32(static_cast<int>(0xff000000u));
		const auto av = _mm256_set1_epi16(static_cast<short>(a));
		auto i = 0;

		if (!has_alpha && a >= alpha_one)
		{
			for (; i < count; ++i) dst[i] = src[i] | 0xff000000u;
			return;
		}

		for (; i + 8 <= count; i += 8)
		{
			const auto s = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i));
			auto* const p = reinterpret_cast<__m256i*>(dst + i);
			const auto s6_lo = _mm256_slli_epi16(_mm256_unpacklo_epi8(s, zero), 6);
			const auto s6_hi = _mm256_slli_epi16(_mm256_unpackhi_epi8(s, zero), 6);

			if (!has_alpha)
			{
				_mm256_storeu_si256(p, blend_octet(_mm256_loadu_si256(p), s6_lo, s6_hi, av, av));
				continue;
			}

			const auto doubled_lo = _mm256_unpacklo_epi8(s, s);
			const auto doubled_hi = _mm256_unpackhi_epi8(s, s);
			const auto lo = _mm256_mulhi_epu16(_mm256_shufflehi_epi16(_mm256_shufflelo_epi16(doubled_lo, 0xff), 0xff),
			                                   av);
			const auto hi = _mm256_mulhi_epu16(_mm256_shufflehi_epi16(_mm256_shufflelo_epi16(doubled_hi, 0xff), 0xff),
			                                   av);
			const auto d = _mm256_loadu_si256(p);
			auto result = keep_untouched(d, lo, hi, blend_octet(d, s6_lo, s6_hi, lo, hi));

			if (a == alpha_one) result = select(_mm256_cmpeq_epi32(_mm256_and_si256(s, opaque), opaque), s, result);
			_mm256_storeu_si256(p, result);
		}

		render::raster::sse2().blend_image(dst + i, src + i, count - i, a, has_alpha);
	}

	__m128 load_pixel_ps(const uint8_t* const p)
	{
		return _mm_cvtepi32_ps(_mm_cvtepu8_epi32(_mm_cvtsi32_si128(static_cast<int>(load_u32(p)))));
	}

	template <int Taps>
	void avx2_filter_row_taps(float* const out, const uint8_t* const row, const int* const offsets,
	                          const float* const weights, const int count)
	{
		auto i = 0;

		for (; i + 2 <= count; i += 2)
		{
			auto acc = _mm256_setzero_ps();

			for (auto t = 0; t < Taps; ++t)
			{
				const auto first = _mm_cvtsi32_si128(static_cast<int>(load_u32(row + offsets[i * Taps + t])));
				const auto second = _mm_cvtsi32_si128(static_cast<int>(load_u32(row + offsets[(i + 1) * Taps + t])));
				const auto pixels = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_unpacklo_epi32(first, second)));
				const auto w = _mm256_setr_m128(_mm_set1_ps(weights[i * Taps + t]),
				                                _mm_set1_ps(weights[(i + 1) * Taps + t]));
				acc = _mm256_add_ps(acc, _mm256_mul_ps(pixels, w));
			}

			_mm256_storeu_ps(out + static_cast<ptrdiff_t>(i) * 4, acc);
		}

		for (; i < count; ++i)
		{
			auto acc = _mm_setzero_ps();
			for (auto t = 0; t < Taps; ++t)
				acc = _mm_add_ps(acc, _mm_mul_ps(load_pixel_ps(row + offsets[i * Taps + t]),
				                                 _mm_set1_ps(weights[i * Taps + t])));
			_mm_storeu_ps(out + static_cast<ptrdiff_t>(i) * 4, acc);
		}
	}

	void avx2_filter_row(float* const out, const uint8_t* const row, const int* const offsets,
	                     const float* const weights, const int taps, const int count)
	{
		if (taps == 2) avx2_filter_row_taps<2>(out, row, offsets, weights, count);
		else if (taps == 4) avx2_filter_row_taps<4>(out, row, offsets, weights, count);
		else render::raster::sse2().filter_row(out, row, offsets, weights, taps, count);
	}

	uint16_t filtered_alpha(const float a, const float scale, const bool has_alpha)
	{
		const auto v = (has_alpha ? a * scale : scale) + 0.5f;
		const auto i = static_cast<int>(v);
		return static_cast<uint16_t>(i < 0 ? 0 : (i > static_cast<int>(alpha_one) ? alpha_one : i));
	}

	uint32_t column_pixel(const __m128 acc, uint16_t* const alpha, const int i, const float scale, const bool has_alpha)
	{
		const auto ints = _mm_cvttps_epi32(acc);
		const auto words = _mm_packs_epi32(ints, ints);
		auto pixel = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(words, words)));
		if (alpha)
			alpha[i] = filtered_alpha(_mm_cvtss_f32(_mm_shuffle_ps(acc, acc, _MM_SHUFFLE(3, 3, 3, 3))), scale,
			                          has_alpha);
		else pixel |= 0xff000000u;
		return pixel;
	}

	template <int Taps>
	void avx2_filter_column_opaque(uint32_t* const out, const float* const* const rows, const float* const weights,
	                               const int count)
	{
		const auto zero = _mm256_setzero_ps();
		const auto max_val = _mm256_set1_ps(255.0f);
		const auto opaque_mask = _mm_set1_epi32(static_cast<int>(0xff000000u));
		__m256 w[Taps];
		for (auto j = 0; j < Taps; ++j) w[j] = _mm256_set1_ps(weights[j]);

		auto i = 0;

		for (; i + 4 <= count; i += 4)
		{
			const auto off0 = static_cast<ptrdiff_t>(i) * 4;
			const auto off1 = off0 + 8;
			auto acc0 = _mm256_mul_ps(_mm256_loadu_ps(rows[0] + off0), w[0]);
			auto acc1 = _mm256_mul_ps(_mm256_loadu_ps(rows[0] + off1), w[0]);
			for (auto j = 1; j < Taps; ++j)
			{
				acc0 = _mm256_add_ps(acc0, _mm256_mul_ps(_mm256_loadu_ps(rows[j] + off0), w[j]));
				acc1 = _mm256_add_ps(acc1, _mm256_mul_ps(_mm256_loadu_ps(rows[j] + off1), w[j]));
			}

			acc0 = _mm256_min_ps(_mm256_max_ps(acc0, zero), max_val);
			acc1 = _mm256_min_ps(_mm256_max_ps(acc1, zero), max_val);

			const auto i0 = _mm256_cvttps_epi32(acc0);
			const auto i1 = _mm256_cvttps_epi32(acc1);
			// _mm256_packs_epi32 packs within each 128-bit lane: [p0, p2 | p1, p3] -> permute to [p0, p1, p2, p3].
			const auto words = _mm256_permute4x64_epi64(_mm256_packs_epi32(i0, i1), _MM_SHUFFLE(3, 1, 2, 0));
			const auto bytes = _mm_packus_epi16(_mm256_castsi256_si128(words), _mm256_extracti128_si256(words, 1));
			_mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), _mm_or_si128(bytes, opaque_mask));
		}

		for (; i < count; ++i)
		{
			auto acc = _mm_mul_ps(_mm_loadu_ps(rows[0] + static_cast<ptrdiff_t>(i) * 4), _mm256_castps256_ps128(w[0]));
			for (auto j = 1; j < Taps; ++j)
				acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(rows[j] + static_cast<ptrdiff_t>(i) * 4),
				                                 _mm256_castps256_ps128(w[j])));
			acc = _mm_min_ps(_mm_max_ps(acc, _mm_setzero_ps()), _mm_set1_ps(255.0f));
			out[i] = column_pixel(acc, nullptr, i, 0.0f, false);
		}
	}

	void avx2_filter_column(uint32_t* const out, uint16_t* const alpha, const float* const* const rows,
	                        const float* const weights, const int taps, const int count, const float scale,
	                        const bool has_alpha)
	{
		if (!alpha)
		{
			if (taps == 2)
			{
				avx2_filter_column_opaque<2>(out, rows, weights, count);
				return;
			}
			if (taps == 4)
			{
				avx2_filter_column_opaque<4>(out, rows, weights, count);
				return;
			}
		}

		auto i = 0;

		for (; i + 2 <= count; i += 2)
		{
			auto acc = _mm256_setzero_ps();
			for (auto j = 0; j < taps; ++j)
				acc = _mm256_add_ps(acc, _mm256_mul_ps(_mm256_loadu_ps(rows[j] + static_cast<ptrdiff_t>(i) * 4),
				                                       _mm256_set1_ps(weights[j])));

			acc = _mm256_min_ps(_mm256_max_ps(acc, _mm256_setzero_ps()), _mm256_set1_ps(255.0f));
			out[i] = column_pixel(_mm256_castps256_ps128(acc), alpha, i, scale, has_alpha);
			out[i + 1] = column_pixel(_mm256_extractf128_ps(acc, 1), alpha, i + 1, scale, has_alpha);
		}

		for (; i < count; ++i)
		{
			auto acc = _mm_setzero_ps();
			for (auto j = 0; j < taps; ++j)
				acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(rows[j] + static_cast<ptrdiff_t>(i) * 4),
				                                 _mm_set1_ps(weights[j])));

			acc = _mm_min_ps(_mm_max_ps(acc, _mm_setzero_ps()), _mm_set1_ps(255.0f));
			out[i] = column_pixel(acc, alpha, i, scale, has_alpha);
		}
	}

	__m128i pack_bgr(const __m128i b, const __m128i g, const __m128i r)
	{
		const auto bytes = _mm_packus_epi16(_mm_packs_epi32(b, g), _mm_packs_epi32(r, _mm_set1_epi32(255)));
		const auto bg = _mm_unpacklo_epi8(bytes, _mm_srli_si128(bytes, 4));
		const auto ra = _mm_unpacklo_epi8(_mm_srli_si128(bytes, 8), _mm_srli_si128(bytes, 12));
		return _mm_unpacklo_epi16(bg, ra);
	}

	// Eight pixels from their luma and the four chroma pairs they share, already in floats.
	void convert_yuv8(uint32_t* const dst, const __m256 y, const __m256 chroma, const float* const m)
	{
		const auto u = _mm256_permutevar8x32_ps(chroma, _mm256_setr_epi32(0, 0, 2, 2, 4, 4, 6, 6));
		const auto v = _mm256_permutevar8x32_ps(chroma, _mm256_setr_epi32(1, 1, 3, 3, 5, 5, 7, 7));
		const auto scale = _mm256_set1_ps(255.0f);
		const auto half = _mm256_set1_ps(0.5f);

		const auto channel = [&](const int row)
		{
			auto f = _mm256_mul_ps(_mm256_set1_ps(m[row * 4 + 0]), y);
			f = _mm256_add_ps(f, _mm256_mul_ps(_mm256_set1_ps(m[row * 4 + 1]), u));
			f = _mm256_add_ps(f, _mm256_mul_ps(_mm256_set1_ps(m[row * 4 + 2]), v));
			f = _mm256_add_ps(f, _mm256_set1_ps(m[row * 4 + 3]));
			return _mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(f, scale), half));
		};

		const auto b = channel(2);
		const auto g = channel(1);
		const auto r = channel(0);
		_mm_storeu_si128(reinterpret_cast<__m128i*>(dst),
		                 pack_bgr(_mm256_castsi256_si128(b), _mm256_castsi256_si128(g), _mm256_castsi256_si128(r)));
		_mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 4),
		                 pack_bgr(_mm256_extracti128_si256(b, 1), _mm256_extracti128_si256(g, 1),
		                          _mm256_extracti128_si256(r, 1)));
	}

	void nv12_octets(uint32_t* const dst, const uint8_t* const luma, const uint8_t* const chroma, const int octets,
	                 const float* const m, const float norm)
	{
		const auto n = _mm256_set1_ps(norm);

		for (auto o = 0; o < octets; ++o)
		{
			const auto x = o * 8;
			const auto y = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(
											 _mm_loadl_epi64(reinterpret_cast<const __m128i*>(luma + x)))),
			                             n);
			const auto c = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(
											 _mm_loadl_epi64(reinterpret_cast<const __m128i*>(chroma + x)))),
			                             n);
			convert_yuv8(dst + x, y, c, m);
		}
	}

	void p010_octets(uint32_t* const dst, const uint16_t* const luma, const uint16_t* const chroma, const int octets,
	                 const float* const m, const float norm)
	{
		const auto n = _mm256_set1_ps(norm);

		for (auto o = 0; o < octets; ++o)
		{
			const auto x = o * 8;
			const auto y = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(
											 _mm_loadu_si128(reinterpret_cast<const __m128i*>(luma + x)))),
			                             n);
			const auto c = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu16_epi32(
											 _mm_loadu_si128(reinterpret_cast<const __m128i*>(chroma + x)))),
			                             n);
			convert_yuv8(dst + x, y, c, m);
		}
	}

	// The last few pixels of a row copied out to a whole octet, so they take the arithmetic every other pixel took.
	template <typename Sample, typename Convert>
	void octet_tail(uint32_t* const dst, const Sample* const luma, const Sample* const chroma, const int count,
	                Convert&& convert)
	{
		if (count <= 0) return;
		Sample y[8] = {};
		Sample c[10] = {};
		uint32_t out[8];
		memcpy(y, luma, sizeof(Sample) * static_cast<size_t>(count));
		memcpy(c, chroma, sizeof(Sample) * static_cast<size_t>((count + 1) / 2 * 2));
		convert(out, y, c);
		memcpy(dst, out, sizeof(uint32_t) * static_cast<size_t>(count));
	}

	void avx2_nv12_row(uint32_t* const dst, const uint8_t* const luma, const uint8_t* const chroma, const int count,
	                   const float* const m, const float norm)
	{
		const auto whole = count / 8;
		nv12_octets(dst, luma, chroma, whole, m, norm);
		const auto done = whole * 8;
		octet_tail(dst + done, luma + done, chroma + done, count - done,
		           [&](uint32_t* const out, const uint8_t* const y, const uint8_t* const c)
		{ nv12_octets(out, y, c, 1, m, norm); });
	}

	void avx2_p010_row(uint32_t* const dst, const uint16_t* const luma, const uint16_t* const chroma, const int count,
	                   const float* const m, const float norm)
	{
		const auto whole = count / 8;
		p010_octets(dst, luma, chroma, whole, m, norm);
		const auto done = whole * 8;
		octet_tail(dst + done, luma + done, chroma + done, count - done,
		           [&](uint32_t* const out, const uint16_t* const y, const uint16_t* const c)
		{ p010_octets(out, y, c, 1, m, norm); });
	}

	// Constant, so nothing compiled for AVX2 runs before the processor has been asked.
	constexpr render::raster::kernels avx2_kernels{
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
	};
}

const render::raster::kernels& render::raster::avx2()
{
	return avx2_kernels;
}

#endif

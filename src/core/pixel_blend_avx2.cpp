// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: AVX2 implementations for the runtime-dispatched BGRA blend operations.

#include "libdesktop/core.h"

#include <immintrin.h>

namespace
{
	__m256i divide_by_255(const __m256i value)
	{
		return _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(value, _mm256_set1_epi16(1)),
		                                          _mm256_srli_epi16(value, 8)),
		                         8);
	}
}

namespace core
{
	void blend_constant_bgra_avx2(const std::span<uint32_t> pixels, const color32 foreground)
	{
		const __m256i zero = _mm256_setzero_si256();
		const __m256i alpha = _mm256_set1_epi16(static_cast<short>(get_a(foreground)));
		const __m256i inverse = _mm256_set1_epi16(static_cast<short>(255 - get_a(foreground)));
		const __m256i rounding = _mm256_set1_epi16(127);
		const __m256i foreground_words =
			_mm256_setr_epi16(static_cast<short>(get_b(foreground)), static_cast<short>(get_g(foreground)),
		                      static_cast<short>(get_r(foreground)), 255, static_cast<short>(get_b(foreground)),
		                      static_cast<short>(get_g(foreground)), static_cast<short>(get_r(foreground)), 255,
		                      static_cast<short>(get_b(foreground)), static_cast<short>(get_g(foreground)),
		                      static_cast<short>(get_r(foreground)), 255, static_cast<short>(get_b(foreground)),
		                      static_cast<short>(get_g(foreground)), static_cast<short>(get_r(foreground)), 255);
		const __m256i opaque = _mm256_set1_epi32(static_cast<int>(0xff000000));
		size_t index = 0;
		for (; index + 8 <= pixels.size(); index += 8)
		{
			const __m256i background = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(pixels.data() + index));
			const auto blend = [&](const __m256i words)
			{
				const __m256i sum = _mm256_add_epi16(_mm256_add_epi16(_mm256_mullo_epi16(words, inverse),
				                                                      _mm256_mullo_epi16(foreground_words, alpha)),
				                                     rounding);
				return divide_by_255(sum);
			};
			const __m256i result = _mm256_or_si256(_mm256_packus_epi16(blend(_mm256_unpacklo_epi8(background, zero)),
			                                                           blend(_mm256_unpackhi_epi8(background, zero))),
			                                       opaque);
			_mm256_storeu_si256(reinterpret_cast<__m256i*>(pixels.data() + index), result);
		}
		core::blend_constant_bgra(pixels.subspan(index), foreground, pixel_backend::scalar);
	}

	void interpolate_bgra_avx2(const std::span<const uint32_t> first, const std::span<const uint32_t> second,
	                           const std::span<uint32_t> destination, const uint16_t fraction)
	{
		const __m256i zero = _mm256_setzero_si256();
		const __m256i second_weight = _mm256_set1_epi16(static_cast<short>(fraction));
		const __m256i first_weight = _mm256_set1_epi16(static_cast<short>(256 - fraction));
		const __m256i rounding = _mm256_set1_epi16(128);
		size_t index = 0;
		for (; index + 8 <= destination.size(); index += 8)
		{
			const __m256i first_pixels = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(first.data() + index));
			const __m256i second_pixels = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(second.data() + index));
			const auto interpolate = [&](const __m256i first_words, const __m256i second_words)
			{
				return _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(_mm256_mullo_epi16(first_words,
				                                                                              first_weight),
				                                                           _mm256_mullo_epi16(second_words,
				                                                                              second_weight)),
				                                          rounding),
				                         8);
			};
			const __m256i result = _mm256_packus_epi16(interpolate(_mm256_unpacklo_epi8(first_pixels, zero),
			                                                       _mm256_unpacklo_epi8(second_pixels, zero)),
			                                           interpolate(_mm256_unpackhi_epi8(first_pixels, zero),
			                                                       _mm256_unpackhi_epi8(second_pixels, zero)));
			_mm256_storeu_si256(reinterpret_cast<__m256i*>(destination.data() + index), result);
		}
		core::interpolate_bgra(first.subspan(index), second.subspan(index), destination.subspan(index), fraction,
		                       pixel_backend::scalar);
	}

	void bilinear_row_bgra_avx2(uint8_t* dst_row, const uint8_t* row0, const uint8_t* row1, const int* first,
	                            const uint16_t* wx, int wy, int src_w, int dst_w)
	{
		const auto zero = _mm256_setzero_si256();
		const auto v_wy = _mm256_set1_epi32(wy);
		const auto v_iwy = _mm256_set1_epi32(256 - wy);
		const auto v_round = _mm256_set1_epi32(32768);
		const auto max_x = src_w - 1;

		auto x = 0;

		for (; x + 4 <= dst_w; x += 4)
		{
			const auto load4 =
				[&](const uint8_t* const row, const int off0, const int off1, const int off2, const int off3)
			{
				uint32_t p0, p1, p2, p3;
				std::memcpy(&p0, row + off0, 4);
				std::memcpy(&p1, row + off1, 4);
				std::memcpy(&p2, row + off2, 4);
				std::memcpy(&p3, row + off3, 4);
				return _mm_setr_epi32(static_cast<int>(p0), static_cast<int>(p1), static_cast<int>(p2),
				                      static_cast<int>(p3));
			};

			const auto x0_0 = first[x + 0];
			const auto x0_1 = first[x + 1];
			const auto x0_2 = first[x + 2];
			const auto x0_3 = first[x + 3];
			const auto x1_0 = x0_0 < max_x ? x0_0 + 1 : max_x;
			const auto x1_1 = x0_1 < max_x ? x0_1 + 1 : max_x;
			const auto x1_2 = x0_2 < max_x ? x0_2 + 1 : max_x;
			const auto x1_3 = x0_3 < max_x ? x0_3 + 1 : max_x;

			const auto t0 = _mm256_cvtepu8_epi16(load4(row0, x0_0 * 4, x0_1 * 4, x0_2 * 4, x0_3 * 4));
			const auto t1 = _mm256_cvtepu8_epi16(load4(row0, x1_0 * 4, x1_1 * 4, x1_2 * 4, x1_3 * 4));
			const auto b0 = _mm256_cvtepu8_epi16(load4(row1, x0_0 * 4, x0_1 * 4, x0_2 * 4, x0_3 * 4));
			const auto b1 = _mm256_cvtepu8_epi16(load4(row1, x1_0 * 4, x1_1 * 4, x1_2 * 4, x1_3 * 4));

			const auto w0 = static_cast<short>(wx[x + 0]);
			const auto w1 = static_cast<short>(wx[x + 1]);
			const auto w2 = static_cast<short>(wx[x + 2]);
			const auto w3 = static_cast<short>(wx[x + 3]);
			const auto v_wx = _mm256_setr_epi16(w0, w0, w0, w0, w1, w1, w1, w1, w2, w2, w2, w2, w3, w3, w3, w3);
			const auto v_iwx = _mm256_sub_epi16(_mm256_set1_epi16(256), v_wx);

			const auto top16 = _mm256_add_epi16(_mm256_mullo_epi16(t0, v_iwx), _mm256_mullo_epi16(t1, v_wx));
			const auto bot16 = _mm256_add_epi16(_mm256_mullo_epi16(b0, v_iwx), _mm256_mullo_epi16(b1, v_wx));

			const auto blend32 = [&](const __m128i top_half, const __m128i bot_half)
			{
				const auto t32 = _mm256_cvtepu16_epi32(top_half);
				const auto b32 = _mm256_cvtepu16_epi32(bot_half);
				const auto sum = _mm256_add_epi32(_mm256_add_epi32(_mm256_mullo_epi32(t32, v_iwy),
				                                                   _mm256_mullo_epi32(b32, v_wy)),
				                                  v_round);
				return _mm256_srli_epi32(sum, 16);
			};

			const auto lo = blend32(_mm256_castsi256_si128(top16), _mm256_castsi256_si128(bot16));
			const auto hi = blend32(_mm256_extracti128_si256(top16, 1), _mm256_extracti128_si256(bot16, 1));
			const auto packed16 = _mm256_packus_epi32(lo, hi);
			const auto ordered16 = _mm256_permute4x64_epi64(packed16, _MM_SHUFFLE(3, 1, 2, 0));
			const auto bytes = _mm_packus_epi16(_mm256_castsi256_si128(ordered16),
			                                    _mm256_extracti128_si256(ordered16, 1));
			(void)zero;
			_mm_storeu_si128(reinterpret_cast<__m128i*>(dst_row + static_cast<ptrdiff_t>(x) * 4), bytes);
		}

		for (; x < dst_w; ++x)
		{
			const auto x0 = first[x] * 4;
			const auto x1 = (first[x] < max_x ? first[x] + 1 : max_x) * 4;
			const auto w = static_cast<int>(wx[x]);

			for (auto c = 0; c < 4; ++c)
			{
				const auto top = row0[x0 + c] * (256 - w) + row0[x1 + c] * w;
				const auto bottom = row1[x0 + c] * (256 - w) + row1[x1 + c] * w;
				dst_row[x * 4 + c] = static_cast<uint8_t>((top * (256 - wy) + bottom * wy + 32768) >> 16);
			}
		}
	}
}

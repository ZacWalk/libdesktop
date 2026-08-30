// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The software renderer's pixel kernels - the row operations its primitives spend their time in - in plain
// C++, SSE2, AVX2 and NEON, the best the processor runs chosen once. The blends are integer arithmetic every
// implementation does alike, and the filters and colour conversions take each pixel through the same float operations
// wherever it lies in a row, so a pixel's value never depends on how its row was cut: a clipped canvas draws exactly
// what the whole one does. Only the destination's colour is blended here: a destination with alpha of its own is the
// canvas's scalar business.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace render::raster
{
	// Alphas are in 32768ths: 0 leaves a pixel alone and 32768 replaces it.
	constexpr uint32_t alpha_one = 32768;

	// A straight colour as the blends take it: its opaque pixel, each channel rounded to a byte, and its channels in
	// 64ths of a level, so a blend rounds once, at the end.
	struct solid
	{
		uint32_t pixel = 0xff000000u;
		int16_t b6 = 0;
		int16_t g6 = 0;
		int16_t r6 = 0;
		// The colour's own alpha, in 32768ths.
		uint16_t alpha = 0;
	};

	// An alpha from 0 to 1 in 32768ths, rounded and held to the range.
	inline uint32_t to_alpha(const float a)
	{
		if (!(a > 0.0f)) return 0;
		if (a >= 1.0f) return alpha_one;
		const auto i = static_cast<uint32_t>(a * 32768.0f + 0.5f);
		return i > alpha_one ? alpha_one : i;
	}

	// Channels and alpha from 0 to 1, held to it; each channel's byte rounds as render::to_byte does.
	solid make_solid(float r, float g, float b, float a);

	// The rows the software canvas blends, filters and converts. dst rows are 32-bit BGRA, opaque: what is written
	// keeps alpha 255.
	struct kernels
	{
		const char* name = "";

		// The colour at a, from 1 to 32767, over each pixel.
		void (*blend_solid)(uint32_t* dst, int count, const solid& c, uint32_t a) = nullptr;
		// The colour at its alpha times each coverage byte, 255 being whole: a glyph's mask.
		void (*blend_mask)(uint32_t* dst, const uint8_t* coverage, int count, const solid& c) = nullptr;
		// blend_mask down rows of count pixels, each dst_stride and coverage_stride bytes after the last: a glyph.
		void (*blend_mask_rect)(uint8_t* dst, ptrdiff_t dst_stride, const uint8_t* coverage, ptrdiff_t coverage_stride,
		                        int count, int rows, const solid& c) = nullptr;
		// The colour at each pixel's alpha, from 0 to 32768.
		void (*blend_alpha)(uint32_t* dst, const uint16_t* alpha, int count, const solid& c) = nullptr;
		// Each source pixel's colour at its alpha, from 0 to 32768.
		void (*blend_pixels)(uint32_t* dst, const uint32_t* src, const uint16_t* alpha, int count) = nullptr;
		// Each source pixel at a, from 1 to 32768, times its own alpha byte where has_alpha.
		void (*blend_image)(uint32_t* dst, const uint32_t* src, int count, uint32_t a, bool has_alpha) = nullptr;

		// One source row filtered across into four floats a pixel: pixel i is the sum, over its taps, of the source
		// pixel at byte offset offsets[i * taps + t] times weights[i * taps + t], added in tap order. taps is 2 or 4.
		void (*filter_row)(float* out, const uint8_t* row, const int* offsets, const float* weights, int taps,
		                   int count) = nullptr;
		// Rows from filter_row filtered down into pixels: rows[j] times weights[j], added in row order, held to 0 to
		// 255 and truncated. With alpha null the pixels are opaque; otherwise each one's alpha, in 32768ths, is scale
		// times its filtered alpha where has_alpha, or scale alone, scale being 32768 times the draw's alpha over 255
		// and 32768 respectively.
		void (*filter_column)(uint32_t* out, uint16_t* alpha, const float* const* rows, const float* weights, int taps,
		                      int count, float scale, bool has_alpha) = nullptr;

		// One row of a 4:2:0 picture to opaque BGRA: each pixel's luma with the chroma pair of its column pair, through
		// the affine matrix compute_yuv_matrix builds, each sample scaled by norm first.
		void (*nv12_row)(uint32_t* dst, const uint8_t* luma, const uint8_t* chroma, int count, const float* matrix,
		                 float norm) = nullptr;
		void (*p010_row)(uint32_t* dst, const uint16_t* luma, const uint16_t* chroma, int count, const float* matrix,
		                 float norm) = nullptr;
	};

	// The best this processor runs.
	const kernels& best();

	// Every implementation this processor runs, the plain one first: what a test holds the others to.
	std::span<const kernels* const> available();

	// The implementations built for this processor family, whether or not it runs them.
	const kernels& plain();
#if defined(_M_X64) || defined(__x86_64__)
	const kernels& sse2();
	const kernels& avx2();
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
	const kernels& neon();
#endif
}

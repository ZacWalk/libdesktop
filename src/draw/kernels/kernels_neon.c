// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the NEON pixel kernels, the arm64 baseline, four pixels a step (eight for the YUV rows). Each lane takes the
// plain set's arithmetic, so the bytes are the same; a remainder is the plain set's. interpolate and blend_constant
// have no NEON form in core, so they are written here to the plain set's arithmetic.

#include "../kernels.h"

#include <arm_neon.h>
#include <string.h>

typedef struct neon_pair
{
	int16x8_t lo;
	int16x8_t hi;
} neon_pair;

static uint32_t neon_load32(const void* p)
{
	uint32_t v;
	memcpy(&v, p, sizeof v);
	return v;
}

static uint8x16_t neon_bytes(const void* p)
{
	return vld1q_u8((const uint8_t*)p);
}

static void neon_put(void* p, const uint8x16_t v)
{
	vst1q_u8((uint8_t*)p, v);
}

static int16x8_t neon_widen(const uint8x8_t bytes)
{
	return vreinterpretq_s16_u16(vmovl_u8(bytes));
}

// Channels of two pixels in sixteen-bit lanes: vqdmulh doubles the product before its high half, which is the 32768ths
// the plain set divides by.
static int16x8_t neon_blend_lanes(const int16x8_t d, const int16x8_t s6, const int16x8_t a)
{
	const int16x8_t d6 = vshlq_n_s16(d, 6);
	const int16x8_t product = vqdmulhq_s16(vsubq_s16(s6, d6), a);
	return vshrq_n_s16(vaddq_s16(vaddq_s16(d6, product), vdupq_n_s16(32)), 6);
}

// Four pixels blended: lo takes pixels 0 and 1, hi pixels 2 and 3, each with its own towards and alpha.
static uint8x16_t neon_blend_quad(const uint8x16_t d, const int16x8_t s6_lo, const int16x8_t s6_hi,
                                  const int16x8_t a_lo, const int16x8_t a_hi)
{
	const int16x8_t lo = neon_blend_lanes(neon_widen(vget_low_u8(d)), s6_lo, a_lo);
	const int16x8_t hi = neon_blend_lanes(neon_widen(vget_high_u8(d)), s6_hi, a_hi);
	const uint8x16_t packed = vcombine_u8(vqmovun_s16(lo), vqmovun_s16(hi));
	return vorrq_u8(packed, vreinterpretq_u8_u32(vdupq_n_u32(0xff000000u)));
}

// Four alphas, one a pixel, each across its pixel's four lanes: pixels 0 and 1 in lo, 2 and 3 in hi.
static neon_pair neon_spread(const uint16x4_t a4)
{
	neon_pair p;
	p.lo = vreinterpretq_s16_u16(vcombine_u16(vdup_lane_u16(a4, 0), vdup_lane_u16(a4, 1)));
	p.hi = vreinterpretq_s16_u16(vcombine_u16(vdup_lane_u16(a4, 2), vdup_lane_u16(a4, 3)));
	return p;
}

// Four one-bit-per-pixel flags, each as the four bytes of its pixel, in pixel order.
static uint8x16_t neon_pixel_bytes(const uint16x4_t flags)
{
	const uint16x4x2_t pairs = vzip_u16(flags, flags);
	return vreinterpretq_u8_u16(vcombine_u16(pairs.val[0], pairs.val[1]));
}

// Pixels whose alpha is zero keep the destination, alpha byte and all, as the plain set leaves them.
static uint8x16_t neon_keep_zero_alpha(const uint8x16_t d, const int16x8_t a_lo, const int16x8_t a_hi,
                                       const uint8x16_t result)
{
	const int16x8_t zero = vdupq_n_s16(0);
	const uint8x16_t none = vcombine_u8(vmovn_u16(vceqq_s16(a_lo, zero)), vmovn_u16(vceqq_s16(a_hi, zero)));
	return vbslq_u8(none, d, result);
}

static int16x8_t neon_solid_lanes(const draw_solid* c)
{
	const int16_t lanes[8] = {c->b6, c->g6, c->r6, 0, c->b6, c->g6, c->r6, 0};
	return vld1q_s16(lanes);
}

// A coverage byte times an alpha, four pixels at a time: the high half of the product, as the plain set takes it.
static uint16x4_t neon_scale(const uint16x4_t doubled, const uint16_t a)
{
	return vshrn_n_u32(vmull_u16(doubled, vdup_n_u16(a)), 16);
}

// The four coverage bytes, each across its pixel's four bytes.
static uint8x16_t neon_each_coverage(const uint8x8_t m)
{
	const uint8x8_t pairs = vzip_u8(m, m).val[0];
	const uint8x8x2_t each = vzip_u8(pairs, pairs);
	return vcombine_u8(each.val[0], each.val[1]);
}

static void neon_blend_solid_n(uint32_t* restrict dst, size_t count, const draw_solid* restrict c, uint32_t a)
{
	const int16x8_t s6 = neon_solid_lanes(c);
	const int16x8_t av = vdupq_n_s16((int16_t)a);
	size_t i = 0;
	for (; i + 4 <= count; i += 4)
	{
		neon_put(dst + i, neon_blend_quad(neon_bytes(dst + i), s6, s6, av, av));
	}
	if (i < count)
	{
		draw_kernels_plain()->blend_solid(ld_slice_u32_make(dst + i, count - i), c, a);
	}
}

// A row of bytes under coverage: four pixels a step, the plain set for the rest.
static void neon_mask_row(uint8_t* restrict dst, const uint8_t* restrict coverage, size_t count,
                          const draw_solid* restrict c)
{
	const int16x8_t s6 = neon_solid_lanes(c);
	const uint8x16_t whole = vreinterpretq_u8_u32(vdupq_n_u32(c->pixel));
	const bool opaque = c->alpha == DRAW_ALPHA_ONE;
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		const uint32_t m4 = neon_load32(coverage + i);
		if (m4 == 0)
		{
			continue;
		}
		if (m4 == 0xffffffffu && opaque)
		{
			neon_put(dst + 4 * i, whole);
			continue;
		}

		const uint8x8_t m = vreinterpret_u8_u32(vdup_n_u32(m4));
		const uint16x4_t doubled = vreinterpret_u16_u8(vzip_u8(m, m).val[0]);
		const neon_pair scaled = neon_spread(neon_scale(doubled, (uint16_t)c->alpha));
		const uint8x16_t each = neon_each_coverage(m);
		const uint8x16_t d = neon_bytes(dst + 4 * i);
		// Zero coverage keeps the pixel, whatever its scaled alpha, as the plain set keeps it.
		uint8x16_t result = vbslq_u8(vceqq_u8(each, vdupq_n_u8(0)), d,
		                             neon_blend_quad(d, s6, s6, scaled.lo, scaled.hi));
		if (opaque)
		{
			result = vbslq_u8(vceqq_u8(each, vdupq_n_u8(255)), whole, result);
		}
		neon_put(dst + 4 * i, result);
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_mask_rect(ld_slice_u8_make(dst + 4 * i, 4 * (count - i)), 0,
		                                      ld_view_u8_make(coverage + i, count - i), 0, count - i, 1, c);
	}
}

static void neon_blend_mask_n(uint32_t* restrict dst, const uint8_t* restrict coverage, size_t count,
                              const draw_solid* restrict c)
{
	neon_mask_row((uint8_t*)dst, coverage, count, c);
}

static void neon_blend_mask_rect_n(uint8_t* restrict dst, ptrdiff_t dst_stride, const uint8_t* restrict coverage,
                                   ptrdiff_t coverage_stride, size_t count, size_t rows, const draw_solid* restrict c)
{
	for (size_t y = 0; y < rows; ++y)
	{
		neon_mask_row(dst + (ptrdiff_t)y * dst_stride, coverage + (ptrdiff_t)y * coverage_stride, count, c);
	}
}

// Four alphas: the pixels at 32768 as a full mask, and the rest spread for the blend.
static void neon_blend_alpha_n(uint32_t* restrict dst, const uint16_t* restrict alpha, size_t count,
                               const draw_solid* restrict c)
{
	const int16x8_t s6 = neon_solid_lanes(c);
	const uint8x16_t whole = vreinterpretq_u8_u32(vdupq_n_u32(c->pixel));
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		const uint16x4_t a4 = vld1_u16(alpha + i);
		if (vget_lane_u64(vreinterpret_u64_u16(a4), 0) == 0)
		{
			continue;
		}

		const uint8x16_t full = neon_pixel_bytes(vceq_u16(a4, vdup_n_u16(0x8000)));
		const neon_pair s = neon_spread(vsub_u16(a4, vshr_n_u16(a4, 15)));
		const uint8x16_t d = neon_bytes(dst + i);
		neon_put(dst + i,
		         vbslq_u8(full, whole, neon_keep_zero_alpha(d, s.lo, s.hi, neon_blend_quad(d, s6, s6, s.lo, s.hi))));
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_alpha(ld_slice_u32_make(dst + i, count - i), ld_view_u16_make(alpha + i, count - i),
		                                  c);
	}
}

static void neon_blend_pixels_n(uint32_t* restrict dst, const uint32_t* restrict src, const uint16_t* restrict alpha,
                                size_t count)
{
	const uint8x16_t opaque = vreinterpretq_u8_u32(vdupq_n_u32(0xff000000u));
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		const uint16x4_t a4 = vld1_u16(alpha + i);
		if (vget_lane_u64(vreinterpret_u64_u16(a4), 0) == 0)
		{
			continue;
		}

		const uint8x16_t full = neon_pixel_bytes(vceq_u16(a4, vdup_n_u16(0x8000)));
		const neon_pair s_alpha = neon_spread(vsub_u16(a4, vshr_n_u16(a4, 15)));
		const uint8x16_t s = neon_bytes(src + i);
		const int16x8_t s6_lo = vshlq_n_s16(neon_widen(vget_low_u8(s)), 6);
		const int16x8_t s6_hi = vshlq_n_s16(neon_widen(vget_high_u8(s)), 6);
		const uint8x16_t d = neon_bytes(dst + i);
		const uint8x16_t blended = neon_keep_zero_alpha(d, s_alpha.lo, s_alpha.hi,
		                                                neon_blend_quad(d, s6_lo, s6_hi, s_alpha.lo, s_alpha.hi));
		neon_put(dst + i, vbslq_u8(full, vorrq_u8(s, opaque), blended));
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_pixels(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i),
		                                   ld_view_u16_make(alpha + i, count - i));
	}
}

static void neon_blend_image_n(uint32_t* restrict dst, const uint32_t* restrict src, size_t count, uint32_t a,
                               bool has_alpha)
{
	const int16x8_t av = vdupq_n_s16((int16_t)a);
	size_t i = 0;

	if (!has_alpha && a >= (uint32_t)DRAW_ALPHA_ONE)
	{
		const uint8x16_t opaque = vreinterpretq_u8_u32(vdupq_n_u32(0xff000000u));
		for (; i + 4 <= count; i += 4)
		{
			neon_put(dst + i, vorrq_u8(neon_bytes(src + i), opaque));
		}
		for (; i < count; ++i)
		{
			dst[i] = src[i] | 0xff000000u;
		}
		return;
	}

	for (; i + 4 <= count; i += 4)
	{
		const uint8x16_t s = neon_bytes(src + i);
		const int16x8_t s6_lo = vshlq_n_s16(neon_widen(vget_low_u8(s)), 6);
		const int16x8_t s6_hi = vshlq_n_s16(neon_widen(vget_high_u8(s)), 6);

		if (!has_alpha)
		{
			neon_put(dst + i, neon_blend_quad(neon_bytes(dst + i), s6_lo, s6_hi, av, av));
			continue;
		}

		// Each pixel's alpha byte, as sixteen bits, scaled by a.
		const uint16x4_t source_alpha = vmovn_u32(vshrq_n_u32(vreinterpretq_u32_u8(s), 24));
		const neon_pair scaled = neon_spread(neon_scale(vmul_n_u16(source_alpha, 257), (uint16_t)a));
		const uint8x16_t d = neon_bytes(dst + i);
		uint8x16_t result = neon_keep_zero_alpha(d, scaled.lo, scaled.hi,
		                                         neon_blend_quad(d, s6_lo, s6_hi, scaled.lo, scaled.hi));

		if (a == (uint32_t)DRAW_ALPHA_ONE)
		{
			const uint32x4_t full = vceqq_u32(vandq_u32(vreinterpretq_u32_u8(s), vdupq_n_u32(0xff000000u)),
			                                  vdupq_n_u32(0xff000000u));
			result = vbslq_u8(vreinterpretq_u8_u32(full), s, result);
		}
		neon_put(dst + i, result);
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_image(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i),
		                                  a, has_alpha);
	}
}

// One pixel's four bytes as four floats.
static float32x4_t neon_load_pixel(const uint8_t* p)
{
	const uint8x8_t bytes = vreinterpret_u8_u32(vdup_n_u32(neon_load32(p)));
	return vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(bytes))));
}

static void neon_filter_row_n(float* restrict out, const uint8_t* restrict row, size_t row_len,
                              const int32_t* restrict offsets, const float* restrict weights, int32_t taps,
                              size_t count)
{
	(void)row_len; // every offset lies in the row, as neon_filter_row checks
	for (size_t i = 0; i < count; ++i)
	{
		float32x4_t acc = vdupq_n_f32(0.0f);
		for (int32_t t = 0; t < taps; ++t)
		{
			const size_t k = i * (size_t)taps + (size_t)t;
			acc = vaddq_f32(acc, vmulq_n_f32(neon_load_pixel(row + offsets[k]), weights[k]));
		}
		vst1q_f32(out + i * 4, acc);
	}
}

static void neon_filter_column_n(uint32_t* restrict out, uint16_t* restrict alpha, const float* const* restrict rows,
                                 const float* restrict weights, int32_t taps, size_t count, float scale, bool has_alpha)
{
	const float32x4_t zero = vdupq_n_f32(0.0f);
	const float32x4_t top = vdupq_n_f32(255.0f);

	for (size_t i = 0; i < count; ++i)
	{
		float32x4_t acc = vdupq_n_f32(0.0f);
		for (int32_t j = 0; j < taps; ++j)
		{
			acc = vaddq_f32(acc, vmulq_n_f32(vld1q_f32(rows[j] + i * 4), weights[j]));
		}

		acc = vminq_f32(vmaxq_f32(acc, zero), top);
		const uint32x4_t ints = vcvtq_u32_f32(acc);
		const uint8x8_t bytes = vqmovn_u16(vcombine_u16(vqmovn_u32(ints), vqmovn_u32(ints)));
		uint32_t pixel = vget_lane_u32(vreinterpret_u32_u8(bytes), 0);

		if (alpha != NULL)
		{
			alpha[i] = draw_kernel_filtered_alpha(vgetq_lane_f32(acc, 3), scale, has_alpha);
		}
		else
		{
			pixel |= 0xff000000u;
		}
		out[i] = pixel;
	}
}

// One channel of four pixels: row m[0..3] of the matrix, converted with the saturating narrows the plain set clamps by.
static int32x4_t neon_yuv_quad(const float32x4_t y, const float32x4_t u, const float32x4_t v, const float* row)
{
	float32x4_t f = vmulq_n_f32(y, row[0]);
	f = vaddq_f32(f, vmulq_n_f32(u, row[1]));
	f = vaddq_f32(f, vmulq_n_f32(v, row[2]));
	f = vaddq_f32(f, vdupq_n_f32(row[3]));
	return vcvtq_s32_f32(vaddq_f32(vmulq_n_f32(f, 255.0f), vdupq_n_f32(0.5f)));
}

static uint8x8_t neon_yuv_channel(const float32x4_t y_lo, const float32x4_t y_hi, const float32x4_t u_lo,
                                  const float32x4_t u_hi, const float32x4_t v_lo, const float32x4_t v_hi,
                                  const float* row)
{
	const int16x4_t lo = vqmovn_s32(neon_yuv_quad(y_lo, u_lo, v_lo, row));
	const int16x4_t hi = vqmovn_s32(neon_yuv_quad(y_hi, u_hi, v_hi, row));
	return vqmovun_s16(vcombine_s16(lo, hi));
}

// Eight pixels: luma as two quads, widened to 32 bits, and their eight u and v pairs.
static void neon_yuv8(uint32_t* dst, const uint32x4_t y_lo, const uint32x4_t y_hi, const float* chroma, const float* m,
                      float norm)
{
	const float32x4x2_t lo = vld2q_f32(chroma);
	const float32x4x2_t hi = vld2q_f32(chroma + 8);
	const float32x4_t yl = vmulq_n_f32(vcvtq_f32_u32(y_lo), norm);
	const float32x4_t yh = vmulq_n_f32(vcvtq_f32_u32(y_hi), norm);

	uint8x8x4_t pixels;
	pixels.val[0] = neon_yuv_channel(yl, yh, lo.val[0], hi.val[0], lo.val[1], hi.val[1], m + 8);
	pixels.val[1] = neon_yuv_channel(yl, yh, lo.val[0], hi.val[0], lo.val[1], hi.val[1], m + 4);
	pixels.val[2] = neon_yuv_channel(yl, yh, lo.val[0], hi.val[0], lo.val[1], hi.val[1], m + 0);
	pixels.val[3] = vdup_n_u8(255);
	vst4_u8((uint8_t*)dst, pixels);
}

static void neon_nv12_row_n(uint32_t* restrict dst, const uint8_t* restrict luma, const float* restrict chroma,
                            size_t count, const float* restrict m, float norm)
{
	const size_t octets = count / 8;

	for (size_t o = 0; o < octets; ++o)
	{
		const size_t x = o * 8;
		const uint16x8_t y16 = vmovl_u8(vld1_u8(luma + x));
		neon_yuv8(dst + x, vmovl_u16(vget_low_u16(y16)), vmovl_u16(vget_high_u16(y16)), chroma + x * 2, m, norm);
	}

	const size_t done = octets * 8;
	if (done < count)
	{
		draw_kernels_plain()->nv12_row(ld_slice_u32_make(dst + done, count - done),
		                               ld_view_u8_make(luma + done, count - done),
		                               ld_view_f32_make(chroma + done * 2, (count - done) * 2), m, norm);
	}
}

static void neon_p010_row_n(uint32_t* restrict dst, const uint16_t* restrict luma, const float* restrict chroma,
                            size_t count, const float* restrict m, float norm)
{
	const size_t octets = count / 8;

	for (size_t o = 0; o < octets; ++o)
	{
		const size_t x = o * 8;
		const uint16x8_t y16 = vld1q_u16(luma + x);
		neon_yuv8(dst + x, vmovl_u16(vget_low_u16(y16)), vmovl_u16(vget_high_u16(y16)), chroma + x * 2, m, norm);
	}

	const size_t done = octets * 8;
	if (done < count)
	{
		draw_kernels_plain()->p010_row(ld_slice_u32_make(dst + done, count - done),
		                               ld_view_u16_make(luma + done, count - done),
		                               ld_view_f32_make(chroma + done * 2, (count - done) * 2), m, norm);
	}
}

static float32x4_t neon_lerp(const float32x4_t a, const float32x4_t c, const float32x4_t t)
{
	return vaddq_f32(a, vmulq_f32(vsubq_f32(c, a), t));
}

// The four RGBA samples of one corner of a cube cell, as floats.
static float32x4_t neon_cube_sample(const uint16_t* p)
{
	return vcvtq_f32_u32(vmovl_u16(vld1_u16(p)));
}

// One axis of four pixels located in the cube, as the plain set locates it: the sample below each signal, held below
// the last, and how far the signal lies towards the next.
static float32x4_t neon_locate_in_cube(const uint16_t* s, const size_t step, const float32x4_t scale,
                                       const int32x4_t top, int32_t* index)
{
	const uint32_t signal[4] = {s[0], s[step], s[step * 2], s[step * 3]};
	const float32x4_t x = vmulq_f32(vcvtq_f32_u32(vld1q_u32(signal)), scale);
	const int32x4_t held = vminq_s32(vcvtq_s32_f32(x), top);
	vst1q_s32(index, held);
	return vsubq_f32(x, vcvtq_f32_s32(held));
}

// Four pixels a step, as the SSE2 set takes them: each pixel's three channels and its fourth are blended together in
// one vector, the fourth is dropped, and a sum, never negative, is held at 255 by the saturating narrows.
static void neon_tone_map_row_n(uint32_t* restrict dst, const uint16_t* restrict rgb, size_t step,
                                const uint16_t* restrict cube, int32_t size, size_t count)
{
	static const uint8_t to_bgr[16] = {2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15};
	const int32_t last = size - 1;
	const float32x4_t scale = vdupq_n_f32((float)last / 65535.0f);
	const float32x4_t to_byte = vdupq_n_f32(255.0f / 65535.0f);
	const float32x4_t half = vdupq_n_f32(0.5f);
	const int32x4_t top = vdupq_n_s32(last - 1);
	const uint8x16_t order = vld1q_u8(to_bgr);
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
		vst1q_f32(wr, neon_locate_in_cube(s, step, scale, top, ir));
		vst1q_f32(wg, neon_locate_in_cube(s + 1, step, scale, top, ig));
		vst1q_f32(wb, neon_locate_in_cube(s + 2, step, scale, top, ib));

		uint32x4_t channels[4];
		for (size_t k = 0; k < 4; ++k)
		{
			const uint16_t* const c = cube + ((size_t)ib[k] * step_b + (size_t)ig[k] * step_g + (size_t)ir[k] * 4);
			const float32x4_t r = vdupq_n_f32(wr[k]);
			const float32x4_t g = vdupq_n_f32(wg[k]);
			const float32x4_t x00 = neon_lerp(neon_cube_sample(c), neon_cube_sample(c + 4), r);
			const float32x4_t x10 = neon_lerp(neon_cube_sample(c + step_g), neon_cube_sample(c + step_g + 4), r);
			const float32x4_t x01 = neon_lerp(neon_cube_sample(c + step_b), neon_cube_sample(c + step_b + 4), r);
			const float32x4_t x11 = neon_lerp(neon_cube_sample(c + step_b + step_g),
			                                  neon_cube_sample(c + step_b + step_g + 4), r);
			const float32x4_t v = neon_lerp(neon_lerp(x00, x10, g), neon_lerp(x01, x11, g), vdupq_n_f32(wb[k]));
			channels[k] = vcvtq_u32_f32(vaddq_f32(vmulq_f32(v, to_byte), half));
		}

		// RGBA bytes a pixel, turned to BGR with an opaque fourth.
		const uint16x8_t lo = vcombine_u16(vqmovn_u32(channels[0]), vqmovn_u32(channels[1]));
		const uint16x8_t hi = vcombine_u16(vqmovn_u32(channels[2]), vqmovn_u32(channels[3]));
		const uint8x16_t bgr = vqtbl1q_u8(vcombine_u8(vqmovn_u16(lo), vqmovn_u16(hi)), order);
		vst1q_u32(dst + q * 4, vorrq_u32(vreinterpretq_u32_u8(bgr), vdupq_n_u32(0xff000000u)));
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

// The weighted sum of two pixels' channels in sixteen bits, rounded and shifted down, as the plain set takes it.
static uint16x8_t neon_interpolate_words(const uint16x8_t a, const uint16x8_t b, const uint16x8_t a_weight,
                                         const uint16x8_t b_weight, const uint16x8_t rounding)
{
	const uint16x8_t sum = vaddq_u16(vaddq_u16(vmulq_u16(a, a_weight), vmulq_u16(b, b_weight)), rounding);
	return vshrq_n_u16(sum, 8);
}

static void neon_interpolate_n(uint32_t* restrict destination, const uint32_t* first, const uint32_t* second,
                               size_t count, uint32_t fraction)
{
	LD_CHECK(fraction <= 256);
	const uint16x8_t first_weight = vdupq_n_u16((uint16_t)(256 - fraction));
	const uint16x8_t second_weight = vdupq_n_u16((uint16_t)fraction);
	const uint16x8_t rounding = vdupq_n_u16(128);
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		const uint8x16_t f = neon_bytes(first + i);
		const uint8x16_t s = neon_bytes(second + i);
		const uint16x8_t lo = neon_interpolate_words(vmovl_u8(vget_low_u8(f)), vmovl_u8(vget_low_u8(s)), first_weight,
		                                             second_weight, rounding);
		const uint16x8_t hi = neon_interpolate_words(vmovl_u8(vget_high_u8(f)), vmovl_u8(vget_high_u8(s)), first_weight,
		                                             second_weight, rounding);
		neon_put(destination + i, vcombine_u8(vmovn_u16(lo), vmovn_u16(hi)));
	}

	if (i < count)
	{
		draw_kernels_plain()->interpolate(ld_slice_u32_make(destination + i, count - i),
		                                  ld_view_u32_make(first + i, count - i),
		                                  ld_view_u32_make(second + i, count - i), fraction);
	}
}

// x / 255 for every sum a blend makes, which is at most 65152: exact on that range.
static uint16x8_t neon_divide_by_255(const uint16x8_t value)
{
	return vshrq_n_u16(vaddq_u16(vaddq_u16(value, vdupq_n_u16(1)), vshrq_n_u16(value, 8)), 8);
}

static void neon_blend_constant_n(uint32_t* restrict pixels, size_t count, uint32_t foreground)
{
	const uint32_t alpha = foreground >> 24;
	if (alpha == 0)
	{
		return;
	}

	const uint16_t lanes[8] = {(uint16_t)(foreground >> 16 & 0xffu), (uint16_t)(foreground >> 8 & 0xffu),
	                           (uint16_t)(foreground & 0xffu),       255,
	                           (uint16_t)(foreground >> 16 & 0xffu), (uint16_t)(foreground >> 8 & 0xffu),
	                           (uint16_t)(foreground & 0xffu),       255};
	const uint16x8_t foreground_words = vld1q_u16(lanes);
	const uint16x8_t inverse = vdupq_n_u16((uint16_t)(255 - alpha));
	const uint16x8_t alpha_words = vdupq_n_u16((uint16_t)alpha);
	const uint16x8_t rounding = vdupq_n_u16(127);
	const uint8x16_t opaque = vreinterpretq_u8_u32(vdupq_n_u32(0xff000000u));
	size_t i = 0;

	for (; i + 4 <= count; i += 4)
	{
		const uint8x16_t bg = neon_bytes(pixels + i);
		const uint16x8_t sum_lo = vaddq_u16(vaddq_u16(vmulq_u16(vmovl_u8(vget_low_u8(bg)), inverse),
		                                              vmulq_u16(foreground_words, alpha_words)),
		                                    rounding);
		const uint16x8_t sum_hi = vaddq_u16(vaddq_u16(vmulq_u16(vmovl_u8(vget_high_u8(bg)), inverse),
		                                              vmulq_u16(foreground_words, alpha_words)),
		                                    rounding);
		const uint8x16_t packed = vcombine_u8(vmovn_u16(neon_divide_by_255(sum_lo)),
		                                      vmovn_u16(neon_divide_by_255(sum_hi)));
		neon_put(pixels + i, vorrq_u8(packed, opaque));
	}

	if (i < count)
	{
		draw_kernels_plain()->blend_constant(ld_slice_u32_make(pixels + i, count - i), foreground);
	}
}

// ---- Over a translucent canvas: four pixels' channels a vector each, in float ----------------------------------------

// Four lanes of draw_to_byte: v times 255, and a half, held to 0 to 255 - a NaN to 0, which NEON's max would keep - and
// truncated.
static uint32x4_t neon_to_byte(const float32x4_t v)
{
	const float32x4_t x = vaddq_f32(vmulq_f32(v, vdupq_n_f32(255.0f)), vdupq_n_f32(0.5f));
	const float32x4_t held = vbslq_f32(vcgtq_f32(x, vdupq_n_f32(0.0f)), x, vdupq_n_f32(0.0f));
	return vcvtq_u32_f32(vminq_f32(held, vdupq_n_f32(255.0f)));
}

static float32x4_t neon_channel(const uint32x4_t pixels, const int shift)
{
	return vcvtq_f32_u32(vandq_u32(vshlq_u32(pixels, vdupq_n_s32(-shift)), vdupq_n_u32(0xff)));
}

// Four pixels of the plain set's plain_over: each lane the same float operations in the same order.
static uint32x4_t neon_over4(const uint32x4_t d, const float32x4_t sb, const float32x4_t sg, const float32x4_t sr,
                             const float32x4_t sa, const uint32x4_t whole, const bool bytes)
{
	const float32x4_t k255 = vdupq_n_f32(255.0f);
	const float32x4_t da = vdivq_f32(vcvtq_f32_u32(vshrq_n_u32(d, 24)), k255);
	const float32x4_t inv = vmulq_f32(da, vsubq_f32(vdupq_n_f32(1.0f), sa));
	const float32x4_t out_a = vaddq_f32(sa, inv);
	float32x4_t db = neon_channel(d, 0);
	float32x4_t dg = neon_channel(d, 8);
	float32x4_t dr = neon_channel(d, 16);
	if (!bytes)
	{
		db = vdivq_f32(db, k255);
		dg = vdivq_f32(dg, k255);
		dr = vdivq_f32(dr, k255);
	}
	float32x4_t b = vdivq_f32(vaddq_f32(vmulq_f32(sb, sa), vmulq_f32(db, inv)), out_a);
	float32x4_t g = vdivq_f32(vaddq_f32(vmulq_f32(sg, sa), vmulq_f32(dg, inv)), out_a);
	float32x4_t r = vdivq_f32(vaddq_f32(vmulq_f32(sr, sa), vmulq_f32(dr, inv)), out_a);
	if (bytes)
	{
		b = vdivq_f32(b, k255);
		g = vdivq_f32(g, k255);
		r = vdivq_f32(r, k255);
	}
	uint32x4_t blended = vorrq_u32(vorrq_u32(neon_to_byte(b), vshlq_n_u32(neon_to_byte(g), 8)),
	                               vorrq_u32(vshlq_n_u32(neon_to_byte(r), 16), vshlq_n_u32(neon_to_byte(out_a), 24)));
	blended = vbicq_u32(blended, vcleq_f32(out_a, vdupq_n_f32(0.0001f)));
	const uint32x4_t full = vcgeq_f32(sa, vdupq_n_f32(1.0f));
	const uint32x4_t some = vcgtq_f32(sa, vdupq_n_f32(0.0f));
	return vbslq_u32(some, vbslq_u32(full, whole, blended), d);
}

static bool neon_none_over(const float32x4_t sa)
{
	return vmaxvq_u32(vcgtq_f32(sa, vdupq_n_f32(0.0f))) == 0;
}

static void neon_over_colour_n(uint32_t* restrict dst, const uint8_t* restrict coverage, size_t count,
                               const draw_color* restrict c)
{
	const uint32_t whole_pixel = (uint32_t)draw_to_byte(c->b) | (uint32_t)draw_to_byte(c->g) << 8 |
	                             (uint32_t)draw_to_byte(c->r) << 16 | 0xff000000u;
	const uint32x4_t whole = vdupq_n_u32(whole_pixel);
	const float32x4_t cb = vdupq_n_f32(c->b);
	const float32x4_t cg = vdupq_n_f32(c->g);
	const float32x4_t cr = vdupq_n_f32(c->r);
	const float32x4_t ca = vdupq_n_f32(c->a);
	size_t i = 0;
	for (; i + 4 <= count; i += 4)
	{
		float32x4_t sa = ca;
		if (coverage != NULL)
		{
			const uint16x8_t m16 = vmovl_u8(vcreate_u8((uint64_t)neon_load32(coverage + i)));
			const uint32x4_t m = vmovl_u16(vget_low_u16(m16));
			sa = vmulq_f32(ca, vdivq_f32(vcvtq_f32_u32(m), vdupq_n_f32(255.0f)));
		}
		if (neon_none_over(sa))
		{
			continue;
		}
		vst1q_u32(dst + i, neon_over4(vld1q_u32(dst + i), cb, cg, cr, sa, whole, false));
	}
	if (i < count)
	{
		draw_kernels_plain()->over_colour(ld_slice_u32_make(dst + i, count - i),
		                                  coverage != NULL ? ld_view_u8_make(coverage + i, count - i)
		                                                   : ld_view_u8_make(NULL, 0),
		                                  c);
	}
}

static void neon_over_image_n(uint32_t* restrict dst, const uint32_t* restrict src, size_t count, float a,
                              bool has_alpha)
{
	const float32x4_t av = vdupq_n_f32(a);
	const uint32x4_t opaque = vdupq_n_u32(0xff000000u);
	size_t i = 0;
	for (; i + 4 <= count; i += 4)
	{
		const uint32x4_t s = vld1q_u32(src + i);
		const float32x4_t sa = has_alpha
		                           ? vmulq_f32(vdivq_f32(vcvtq_f32_u32(vshrq_n_u32(s, 24)), vdupq_n_f32(255.0f)), av)
		                           : av;
		if (neon_none_over(sa))
		{
			continue;
		}
		vst1q_u32(dst + i, neon_over4(vld1q_u32(dst + i), neon_channel(s, 0), neon_channel(s, 8), neon_channel(s, 16),
		                              sa, vorrq_u32(s, opaque), true));
	}
	if (i < count)
	{
		draw_kernels_plain()->over_image(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i), a,
		                                 has_alpha);
	}
}

static void neon_over_pixels_n(uint32_t* restrict dst, const uint32_t* restrict src, const uint16_t* restrict alpha,
                               size_t count)
{
	const uint32x4_t opaque = vdupq_n_u32(0xff000000u);
	size_t i = 0;
	for (; i + 4 <= count; i += 4)
	{
		const float32x4_t sa = vdivq_f32(vcvtq_f32_u32(vmovl_u16(vld1_u16(alpha + i))),
		                                 vdupq_n_f32((float)DRAW_ALPHA_ONE));
		if (neon_none_over(sa))
		{
			continue;
		}
		const uint32x4_t s = vld1q_u32(src + i);
		vst1q_u32(dst + i, neon_over4(vld1q_u32(dst + i), neon_channel(s, 0), neon_channel(s, 8), neon_channel(s, 16),
		                              sa, vorrq_u32(s, opaque), true));
	}
	if (i < count)
	{
		draw_kernels_plain()->over_pixels(ld_slice_u32_make(dst + i, count - i), ld_view_u32_make(src + i, count - i),
		                                  ld_view_u16_make(alpha + i, count - i));
	}
}

// The table's kernels: each takes its rows as slices and views, checks they hold what it reads and writes, and runs the
// set's own loop over them.

static void neon_blend_solid(dd_slice_u32 dst, const draw_solid* c, uint32_t a)
{
	neon_blend_solid_n(dst.p, dst.len, c, a);
}

static void neon_blend_mask(dd_slice_u32 dst, dd_view_u8 coverage, const draw_solid* c)
{
	LD_CHECK(coverage.len >= dst.len);
	neon_blend_mask_n(dst.p, coverage.p, dst.len, c);
}

static void neon_blend_mask_rect(dd_slice_u8 dst, ptrdiff_t dst_stride, dd_view_u8 coverage, ptrdiff_t coverage_stride,
                                 size_t count, size_t rows, const draw_solid* c)
{
	draw_kernels_check_rect(dst.len, dst_stride, coverage.len, coverage_stride, count, rows);
	neon_blend_mask_rect_n(dst.p, dst_stride, coverage.p, coverage_stride, count, rows, c);
}

static void neon_blend_alpha(dd_slice_u32 dst, dd_view_u16 alpha, const draw_solid* c)
{
	LD_CHECK(alpha.len >= dst.len);
	neon_blend_alpha_n(dst.p, alpha.p, dst.len, c);
}

static void neon_blend_pixels(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha)
{
	LD_CHECK(src.len >= dst.len && alpha.len >= dst.len);
	neon_blend_pixels_n(dst.p, src.p, alpha.p, dst.len);
}

static void neon_blend_image(dd_slice_u32 dst, dd_view_u32 src, uint32_t a, bool has_alpha)
{
	LD_CHECK(src.len >= dst.len);
	neon_blend_image_n(dst.p, src.p, dst.len, a, has_alpha);
}

static void neon_filter_row(dd_slice_f32 out, dd_view_u8 row, dd_view_i32 offsets, dd_view_f32 weights, int32_t taps)
{
	draw_kernels_check_filter_row(out.len, offsets, weights.len, row.len, taps);
	neon_filter_row_n(out.p, row.p, row.len, offsets.p, weights.p, taps, out.len / 4);
}

static void neon_filter_column(dd_slice_u32 out, dd_slice_u16 alpha, draw_kernel_rows rows, dd_view_f32 weights,
                               float scale, bool has_alpha)
{
	LD_CHECK(rows.len == weights.len && rows.len <= 4 && (alpha.p == NULL || alpha.len >= out.len));
	neon_filter_column_n(out.p, alpha.p, rows.p, weights.p, (int32_t)rows.len, out.len, scale, has_alpha);
}

static void neon_nv12_row(dd_slice_u32 dst, dd_view_u8 luma, dd_view_f32 chroma, const float* matrix, float norm)
{
	LD_CHECK(luma.len >= dst.len && chroma.len / 2 >= dst.len);
	neon_nv12_row_n(dst.p, luma.p, chroma.p, dst.len, matrix, norm);
}

static void neon_p010_row(dd_slice_u32 dst, dd_view_u16 luma, dd_view_f32 chroma, const float* matrix, float norm)
{
	LD_CHECK(luma.len >= dst.len && chroma.len / 2 >= dst.len);
	neon_p010_row_n(dst.p, luma.p, chroma.p, dst.len, matrix, norm);
}

static void neon_interpolate(dd_slice_u32 destination, dd_view_u32 first, dd_view_u32 second, uint32_t fraction)
{
	LD_CHECK(first.len >= destination.len && second.len >= destination.len);
	neon_interpolate_n(destination.p, first.p, second.p, destination.len, fraction);
}

static void neon_blend_constant(dd_slice_u32 pixels, uint32_t foreground)
{
	neon_blend_constant_n(pixels.p, pixels.len, foreground);
}

static void neon_over_colour(dd_slice_u32 dst, dd_view_u8 coverage, const draw_color* c)
{
	LD_CHECK(coverage.p == NULL || coverage.len >= dst.len);
	neon_over_colour_n(dst.p, coverage.p, dst.len, c);
}

static void neon_over_image(dd_slice_u32 dst, dd_view_u32 src, float a, bool has_alpha)
{
	LD_CHECK(src.len >= dst.len);
	neon_over_image_n(dst.p, src.p, dst.len, a, has_alpha);
}

static void neon_over_pixels(dd_slice_u32 dst, dd_view_u32 src, dd_view_u16 alpha)
{
	LD_CHECK(src.len >= dst.len && alpha.len >= dst.len);
	neon_over_pixels_n(dst.p, src.p, alpha.p, dst.len);
}

static void neon_tone_map_row(dd_slice_u32 dst, dd_view_u16 rgb, size_t step, dd_view_u16 cube, int32_t size)
{
	draw_kernels_check_tone_map(dst.len, rgb.len, step, cube.len, size);
	neon_tone_map_row_n(dst.p, rgb.p, step, cube.p, size, dst.len);
}

static const draw_kernels neon_kernels = {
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
	.tone_map_row = neon_tone_map_row,
	.interpolate = neon_interpolate,
	.blend_constant = neon_blend_constant,
	.over_colour = neon_over_colour,
	.over_image = neon_over_image,
	.over_pixels = neon_over_pixels,
};

const draw_kernels* draw_kernels_neon(void)
{
	return &neon_kernels;
}

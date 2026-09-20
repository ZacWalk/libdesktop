// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: draw's surface operations over pictures the caller owns: the layout of a surface, the copies, turns and
// drawings of packed and wide pixels, premultiplication, swapping, the conversions between eight and sixteen bits and
// tone mapping, the area and bilinear resizes, and the size arithmetic beside them. Nothing here allocates: results go
// into the caller's slices, and what a resize needs for its weights it takes from a scratch arena and gives back.

#include "libdesktop/draw/surface.h"

#include "surface_internal.h"

#include <math.h>
#include <string.h>

enum
{
	DRAW_SCALE_DENOM = 100000,
	DRAW_SURFACE_ROW_ALIGN = 16,
	DRAW_SURFACE_TILE = 32
};

// Whether pixels of width by height in format, rows stride bytes apart, hold a surface: a size of one or more, a
// format with pixels, and rows that fit their stride. row is the bytes a row of the pixels takes.
static bool rows_ok(const uint8_t* pixels, ptrdiff_t stride, int32_t width, int32_t height, dd_pixel_format format,
                    size_t* row)
{
	const size_t bpp = draw_pixel_size(format);
	size_t bytes;
	size_t span;
	if (pixels == NULL || width < 1 || height < 1 || bpp == 0 || !dd_mul_size((size_t)width, bpp, &bytes))
	{
		return false;
	}
	if (stride < 0 || (size_t)stride < bytes)
	{
		return false;
	}
	if (!dd_mul_size((size_t)(height - 1), (size_t)stride, &span) || !dd_add_size(span, bytes, &span) ||
	    span > (size_t)PTRDIFF_MAX)
	{
		return false;
	}
	*row = bytes;
	return true;
}

static bool view_ok(const dd_image_view* v, size_t* row)
{
	return v != NULL && rows_ok(v->pixels, v->stride, v->width, v->height, v->format, row);
}

static bool slice_ok(const dd_image_slice* s, size_t* row)
{
	return s != NULL && rows_ok(s->pixels, s->stride, s->width, s->height, s->format, row);
}

static bool is_colour(const dd_pixel_format format)
{
	return draw_pixel_is_packed(format) || draw_pixel_is_wide(format);
}

static const uint8_t* view_row(const dd_image_view* v, int32_t y)
{
	return v->pixels + (ptrdiff_t)y * v->stride;
}

static uint8_t* slice_row(const dd_image_slice* s, int32_t y)
{
	return s->pixels + (ptrdiff_t)y * s->stride;
}

// Channels are read and written in the host's byte order.
static uint16_t load16(const uint8_t* p)
{
	uint16_t v;
	memcpy(&v, p, sizeof v);
	return v;
}

static void store16(uint8_t* p, uint16_t v)
{
	memcpy(p, &v, sizeof v);
}

static uint32_t load32(const uint8_t* p)
{
	uint32_t v;
	memcpy(&v, p, sizeof v);
	return v;
}

static void store32(uint8_t* p, uint32_t v)
{
	memcpy(p, &v, sizeof v);
}

// A packed colour written into a wide pixel: each byte channel times 257, and alpha only where the format has it.
static void store_wide(uint8_t* p, dd_pixel_format format, uint32_t colour)
{
	store16(p + 0, (uint16_t)(((colour >> 16) & 0xffu) * 257u));
	store16(p + 2, (uint16_t)(((colour >> 8) & 0xffu) * 257u));
	store16(p + 4, (uint16_t)((colour & 0xffu) * 257u));
	store16(p + 6, (uint16_t)(format == DD_PIXEL_RGBA16 ? (colour >> 24) * 257u : 0xffffu));
}

// A sixteen-bit channel as a byte, rounded to the nearest.
static uint32_t narrow16(uint16_t v)
{
	return ((uint32_t)v * 255u + 32767u) / 65535u;
}

static uint32_t wide_colour(const uint8_t* p)
{
	return narrow16(load16(p + 4)) | narrow16(load16(p + 2)) << 8 | narrow16(load16(p + 0)) << 16 |
	       narrow16(load16(p + 6)) << 24;
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

static int32_t min_i32(int32_t a, int32_t b)
{
	return b < a ? b : a;
}

static double clamp_d(double v, double lo, double hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

// ---- Layout ---------------------------------------------------------------------------------------------------------

bool draw_surface_layout(dd_pixel_format format, int32_t width, int32_t height, size_t* stride, size_t* size)
{
	const size_t bpp = draw_pixel_size(format);
	size_t row;
	size_t padded;
	size_t total;
	if (width < 1 || height < 1 || bpp == 0 || !dd_mul_size((size_t)width, bpp, &row) ||
	    !dd_align_size(row, DRAW_SURFACE_ROW_ALIGN, &padded) || padded > (size_t)PTRDIFF_MAX ||
	    !dd_mul_size(padded, (size_t)height, &total))
	{
		return false;
	}
	*stride = padded;
	*size = total;
	return true;
}

dd_status draw_surface_make(dd_slice_u8 memory, dd_pixel_format format, int32_t width, int32_t height,
                            dd_image_slice* out)
{
	size_t stride;
	size_t size;
	if (!draw_surface_layout(format, width, height, &stride, &size))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (memory.p == NULL || memory.len < size)
	{
		return DD_TOO_SMALL;
	}
	memset(memory.p, 0, size);
	out->pixels = memory.p;
	out->stride = (ptrdiff_t)stride;
	out->width = width;
	out->height = height;
	out->format = format;
	out->chroma = NULL;
	out->chroma_stride = 0;
	return DD_OK;
}

// ---- Copies and turns -----------------------------------------------------------------------------------------------

dd_status draw_surface_copy(dd_image_view src, ld_rect r, dd_image_slice dst)
{
	size_t row;
	size_t dst_row;
	if (!view_ok(&src, &row) || !slice_ok(&dst, &dst_row) || dst.format != src.format)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (r.left < 0 || r.top < 0 || r.right > src.width || r.bottom > src.height || r.left >= r.right ||
	    r.top >= r.bottom || dst.width != r.right - r.left || dst.height != r.bottom - r.top)
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t bytes = draw_pixel_size(src.format);
	for (int32_t y = 0; y < dst.height; ++y)
	{
		memcpy(slice_row(&dst, y), view_row(&src, y + r.top) + (size_t)r.left * bytes, dst_row);
	}
	return DD_OK;
}

dd_status draw_surface_draw(dd_image_slice dst, dd_image_view src, ld_point at, ld_rect src_rect)
{
	size_t dst_row;
	size_t src_row;
	if (!slice_ok(&dst, &dst_row) || !view_ok(&src, &src_row))
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t bytes = draw_pixel_size(dst.format);
	if (bytes != draw_pixel_size(src.format))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (src_rect.left < 0 || src_rect.top < 0 || src_rect.right > src.width || src_rect.bottom > src.height ||
	    src_rect.left >= src_rect.right || src_rect.top >= src_rect.bottom)
	{
		return DD_INVALID_ARGUMENT;
	}
	const int32_t w = src_rect.right - src_rect.left;
	const int32_t h = src_rect.bottom - src_rect.top;
	if (at.x < 0 || at.y < 0 || (int64_t)at.x + w > dst.width || (int64_t)at.y + h > dst.height)
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t copy = (size_t)w * bytes;
	const uintptr_t dst_start = (uintptr_t)(slice_row(&dst, at.y) + (size_t)at.x * bytes);
	const uintptr_t src_start = (uintptr_t)(view_row(&src, src_rect.top) + (size_t)src_rect.left * bytes);
	const uintptr_t src_end = (uintptr_t)(view_row(&src, src_rect.top + h - 1) + (size_t)src_rect.left * bytes) + copy;
	if (dst_start > src_start && dst_start < src_end)
	{
		for (int32_t y = h - 1; y >= 0; --y)
		{
			memmove(slice_row(&dst, at.y + y) + (size_t)at.x * bytes,
			        view_row(&src, src_rect.top + y) + (size_t)src_rect.left * bytes, copy);
		}
	}
	else
	{
		for (int32_t y = 0; y < h; ++y)
		{
			memmove(slice_row(&dst, at.y + y) + (size_t)at.x * bytes,
			        view_row(&src, src_rect.top + y) + (size_t)src_rect.left * bytes, copy);
		}
	}
	return DD_OK;
}

dd_status draw_surface_transform(dd_image_view src, draw_simple_transform t, dd_image_slice dst)
{
	size_t row;
	size_t dst_row;
	if (!view_ok(&src, &row) || !is_colour(src.format) || !slice_ok(&dst, &dst_row) || dst.format != src.format)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (t < DRAW_SIMPLE_FLIP_H || t > DRAW_SIMPLE_ROT_270)
	{
		return DD_INVALID_ARGUMENT;
	}
	const bool quarter = draw_simple_transform_swaps(t);
	if (dst.width != (quarter ? src.height : src.width) || dst.height != (quarter ? src.width : src.height))
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t bytes = draw_pixel_size(src.format);
	if (!quarter)
	{
		if (t == DRAW_SIMPLE_FLIP_V)
		{
			for (int32_t y = 0; y < dst.height; ++y)
			{
				memcpy(slice_row(&dst, y), view_row(&src, src.height - 1 - y), dst_row);
			}
			return DD_OK;
		}
		const bool flip_y = t == DRAW_SIMPLE_ROT_180;
		for (int32_t y = 0; y < dst.height; ++y)
		{
			uint8_t* const to_row = slice_row(&dst, y);
			const uint8_t* const from_row = view_row(&src, flip_y ? src.height - 1 - y : y);
			for (int32_t x = 0; x < dst.width; ++x)
			{
				memcpy(to_row + (size_t)x * bytes, from_row + (size_t)(src.width - 1 - x) * bytes, bytes);
			}
		}
		return DD_OK;
	}
	const bool flip_sx = t == DRAW_SIMPLE_ROT_90 || t == DRAW_SIMPLE_TRANSVERSE;
	const bool flip_sy = t == DRAW_SIMPLE_ROT_270 || t == DRAW_SIMPLE_TRANSVERSE;
	for (int32_t ty = 0; ty < dst.height;)
	{
		const int32_t y_end = dst.height - ty < DRAW_SURFACE_TILE ? dst.height : ty + DRAW_SURFACE_TILE;
		for (int32_t tx = 0; tx < dst.width;)
		{
			const int32_t x_end = dst.width - tx < DRAW_SURFACE_TILE ? dst.width : tx + DRAW_SURFACE_TILE;
			for (int32_t y = ty; y < y_end; ++y)
			{
				uint8_t* const to_row = slice_row(&dst, y);
				const size_t sx_off = (size_t)(flip_sx ? src.width - 1 - y : y) * bytes;
				if (!flip_sy)
				{
					for (int32_t x = tx; x < x_end; ++x)
					{
						memcpy(to_row + (size_t)x * bytes, view_row(&src, x) + sx_off, bytes);
					}
				}
				else
				{
					for (int32_t x = tx; x < x_end; ++x)
					{
						memcpy(to_row + (size_t)x * bytes, view_row(&src, src.height - 1 - x) + sx_off, bytes);
					}
				}
			}
			tx = x_end;
		}
		ty = y_end;
	}
	return DD_OK;
}

// ---- Colour in place ------------------------------------------------------------------------------------------------

dd_status draw_surface_premultiply(dd_image_slice s)
{
	size_t row;
	if (!slice_ok(&s, &row) || s.format != DD_PIXEL_BGRA8)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (int32_t y = 0; y < s.height; ++y)
	{
		uint8_t* line = slice_row(&s, y);
		for (int32_t x = 0; x < s.width; ++x, line += 4)
		{
			const uint32_t alpha = line[3];
			for (size_t c = 0; c < 3; ++c)
			{
				line[c] = (uint8_t)((line[c] * alpha + 127u) / 255u);
			}
		}
	}
	return DD_OK;
}

dd_status draw_surface_unpremultiply(dd_image_slice s)
{
	size_t row;
	if (!slice_ok(&s, &row) || s.format != DD_PIXEL_BGRA8)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (int32_t y = 0; y < s.height; ++y)
	{
		uint8_t* line = slice_row(&s, y);
		for (int32_t x = 0; x < s.width; ++x, line += 4)
		{
			const uint32_t alpha = line[3];
			for (size_t c = 0; c < 3; ++c)
			{
				const uint32_t v = alpha == 0 ? 0u : (line[c] * 255u + alpha / 2u) / alpha;
				line[c] = (uint8_t)(v < 255u ? v : 255u);
			}
		}
	}
	return DD_OK;
}

dd_status draw_surface_swap_rb(dd_image_slice s)
{
	size_t row;
	if (!slice_ok(&s, &row) || !draw_pixel_is_packed(s.format))
	{
		return DD_INVALID_ARGUMENT;
	}
	for (int32_t y = 0; y < s.height; ++y)
	{
		uint8_t* line = slice_row(&s, y);
		for (int32_t x = 0; x < s.width; ++x, line += 4)
		{
			const uint8_t blue = line[0];
			line[0] = line[2];
			line[2] = blue;
		}
	}
	return DD_OK;
}

dd_status draw_surface_clear(dd_image_slice s, uint32_t colour)
{
	size_t row;
	if (!slice_ok(&s, &row) || !is_colour(s.format))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (draw_pixel_is_wide(s.format))
	{
		uint8_t px[8];
		store_wide(px, s.format, colour);
		for (int32_t y = 0; y < s.height; ++y)
		{
			uint8_t* line = slice_row(&s, y);
			for (int32_t x = 0; x < s.width; ++x)
			{
				memcpy(line + (size_t)x * 8, px, sizeof px);
			}
		}
	}
	else
	{
		for (int32_t y = 0; y < s.height; ++y)
		{
			uint8_t* line = slice_row(&s, y);
			for (int32_t x = 0; x < s.width; ++x)
			{
				store32(line + (size_t)x * 4, colour);
			}
		}
	}
	return DD_OK;
}

dd_status draw_surface_set_pixel(dd_image_slice s, int32_t x, int32_t y, uint32_t colour)
{
	size_t row;
	if (!slice_ok(&s, &row) || !is_colour(s.format) || x < 0 || y < 0 || x >= s.width || y >= s.height)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (draw_pixel_is_wide(s.format))
	{
		store_wide(slice_row(&s, y) + (size_t)x * 8, s.format, colour);
	}
	else
	{
		store32(slice_row(&s, y) + (size_t)x * 4, colour);
	}
	return DD_OK;
}

dd_status draw_surface_get_pixel(dd_image_view s, int32_t x, int32_t y, uint32_t* out)
{
	size_t row;
	if (!view_ok(&s, &row) || !is_colour(s.format) || x < 0 || y < 0 || x >= s.width || y >= s.height)
	{
		return DD_INVALID_ARGUMENT;
	}
	const uint8_t* const p = view_row(&s, y);
	*out = draw_pixel_is_wide(s.format) ? wide_colour(p + (size_t)x * 8) : load32(p + (size_t)x * 4);
	return DD_OK;
}

draw_pixel_difference draw_surface_pixel_difference(const dd_image_view* a, const dd_image_view* b)
{
	size_t row = 0;
	size_t other = 0;
	if (a == NULL || b == NULL)
	{
		return DRAW_DIFFERENCE_UNKNOWN;
	}
	if (a->width != b->width || a->height != b->height)
	{
		return DRAW_DIFFERENCE_NOT_EQUAL;
	}
	if (a->width < 1 || a->height < 1)
	{
		return DRAW_DIFFERENCE_EQUAL;
	}
	const bool same_layout = a->format == b->format ||
	                         (draw_pixel_is_packed(a->format) && draw_pixel_is_packed(b->format));
	if (!same_layout || !view_ok(a, &row) || !view_ok(b, &other))
	{
		return DRAW_DIFFERENCE_UNKNOWN;
	}
	for (int32_t y = 0; y < a->height; ++y)
	{
		if (memcmp(view_row(a, y), view_row(b, y), row) != 0)
		{
			return DRAW_DIFFERENCE_NOT_EQUAL;
		}
	}
	return DRAW_DIFFERENCE_EQUAL;
}

// ---- Area reduction -------------------------------------------------------------------------------------------------

// The weights of one axis of a reduction. Destination sample i averages count[i] source samples from first[i], with
// their weights from weights[offset[i]] on; each sample's weights sum to 256.
typedef struct draw_reduction_axis
{
	dd_slice_i32 first;
	dd_slice_i32 count;
	dd_slice_i32 offset;
	dd_slice_u16 weights;
} draw_reduction_axis;

// The weights for reducing src_n samples to dst_n. Each destination sample covers the span between its edges, and a
// source sample's weight is the share of that span it covers, in 256ths, rounded so each run totals exactly 256.
static dd_status reduction_axis(dd_arena* arena, int32_t src_n, int32_t dst_n, draw_reduction_axis* axis)
{
	const double scale = (double)src_n / (double)dst_n;
	int32_t* const first = dd_arena_array(arena, (size_t)dst_n, sizeof(int32_t), _Alignof(int32_t));
	int32_t* const count = dd_arena_array(arena, (size_t)dst_n, sizeof(int32_t), _Alignof(int32_t));
	int32_t* const offset = dd_arena_array(arena, (size_t)dst_n, sizeof(int32_t), _Alignof(int32_t));
	size_t total = 0;
	if (first == NULL || count == NULL || offset == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (int32_t i = 0; i < dst_n; ++i)
	{
		const double a = (double)i * scale;
		const double b = ((double)i + 1.0) * scale;
		const int32_t lo = clamp_i32((int32_t)a, 0, src_n - 1);
		const int32_t hi = clamp_i32((int32_t)ceil(b) - 1, lo, src_n - 1);
		first[i] = lo;
		count[i] = hi - lo + 1;
		offset[i] = (int32_t)total;
		if (!dd_add_size(total, (size_t)count[i], &total) || total > (size_t)INT32_MAX)
		{
			return DD_NO_MEMORY;
		}
	}
	uint16_t* const weights = dd_arena_array(arena, total, sizeof(uint16_t), _Alignof(uint16_t));
	if (weights == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (int32_t i = 0; i < dst_n; ++i)
	{
		const double a = (double)i * scale;
		const double b = ((double)i + 1.0) * scale;
		const int32_t last = first[i] + count[i] - 1;
		int32_t previous = 0;
		for (int32_t j = first[i]; j <= last; ++j)
		{
			const double edge = ((double)j + 1.0) < b ? ((double)j + 1.0) : b;
			const double covered = clamp_d((edge - a) / (b - a), 0.0, 1.0);
			// The last edge is forced to the whole, since the span may reach past the last source sample.
			const int32_t cumulative = j == last ? 256 : clamp_i32((int32_t)round(covered * 256.0), previous, 256);
			weights[offset[i] + (j - first[i])] = (uint16_t)(cumulative - previous);
			previous = cumulative;
		}
	}
	axis->first = ld_slice_i32_make(first, (size_t)dst_n);
	axis->count = ld_slice_i32_make(count, (size_t)dst_n);
	axis->offset = ld_slice_i32_make(offset, (size_t)dst_n);
	axis->weights = ld_slice_u16_make(weights, total);
	return DD_OK;
}

// A reduction of bytes, channels to a sample: each destination row sums its source rows into sixteen-bit accumulators
// and rounds them to bytes, then each destination sample sums its run of those bytes, channel by channel.
static dd_status reduce_bytes(dd_arena* arena, const uint8_t* src, ptrdiff_t src_stride, int32_t src_width,
                              int32_t src_height, size_t channels, uint8_t* dst, ptrdiff_t dst_stride,
                              int32_t dst_width, int32_t dst_height)
{
	draw_reduction_axis across;
	draw_reduction_axis down;
	const dd_status across_status = reduction_axis(arena, src_width, dst_width, &across);
	if (across_status != DD_OK)
	{
		return across_status;
	}
	const dd_status down_status = reduction_axis(arena, src_height, dst_height, &down);
	if (down_status != DD_OK)
	{
		return down_status;
	}
	const size_t samples = (size_t)src_width * channels;
	uint16_t* const sums = dd_arena_array(arena, samples, sizeof(uint16_t), _Alignof(uint16_t));
	uint8_t* const reduced = dd_arena_array(arena, samples, sizeof(uint8_t), 1);
	if (sums == NULL || reduced == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (int32_t y = 0; y < dst_height; ++y)
	{
		memset(sums, 0, samples * sizeof(uint16_t));
		for (int32_t k = 0; k < down.count.p[y]; ++k)
		{
			const uint8_t* const from = src + (ptrdiff_t)(down.first.p[y] + k) * src_stride;
			const uint32_t weight = down.weights.p[down.offset.p[y] + k];
			for (size_t i = 0; i < samples; ++i)
			{
				sums[i] = (uint16_t)(sums[i] + from[i] * weight);
			}
		}
		for (size_t i = 0; i < samples; ++i)
		{
			reduced[i] = (uint8_t)((sums[i] + 128u) >> 8);
		}
		uint8_t* const to = dst + (ptrdiff_t)y * dst_stride;
		for (int32_t x = 0; x < dst_width; ++x)
		{
			const uint16_t* const weights = across.weights.p + across.offset.p[x];
			const uint8_t* const from = reduced + (size_t)across.first.p[x] * channels;
			uint32_t sum[4] = {0, 0, 0, 0};
			for (int32_t k = 0; k < across.count.p[x]; ++k)
			{
				for (size_t c = 0; c < channels; ++c)
				{
					sum[c] += (uint32_t)from[(size_t)k * channels + c] * weights[k];
				}
			}
			for (size_t c = 0; c < channels; ++c)
			{
				to[(size_t)x * channels + c] = (uint8_t)((sum[c] + 128u) >> 8);
			}
		}
	}
	return DD_OK;
}

static dd_status reduce_packed(dd_arena* arena, const dd_image_view* src, const dd_image_slice* dst)
{
	return reduce_bytes(arena, src->pixels, src->stride, src->width, src->height, 4, dst->pixels, dst->stride,
	                    dst->width, dst->height);
}

// An NV12 reduction: the luma on its own, then the interleaved chroma pairs at half the extent, U never mixed with V.
// The chroma plane is the view's own, or the rows that follow the luma at its stride.
static dd_status reduce_nv12(dd_arena* arena, const dd_image_view* src, const dd_image_slice* dst)
{
	const dd_status luma = reduce_bytes(arena, src->pixels, src->stride, src->width, src->height, 1, dst->pixels,
	                                    dst->stride, dst->width, dst->height);
	if (luma != DD_OK)
	{
		return luma;
	}
	const uint8_t* const src_chroma = src->chroma != NULL ? src->chroma
	                                                      : src->pixels + (ptrdiff_t)src->height * src->stride;
	const ptrdiff_t src_chroma_stride = src->chroma != NULL ? src->chroma_stride : src->stride;
	uint8_t* const dst_chroma = dst->chroma != NULL ? dst->chroma : dst->pixels + (ptrdiff_t)dst->height * dst->stride;
	const ptrdiff_t dst_chroma_stride = dst->chroma != NULL ? dst->chroma_stride : dst->stride;
	return reduce_bytes(arena, src_chroma, src_chroma_stride, (int32_t)(((int64_t)src->width + 1) / 2),
	                    (int32_t)(((int64_t)src->height + 1) / 2), 2, dst_chroma, dst_chroma_stride, dst->width / 2,
	                    dst->height / 2);
}

// Whether an NV12 picture's planes are whole: an even size of two or more for the destination, whose chroma pairs
// cover two by two luma samples each, and strides that hold a row of luma and a row of pairs.
static bool nv12_ok(const uint8_t* pixels, ptrdiff_t stride, int32_t width, int32_t height, const uint8_t* chroma,
                    ptrdiff_t chroma_stride)
{
	size_t pairs;
	size_t chroma_rows;
	size_t span;
	if (pixels == NULL || width < 2 || height < 2 || stride < 0 || (size_t)stride < (size_t)width)
	{
		return false;
	}
	pairs = (((size_t)width + 1u) / 2u) * 2u;
	chroma_rows = ((size_t)height + 1u) / 2u;
	if (!dd_mul_size((size_t)height, (size_t)stride, &span) || span > (size_t)PTRDIFF_MAX)
	{
		return false;
	}
	if (chroma == NULL)
	{
		size_t chroma_span;
		return (size_t)stride >= pairs && dd_mul_size(chroma_rows, (size_t)stride, &chroma_span) &&
		       chroma_span <= (size_t)PTRDIFF_MAX;
	}
	return chroma_stride >= 0 && (size_t)chroma_stride >= pairs &&
	       dd_mul_size(chroma_rows, (size_t)chroma_stride, &span) && span <= (size_t)PTRDIFF_MAX;
}

// A wide reduction: the same passes as the packed one, with 32-bit accumulators, since sixteen bits times a run's 256
// overflow sixteen.
static dd_status reduce_wide(dd_arena* arena, const dd_image_view* src, const dd_image_slice* dst)
{
	draw_reduction_axis across;
	draw_reduction_axis down;
	const dd_status across_status = reduction_axis(arena, src->width, dst->width, &across);
	if (across_status != DD_OK)
	{
		return across_status;
	}
	const dd_status down_status = reduction_axis(arena, src->height, dst->height, &down);
	if (down_status != DD_OK)
	{
		return down_status;
	}
	const size_t samples = (size_t)src->width * 4;
	uint32_t* const sums = dd_arena_array(arena, samples, sizeof(uint32_t), _Alignof(uint32_t));
	uint16_t* const reduced = dd_arena_array(arena, samples, sizeof(uint16_t), _Alignof(uint16_t));
	if (sums == NULL || reduced == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (int32_t y = 0; y < dst->height; ++y)
	{
		memset(sums, 0, samples * sizeof(uint32_t));
		for (int32_t k = 0; k < down.count.p[y]; ++k)
		{
			const uint8_t* const from = view_row(src, down.first.p[y] + k);
			const uint32_t weight = down.weights.p[down.offset.p[y] + k];
			for (size_t i = 0; i < samples; ++i)
			{
				sums[i] += (uint32_t)load16(from + 2 * i) * weight;
			}
		}
		for (size_t i = 0; i < samples; ++i)
		{
			reduced[i] = (uint16_t)((sums[i] + 128u) >> 8);
		}
		uint8_t* const to = slice_row(dst, y);
		for (int32_t x = 0; x < dst->width; ++x)
		{
			const uint16_t* const weights = across.weights.p + across.offset.p[x];
			const uint16_t* const from = reduced + (size_t)across.first.p[x] * 4;
			uint32_t sum[4] = {0, 0, 0, 0};
			for (int32_t k = 0; k < across.count.p[x]; ++k)
			{
				for (size_t c = 0; c < 4; ++c)
				{
					sum[c] += (uint32_t)from[(size_t)k * 4 + c] * weights[k];
				}
			}
			for (size_t c = 0; c < 4; ++c)
			{
				store16(to + (size_t)x * 8 + c * 2, (uint16_t)((sum[c] + 128u) >> 8));
			}
		}
	}
	return DD_OK;
}

dd_status draw_surface_reduce(const dd_image_view* src, dd_arena* scratch, dd_image_slice dst)
{
	if (dst.width < 1 || dst.height < 1 || dst.width > src->width || dst.height > src->height ||
	    dst.format != src->format)
	{
		return DD_INVALID_ARGUMENT;
	}
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_status status = draw_pixel_is_wide(src->format) ? reduce_wide(scratch, src, &dst)
	                                                         : reduce_packed(scratch, src, &dst);
	dd_arena_restore(scratch, mark);
	return status;
}

dd_status draw_surface_area_downscale(dd_image_view src, dd_arena* scratch, dd_image_slice dst)
{
	size_t row;
	size_t dst_row;
	if (src.format == DD_PIXEL_NV12)
	{
		if (dst.format != DD_PIXEL_NV12 ||
		    !nv12_ok(src.pixels, src.stride, src.width, src.height, src.chroma, src.chroma_stride) ||
		    !nv12_ok(dst.pixels, dst.stride, dst.width, dst.height, dst.chroma, dst.chroma_stride) ||
		    (dst.width & 1) != 0 || (dst.height & 1) != 0 || dst.width > src.width || dst.height > src.height)
		{
			return DD_INVALID_ARGUMENT;
		}
		const dd_arena_mark mark = dd_arena_save(scratch);
		const dd_status status = reduce_nv12(scratch, &src, &dst);
		dd_arena_restore(scratch, mark);
		return status;
	}
	if (!view_ok(&src, &row) || !is_colour(src.format) || !slice_ok(&dst, &dst_row))
	{
		return DD_INVALID_ARGUMENT;
	}
	return draw_surface_reduce(&src, scratch, dst);
}

// ---- Bilinear resizing ----------------------------------------------------------------------------------------------

// The sample pair and weight each destination sample interpolates between: its first source sample, and the share of
// the second, in 256ths, where the second is the one after it, clamped to the source.
typedef struct draw_lerp_axis
{
	dd_slice_i32 first;
	dd_slice_u16 weight;
} draw_lerp_axis;

static dd_status lerp_axis(dd_arena* arena, int32_t src_n, int32_t dst_n, draw_lerp_axis* axis)
{
	int32_t* const first = dd_arena_array(arena, (size_t)dst_n, sizeof(int32_t), _Alignof(int32_t));
	uint16_t* const weight = dd_arena_array(arena, (size_t)dst_n, sizeof(uint16_t), _Alignof(uint16_t));
	if (first == NULL || weight == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (int32_t i = 0; i < dst_n; ++i)
	{
		// Sample centres, so the outer half sample clamps to the edge rather than reaching past it.
		const double pos = clamp_d((((double)i + 0.5) * (double)src_n) / (double)dst_n - 0.5, 0.0, (double)(src_n - 1));
		const int32_t base = (int32_t)pos;
		first[i] = base;
		weight[i] = (uint16_t)round((pos - (double)base) * 256.0);
	}
	axis->first = ld_slice_i32_make(first, (size_t)dst_n);
	axis->weight = ld_slice_u16_make(weight, (size_t)dst_n);
	return DD_OK;
}

static void bilinear_packed(const dd_image_view* src, const dd_image_slice* dst, const draw_lerp_axis* across,
                            const draw_lerp_axis* down)
{
	for (int32_t y = 0; y < dst->height; ++y)
	{
		const int32_t y0 = down->first.p[y];
		const int32_t y1 = min_i32(y0 + 1, src->height - 1);
		const int32_t wy = (int32_t)down->weight.p[y];
		const uint8_t* const row0 = view_row(src, y0);
		const uint8_t* const row1 = view_row(src, y1);
		uint8_t* const to = slice_row(dst, y);
		for (int32_t x = 0; x < dst->width; ++x)
		{
			const size_t x0 = (size_t)across->first.p[x] * 4;
			const size_t x1 = (size_t)min_i32(across->first.p[x] + 1, src->width - 1) * 4;
			const int32_t wx = (int32_t)across->weight.p[x];
			for (size_t c = 0; c < 4; ++c)
			{
				const int32_t top = row0[x0 + c] * (256 - wx) + row0[x1 + c] * wx;
				const int32_t bottom = row1[x0 + c] * (256 - wx) + row1[x1 + c] * wx;
				to[(size_t)x * 4 + c] = (uint8_t)((top * (256 - wy) + bottom * wy + 32768) >> 16);
			}
		}
	}
}

// Wide pixels interpolate in 64 bits.
static void bilinear_wide(const dd_image_view* src, const dd_image_slice* dst, const draw_lerp_axis* across,
                          const draw_lerp_axis* down)
{
	for (int32_t y = 0; y < dst->height; ++y)
	{
		const int32_t y0 = down->first.p[y];
		const int32_t y1 = min_i32(y0 + 1, src->height - 1);
		const int64_t wy = down->weight.p[y];
		const uint8_t* const row0 = view_row(src, y0);
		const uint8_t* const row1 = view_row(src, y1);
		uint8_t* const to = slice_row(dst, y);
		for (int32_t x = 0; x < dst->width; ++x)
		{
			const size_t x0 = (size_t)across->first.p[x] * 4;
			const size_t x1 = (size_t)min_i32(across->first.p[x] + 1, src->width - 1) * 4;
			const int64_t wx = across->weight.p[x];
			for (size_t c = 0; c < 4; ++c)
			{
				const int64_t top = (int64_t)load16(row0 + 2 * (x0 + c)) * (256 - wx) +
				                    (int64_t)load16(row0 + 2 * (x1 + c)) * wx;
				const int64_t bottom = (int64_t)load16(row1 + 2 * (x0 + c)) * (256 - wx) +
				                       (int64_t)load16(row1 + 2 * (x1 + c)) * wx;
				store16(to + 2 * ((size_t)x * 4 + c), (uint16_t)((top * (256 - wy) + bottom * wy + 32768) >> 16));
			}
		}
	}
}

dd_status draw_surface_bilinear_resize(dd_image_view src, dd_arena* scratch, dd_image_slice dst)
{
	size_t row;
	size_t dst_row;
	if (!view_ok(&src, &row) || !is_colour(src.format) || !slice_ok(&dst, &dst_row) || dst.format != src.format)
	{
		return DD_INVALID_ARGUMENT;
	}
	const dd_arena_mark mark = dd_arena_save(scratch);
	draw_lerp_axis across;
	draw_lerp_axis down;
	dd_status status = lerp_axis(scratch, src.width, dst.width, &across);
	if (status == DD_OK)
	{
		status = lerp_axis(scratch, src.height, dst.height, &down);
	}
	if (status == DD_OK)
	{
		if (draw_pixel_is_wide(src.format))
		{
			bilinear_wide(&src, &dst, &across, &down);
		}
		else
		{
			bilinear_packed(&src, &dst, &across, &down);
		}
	}
	dd_arena_restore(scratch, mark);
	return status;
}

// ---- Eight and sixteen bits -----------------------------------------------------------------------------------------

// Copies src into dst, which is its size and format.
static dd_status copy_whole(const dd_image_view* src, size_t row, const dd_image_slice* dst)
{
	if (dst->format != src->format || dst->width != src->width || dst->height != src->height)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (int32_t y = 0; y < src->height; ++y)
	{
		memcpy(slice_row(dst, y), view_row(src, y), row);
	}
	return DD_OK;
}

dd_status draw_surface_to_8_bit(dd_image_view src, dd_image_slice dst)
{
	size_t row;
	size_t dst_row;
	if (!view_ok(&src, &row) || !slice_ok(&dst, &dst_row) || !is_colour(src.format))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (draw_pixel_is_packed(src.format))
	{
		return copy_whole(&src, row, &dst);
	}
	const bool alpha = draw_pixel_has_alpha(src.format);
	if (dst.format != (alpha ? DD_PIXEL_BGRA8 : DD_PIXEL_BGRX8) || dst.width != src.width || dst.height != src.height)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (int32_t y = 0; y < dst.height; ++y)
	{
		const uint8_t* const from = view_row(&src, y);
		uint8_t* const to = slice_row(&dst, y);
		for (int32_t x = 0; x < dst.width; ++x)
		{
			const uint8_t* const in = from + (size_t)x * 8;
			uint8_t* const o = to + (size_t)x * 4;
			o[0] = (uint8_t)narrow16(load16(in + 4));
			o[1] = (uint8_t)narrow16(load16(in + 2));
			o[2] = (uint8_t)narrow16(load16(in + 0));
			o[3] = (uint8_t)(alpha ? narrow16(load16(in + 6)) : 0xffu);
		}
	}
	return DD_OK;
}

dd_status draw_surface_to_16_bit(dd_image_view src, dd_image_slice dst)
{
	size_t row;
	size_t dst_row;
	if (!view_ok(&src, &row) || !slice_ok(&dst, &dst_row) || !is_colour(src.format))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (draw_pixel_is_wide(src.format))
	{
		return copy_whole(&src, row, &dst);
	}
	const bool alpha = draw_pixel_has_alpha(src.format);
	if (dst.format != (alpha ? DD_PIXEL_RGBA16 : DD_PIXEL_RGBX16) || dst.width != src.width || dst.height != src.height)
	{
		return DD_INVALID_ARGUMENT;
	}
	for (int32_t y = 0; y < dst.height; ++y)
	{
		const uint8_t* const from = view_row(&src, y);
		uint8_t* const to = slice_row(&dst, y);
		for (int32_t x = 0; x < dst.width; ++x)
		{
			const uint8_t* const in = from + (size_t)x * 4;
			uint8_t* const o = to + (size_t)x * 8;
			store16(o + 0, (uint16_t)(in[2] * 257u));
			store16(o + 2, (uint16_t)(in[1] * 257u));
			store16(o + 4, (uint16_t)(in[0] * 257u));
			store16(o + 6, (uint16_t)(alpha ? in[3] * 257u : 0xffffu));
		}
	}
	return DD_OK;
}

// ---- Tone mapping ---------------------------------------------------------------------------------------------------

// Whether map holds a whole cube: at least two samples a side, and every sample of it.
static bool tone_map_complete(const draw_tone_map* map)
{
	size_t samples;
	if (map == NULL || map->size <= 1)
	{
		return false;
	}
	const size_t n = (size_t)map->size;
	if (!dd_mul_size(n, n, &samples) || !dd_mul_size(samples, n, &samples) || !dd_mul_size(samples, 4, &samples))
	{
		return false;
	}
	return map->samples.len >= samples;
}

// A signal located on one axis of the cube: the sample below it, and how far it lies towards the next.
typedef struct draw_cube_axis
{
	int32_t index;
	float weight;
} draw_cube_axis;

static draw_cube_axis locate_in_cube(uint16_t signal, int32_t last, float scale)
{
	const float x = (float)signal * scale;
	draw_cube_axis axis;
	axis.index = min_i32((int32_t)x, last - 1);
	axis.weight = x - (float)axis.index;
	return axis;
}

static float lerp_f(float a, float c, float t)
{
	return a + (c - a) * t;
}

// One pixel of R'G'B' signal through a whole cube: the eight samples around the signal, blended by distance, and each
// channel rounded to a byte. The fourth byte is 0xff.
static uint32_t tone_map_pixel(const draw_tone_map* map, uint16_t red, uint16_t green, uint16_t blue)
{
	const int32_t last = map->size - 1;
	const float scale = (float)last / 65535.0f;
	const float to_byte = 255.0f / 65535.0f;
	const size_t step_g = (size_t)map->size * 4;
	const size_t step_b = step_g * (size_t)map->size;
	const draw_cube_axis r = locate_in_cube(red, last, scale);
	const draw_cube_axis g = locate_in_cube(green, last, scale);
	const draw_cube_axis b = locate_in_cube(blue, last, scale);
	const uint16_t* const c = map->samples.p +
	                          ((size_t)b.index * step_b + (size_t)g.index * step_g + (size_t)r.index * 4);
	uint32_t pixel = 0xffu << 24;
	for (size_t channel = 0; channel < 3; ++channel)
	{
		const float x00 = lerp_f((float)c[channel], (float)c[4 + channel], r.weight);
		const float x10 = lerp_f((float)c[step_g + channel], (float)c[step_g + 4 + channel], r.weight);
		const float x01 = lerp_f((float)c[step_b + channel], (float)c[step_b + 4 + channel], r.weight);
		const float x11 = lerp_f((float)c[step_b + step_g + channel], (float)c[step_b + step_g + 4 + channel],
		                         r.weight);
		const float v = lerp_f(lerp_f(x00, x10, g.weight), lerp_f(x01, x11, g.weight), b.weight);
		const uint32_t rounded = (uint32_t)(v * to_byte + 0.5f);
		const uint32_t byte = rounded < 255u ? rounded : 255u;
		pixel |= byte << (16 - 8 * channel);
	}
	return pixel;
}

dd_status draw_tone_map_apply(const draw_tone_map* map, dd_view_u16 rgb48, dd_slice_u32 out)
{
	size_t samples;
	if (map == NULL || !dd_mul_size(out.len, 3, &samples) || rgb48.len != samples)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!tone_map_complete(map))
	{
		ld_slice_u32_fill(out, 0);
		return DD_OK;
	}
	for (size_t i = 0; i < out.len; ++i)
	{
		out.p[i] = tone_map_pixel(map, rgb48.p[3 * i], rgb48.p[3 * i + 1], rgb48.p[3 * i + 2]);
	}
	return DD_OK;
}

dd_status draw_surface_tone_map(const draw_tone_map* map, dd_image_view src, dd_image_slice dst)
{
	size_t row;
	size_t dst_row;
	if (map == NULL || !view_ok(&src, &row) || !draw_pixel_is_wide(src.format) || !slice_ok(&dst, &dst_row) ||
	    dst.format != DD_PIXEL_BGRX8 || dst.width != src.width || dst.height != src.height)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!tone_map_complete(map))
	{
		for (int32_t y = 0; y < dst.height; ++y)
		{
			memset(slice_row(&dst, y), 0, dst_row);
		}
		return DD_OK;
	}
	for (int32_t y = 0; y < dst.height; ++y)
	{
		const uint8_t* const from = view_row(&src, y);
		uint8_t* const to = slice_row(&dst, y);
		for (int32_t x = 0; x < dst.width; ++x)
		{
			const uint8_t* const in = from + (size_t)x * 8;
			store32(to + (size_t)x * 4, tone_map_pixel(map, load16(in), load16(in + 2), load16(in + 4)));
		}
	}
	return DD_OK;
}

// ---- Sizes ----------------------------------------------------------------------------------------------------------

// n * num / den, rounded to the nearest; -1 when den is zero.
static int64_t mul_div(int64_t n, int64_t num, int64_t den)
{
	return den != 0 ? (n * num + den / 2) / den : -1;
}

// dims scaled by s parts of DRAW_SCALE_DENOM, each side at least one. With dont_scale_up, dims already at or past one
// is returned as it is.
static ld_size scaled_size(ld_size dims, int64_t s, bool dont_scale_up)
{
	if (dont_scale_up && s >= DRAW_SCALE_DENOM)
	{
		return dims;
	}
	const int64_t w = mul_div(dims.width, s, DRAW_SCALE_DENOM);
	const int64_t h = mul_div(dims.height, s, DRAW_SCALE_DENOM);
	ld_size r;
	r.width = (int32_t)(w > 1 ? w : 1);
	r.height = (int32_t)(h > 1 ? h : 1);
	return r;
}

ld_size draw_scale_dimensions_to_square(ld_size dims, int32_t limit, bool dont_scale_up)
{
	const int64_t sx = mul_div(limit, DRAW_SCALE_DENOM, dims.width);
	const int64_t sy = mul_div(limit, DRAW_SCALE_DENOM, dims.height);
	return scaled_size(dims, sy < sx ? sy : sx, dont_scale_up);
}

ld_size draw_scale_dimensions_to_size(ld_size dims, ld_size limit, bool dont_scale_up)
{
	if (ld_size_is_empty(limit))
	{
		return dims;
	}
	const int64_t sx = mul_div(limit.width, DRAW_SCALE_DENOM, dims.width);
	const int64_t sy = mul_div(limit.height, DRAW_SCALE_DENOM, dims.height);
	return scaled_size(dims, sy < sx ? sy : sx, dont_scale_up);
}

ld_rect draw_scale_dimensions_to_rect(ld_size dims, ld_rect limit, bool dont_scale_up)
{
	const ld_size extent = {limit.right - limit.left, limit.bottom - limit.top};
	const ld_size fitted = draw_scale_dimensions_to_size(dims, extent, dont_scale_up);
	const int32_t x = (extent.width - fitted.width) / 2;
	const int32_t y = (extent.height - fitted.height) / 2;
	ld_rect r;
	r.left = limit.left + x;
	r.top = limit.top + y;
	r.right = limit.left + x + fitted.width;
	r.bottom = limit.top + y + fitted.height;
	return r;
}

int32_t draw_calc_scale_down_factor(ld_size dims_in, ld_size size_out)
{
	if (size_out.width > 0 || size_out.height > 0)
	{
		if (dims_in.width / 8 >= size_out.width && dims_in.height / 8 >= size_out.height)
		{
			return 8;
		}
		if (dims_in.width / 4 >= size_out.width && dims_in.height / 4 >= size_out.height)
		{
			return 4;
		}
		if (dims_in.width / 2 >= size_out.width && dims_in.height / 2 >= size_out.height)
		{
			return 2;
		}
	}
	return 1;
}

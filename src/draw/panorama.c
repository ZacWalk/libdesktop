// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: panoramas: an equirectangular picture's area-reduced levels, and its projection through a camera, drawn a
// segment of eight pixels at a time between exact projections, with the level each segment's footprint asks for.

#include "panorama.h"

#include "libdesktop/draw/panorama.h"
#include "libdesktop/draw/replay.h"
#include "surface_internal.h"

#include <math.h>
#include <string.h>

enum
{
	DRAW_PANORAMA_SEGMENT = 8,
	DRAW_PANORAMA_ALIGN = 16
};
static const double draw_pano_pi = 3.14159265358979323846;

// The block: this record, then each reduced level's pixels.
struct draw_panorama_source
{
	draw_panorama_levels levels;
	void* owned_block; // the block create took, which the record's alignment may have moved it into; null from init
	size_t size;
};

typedef struct draw_pano_basis
{
	double yaw_sin;
	double yaw_cos;
	double pitch_sin;
	double pitch_cos;
	double half_x;
	double half_y;
	double longitude;
	double latitude;
	double u_scale;
	double v_scale;
	double width;
	double height;
} draw_pano_basis;

typedef struct draw_pano_sample
{
	double u;
	double v;
	double latitude;
} draw_pano_sample;

bool draw_panorama_camera_valid(const draw_panorama_params* p)
{
	return isfinite(p->yaw) && isfinite(p->pitch) && isfinite(p->longitude_left) && isfinite(p->latitude_top) &&
	       isfinite(p->tan_half_fov) && p->tan_half_fov > 0.0f && isfinite(p->aspect) && p->aspect > 0.0f &&
	       isfinite(p->u_scale) && p->u_scale > 0.0f && isfinite(p->v_scale) && p->v_scale > 0.0f;
}

static bool draw_pano_rows_valid(int32_t width, int32_t height, ptrdiff_t stride, size_t bpp)
{
	size_t row;
	return width > 0 && height > 0 && stride > 0 && dd_mul_size((size_t)width, bpp, &row) && row <= (size_t)stride &&
	       (size_t)(height - 1) <= ((size_t)PTRDIFF_MAX - row) / (size_t)stride;
}

dd_status draw_panorama_view_ok(dd_image_view view)
{
	if (!draw_pixel_is_packed(view.format) && !draw_pixel_is_wide(view.format))
	{
		return DD_UNSUPPORTED;
	}
	if (view.pixels == NULL ||
	    (view.orientation != DD_ORIENTATION_NONE && view.orientation != DD_ORIENTATION_TOP_LEFT) ||
	    !draw_pano_rows_valid(view.width, view.height, view.stride, draw_pixel_size(view.format)))
	{
		return DD_INVALID_ARGUMENT;
	}
	return DD_OK;
}

// The level after one of width by height, while there is one: half each side, at least one.
static bool draw_pano_next(int32_t width, int32_t height, ld_size* next)
{
	if (width <= 64 && height <= 32)
	{
		return false;
	}
	next->width = width > 1 ? width / 2 : 1;
	next->height = height > 1 ? height / 2 : 1;
	return true;
}

dd_status draw_panorama_prepare(dd_image_view source, dd_arena* pixels, dd_arena* scratch, draw_panorama_levels* out)
{
	ld_size next;
	out->count = 0;
	if (!draw_pixel_is_packed(source.format) && !draw_pixel_is_wide(source.format))
	{
		return DD_UNSUPPORTED;
	}
	out->views[out->count++] = source;
	while (draw_pano_next(source.width, source.height, &next))
	{
		size_t stride;
		size_t size;
		dd_image_slice reduced;
		uint8_t* memory;
		dd_status status;
		LD_CHECK(out->count < DRAW_PANORAMA_LEVELS);
		if (!draw_surface_layout(source.format, next.width, next.height, &stride, &size))
		{
			return DD_INVALID_ARGUMENT;
		}
		memory = (uint8_t*)dd_arena_alloc_uninit(pixels, size, DRAW_PANORAMA_ALIGN);
		if (memory == NULL)
		{
			return DD_NO_MEMORY;
		}
		status = draw_surface_make(ld_slice_u8_make(memory, size), source.format, next.width, next.height, &reduced);
		if (status == DD_OK)
		{
			status = draw_surface_reduce(&source, scratch, reduced);
		}
		if (status != DD_OK)
		{
			return status;
		}
		source = dd_image_slice_view(reduced);
		out->views[out->count++] = source;
	}
	return DD_OK;
}

// The bytes the reduced levels of a view take, each at the panorama's alignment.
static bool draw_pano_levels_size(dd_image_view view, size_t* total)
{
	int32_t width = view.width;
	int32_t height = view.height;
	ld_size next;
	size_t sum = 0;
	size_t count = 1;
	while (draw_pano_next(width, height, &next))
	{
		size_t stride;
		size_t size;
		if (count >= DRAW_PANORAMA_LEVELS ||
		    !draw_surface_layout(view.format, next.width, next.height, &stride, &size) ||
		    !dd_align_size(size, DRAW_PANORAMA_ALIGN, &size) || !dd_add_size(sum, size, &sum))
		{
			return false;
		}
		width = next.width;
		height = next.height;
		++count;
	}
	*total = sum;
	return true;
}

size_t draw_panorama_source_size(dd_image_view view)
{
	size_t levels;
	size_t head;
	size_t total;
	if (draw_panorama_view_ok(view) != DD_OK || !draw_pano_levels_size(view, &levels) ||
	    !dd_align_size(sizeof(struct draw_panorama_source), DRAW_PANORAMA_ALIGN, &head) ||
	    !dd_add_size(head, levels, &total) || !dd_add_size(total, DRAW_PANORAMA_ALIGN, &total))
	{
		return 0;
	}
	return total;
}

dd_status draw_panorama_source_init(dd_slice_u8 block, dd_image_view view, dd_arena* scratch,
                                    draw_panorama_source** out)
{
	const dd_status valid = draw_panorama_view_ok(view);
	size_t size;
	size_t head;
	dd_arena pixels;
	draw_panorama_source* source;
	dd_status status;
	if (valid != DD_OK)
	{
		return valid;
	}
	size = draw_panorama_source_size(view);
	if (out == NULL || scratch == NULL || size == 0 || block.p == NULL || block.len < size ||
	    !dd_align_size(sizeof(struct draw_panorama_source), DRAW_PANORAMA_ALIGN, &head))
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t pad = (size_t)((DRAW_PANORAMA_ALIGN - ((uintptr_t)block.p & (DRAW_PANORAMA_ALIGN - 1))) &
	                            (DRAW_PANORAMA_ALIGN - 1));
	const dd_slice_u8 aligned = ld_slice_u8_sub(block, pad, block.len - pad);
	source = (draw_panorama_source*)(void*)aligned.p;
	memset(source, 0, sizeof *source);
	source->size = size;
	// The levels' pixels come from the block past the record, which the size measured to hold them.
	dd_arena_init(&pixels, ld_slice_u8_sub(aligned, head, aligned.len - head));
	status = draw_panorama_prepare(view, &pixels, scratch, &source->levels);
	if (status != DD_OK)
	{
		return status;
	}
	*out = source;
	return DD_OK;
}

dd_status draw_panorama_source_create(dd_image_view view, const dd_allocator* alloc, dd_arena* scratch,
                                      draw_panorama_source** out)
{
	const dd_status valid = draw_panorama_view_ok(view);
	const size_t size = draw_panorama_source_size(view);
	uint8_t* block;
	draw_panorama_source* source = NULL;
	dd_status status;
	if (valid != DD_OK)
	{
		return valid;
	}
	if (out == NULL || alloc == NULL || size == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	block = (uint8_t*)dd_alloc(alloc, size);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	status = draw_panorama_source_init(ld_slice_u8_make(block, size), view, scratch, &source);
	if (status != DD_OK)
	{
		dd_free(alloc, block, size);
		return status;
	}
	source->owned_block = block;
	*out = source;
	return DD_OK;
}

const draw_panorama_levels* draw_panorama_source_levels(const draw_panorama_source* source)
{
	return &source->levels;
}

void draw_panorama_source_destroy(draw_panorama_source* source, const dd_allocator* alloc)
{
	if (source == NULL || source->owned_block == NULL)
	{
		return;
	}
	dd_free(alloc, source->owned_block, source->size);
}

dd_status draw_panorama_render(const draw_panorama_source* source, const draw_panorama_params* camera,
                               dd_image_slice target)
{
	if (source == NULL || camera == NULL || !draw_panorama_camera_valid(camera) || target.pixels == NULL ||
	    target.format != DD_PIXEL_BGRA8 || !draw_pano_rows_valid(target.width, target.height, target.stride, 4))
	{
		return DD_INVALID_ARGUMENT;
	}
	const ld_rect dst = {0, 0, target.width, target.height};
	draw_painter painter;
	draw_panorama_op op;
	const draw_color clear = {0.0f, 0.0f, 0.0f, 0.0f};
	memset(&painter, 0, sizeof painter);
	painter.canvas = draw_canvas_of(target);
	painter.clip = dst;
	painter.k = draw_kernels_plain();
	memset(&op, 0, sizeof op);
	op.dst = dst;
	op.alpha = 1.0f;
	draw_paint_clear(&painter, dst, clear);
	draw_panorama_paint(&painter, &source->levels, &op, camera);
	return DD_OK;
}

static draw_pano_sample draw_pano_project(const draw_pano_basis* b, double x, double y)
{
	const double cx = (2.0 * x / b->width - 1.0) * b->half_x;
	const double cy = (1.0 - 2.0 * y / b->height) * b->half_y;
	const double py = cy * b->pitch_cos + b->pitch_sin;
	const double pz = -cy * b->pitch_sin + b->pitch_cos;
	const double px = cx * b->yaw_cos + pz * b->yaw_sin;
	const double z = -cx * b->yaw_sin + pz * b->yaw_cos;
	const double lat = atan2(py, hypot(cx, pz));
	const double turn = 2.0 * draw_pano_pi;
	double relative = fmod(atan2(px, z) - b->longitude, turn);
	if (relative < 0.0)
	{
		relative += turn;
	}
	return (draw_pano_sample){fmin(relative / turn, 0.9999999999999999) * b->u_scale,
	                          (b->latitude - lat) / draw_pano_pi * b->v_scale, lat};
}

static double draw_pano_unwrap(double from, double to, double turn)
{
	const double delta = to - from;
	if (delta > turn * 0.5)
	{
		return to - turn;
	}
	if (delta < -turn * 0.5)
	{
		return to + turn;
	}
	return to;
}

static size_t draw_pano_level(const draw_panorama_levels* levels, draw_pano_sample a, draw_pano_sample b,
                              draw_pano_sample down, double step, double turn)
{
	const dd_image_view* source = &levels->views[0];
	const double dx = fabs(b.u - a.u) * (double)source->width / step;
	const double dy = fabs(b.v - a.v) * (double)source->height / step;
	const double vx = fabs(draw_pano_unwrap(a.u, down.u, turn) - a.u) * (double)source->width;
	const double vy = fabs(down.v - a.v) * (double)source->height;
	const double footprint = fmax(fmax(dx, dy), fmax(vx, vy));
	if (footprint <= 1.0)
	{
		return 0;
	}
	return (size_t)fmin(log2(footprint), (double)(levels->count - 1));
}

static float draw_pano_channel(const dd_image_view* image, int32_t x, int32_t y, size_t channel)
{
	const uint8_t* row = image->pixels + (ptrdiff_t)y * image->stride;
	if (draw_pixel_is_packed(image->format))
	{
		return (float)row[(size_t)x * 4 + 2 - channel] * (1.0f / 255.0f);
	}
	uint16_t value;
	memcpy(&value, row + (size_t)x * 8 + channel * 2, sizeof value);
	return (float)value * (1.0f / 65535.0f);
}

static draw_color draw_pano_colour(const dd_image_view* image, double u, double v, bool wrap, float alpha)
{
	double x = u * (double)image->width - 0.5;
	const double y = fmax(0.0, v * (double)image->height - 0.5);
	if (!wrap)
	{
		x = fmax(0.0, x);
	}
	const int32_t xi = (int32_t)floor(x);
	const int32_t y0 = (int32_t)y;
	const int32_t x0 = xi < 0 ? image->width - 1 : xi;
	const int32_t x1 = x0 + 1 < image->width ? x0 + 1 : wrap ? 0 : x0;
	const int32_t y1 = y0 + 1 < image->height ? y0 + 1 : y0;
	const float fx = (float)(x - (double)xi);
	const float fy = (float)(y - (double)y0);
	float rgb[3];
	for (size_t c = 0; c < 3; ++c)
	{
		const float a = draw_pano_channel(image, x0, y0, c);
		const float b = draw_pano_channel(image, x1, y0, c);
		const float d = draw_pano_channel(image, x0, y1, c);
		const float e = draw_pano_channel(image, x1, y1, c);
		const float top = a + (b - a) * fx;
		const float bottom = d + (e - d) * fx;
		rgb[c] = top + (bottom - top) * fy;
	}
	return (draw_color){rgb[0], rgb[1], rgb[2], alpha};
}

void draw_panorama_paint(const draw_painter* painter, const draw_panorama_levels* levels, const draw_panorama_op* op,
                         const draw_panorama_params* params)
{
	const ld_rect dst = op->dst;
	const ld_rect clip = draw_clip_rect(painter, dst);
	if (ld_rect_is_empty(clip))
	{
		return;
	}
	const draw_panorama_params* p = params;
	const draw_pano_basis b = {sin((double)p->yaw),
	                           cos((double)p->yaw),
	                           sin((double)p->pitch),
	                           cos((double)p->pitch),
	                           (double)p->tan_half_fov,
	                           (double)p->tan_half_fov / (double)p->aspect,
	                           remainder((double)p->longitude_left, 2.0 * draw_pano_pi),
	                           (double)p->latitude_top,
	                           (double)p->u_scale,
	                           (double)p->v_scale,
	                           (double)dst.right - dst.left,
	                           (double)dst.bottom - dst.top};

	/* Anchor segments to the command rather than the clip, so damage or a different band layout cannot shift the
	   sample. */
	const int64_t first = ((int64_t)clip.left - dst.left) / DRAW_PANORAMA_SEGMENT * DRAW_PANORAMA_SEGMENT;
	for (int32_t y = clip.top; y < clip.bottom; ++y)
	{
		const double row = (double)y - dst.top + 0.5;
		for (int64_t segment = (int64_t)dst.left + first; segment < clip.right; segment += DRAW_PANORAMA_SEGMENT)
		{
			const double col = (double)segment - dst.left + 0.5;
			const draw_pano_sample a = draw_pano_project(&b, col, row);
			draw_pano_sample end = draw_pano_project(&b, col + DRAW_PANORAMA_SEGMENT, row);
			end.u = draw_pano_unwrap(a.u, end.u, b.u_scale);
			const int32_t from = segment < clip.left ? clip.left : (int32_t)segment;
			const int32_t to = segment + DRAW_PANORAMA_SEGMENT < clip.right ? (int32_t)(segment + DRAW_PANORAMA_SEGMENT)
			                                                                : clip.right;
			const bool exact = fabs(a.latitude) > 1.483 || fabs(end.latitude) > 1.483 ||
			                   (p->pitch > 1.45f || p->pitch < -1.45f) ||
			                   (!p->wraps && (a.u < 0.0 || a.u >= 1.0 || end.u < 0.0 || end.u >= 1.0)) || a.v < 0.0 ||
			                   a.v >= 1.0 || end.v < 0.0 || end.v >= 1.0;
			const size_t level = exact ? 0
			                           : draw_pano_level(levels, a, end, draw_pano_project(&b, col, row + 1.0),
			                                             DRAW_PANORAMA_SEGMENT, b.u_scale);
			for (int32_t x = from; x < to; ++x)
			{
				double u;
				double v;
				size_t at = level;
				if (exact)
				{
					const double px = (double)x - dst.left + 0.5;
					const draw_pano_sample sample = draw_pano_project(&b, px, row);
					draw_pano_sample right = draw_pano_project(&b, px + 1.0, row);
					right.u = draw_pano_unwrap(sample.u, right.u, b.u_scale);
					u = sample.u;
					v = sample.v;
					if (u < 0.0 || u >= 1.0 || v < 0.0 || v >= 1.0)
					{
						continue;
					}
					at = draw_pano_level(levels, sample, right, draw_pano_project(&b, px, row + 1.0), 1.0, b.u_scale);
				}
				else
				{
					const double t = (double)((int64_t)x - segment) / DRAW_PANORAMA_SEGMENT;
					u = a.u + (end.u - a.u) * t;
					v = a.v + (end.v - a.v) * t;
					u -= floor(u / b.u_scale) * b.u_scale;
					if (u >= 1.0)
					{
						continue;
					}
				}
				const draw_color c = draw_pano_colour(&levels->views[at], u, v, p->wraps, op->alpha);
				draw_blend_over(draw_pixel(painter, x, y), c, 1.0f, painter->canvas.opaque);
			}
		}
	}
}

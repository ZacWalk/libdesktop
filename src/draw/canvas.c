// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: draw's CPU canvas primitives: what each command of a draw list paints into a canvas. Colour, coverage and
// source come from each primitive's own geometry alone, so a clipped painter draws exactly what the whole canvas does
// inside its clip. Runs of one colour and image rows blend through the kernels; a pixel blended alone takes the scalar
// blend. Internal to draw.

#include "canvas.h"

#include <float.h>
#include <math.h>
#include <string.h>

// The shape samplers sample a pixel's coverage at the centres of a four by four grid of cells.
// A decision made from the pixel's centre is held clear of rounding by draw_decision_margin.
enum
{
	DRAW_CANVAS_SAMPLES = 4,
	DRAW_CANVAS_SAMPLE_COUNT = 16
};

// The farthest a pixel's sixteen samples lie from its centre, in pixels: 0.375 times the square root of two.
static const double draw_sample_reach = 0.375 * 1.4142135623730951;
static const double draw_decision_margin = 1e-6;

static double draw_clampd(const double v, const double lo, const double hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

static float draw_clampf(const float v, const float lo, const float hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

static int32_t draw_clampi(const int32_t v, const int32_t lo, const int32_t hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

// A coordinate held to the range every int32 holds, then converted, as the scan converts its bounds.
static int32_t draw_coord(const double v)
{
	return (int32_t)draw_clampd(v, -1e9, 1e9);
}

// The lesser and greater of two values, each answering its first argument on a tie or a NaN.
static double draw_mind(const double a, const double b)
{
	return b < a ? b : a;
}

static double draw_maxd(const double a, const double b)
{
	return a < b ? b : a;
}

static float draw_minf(const float a, const float b)
{
	return b < a ? b : a;
}

static float draw_maxf(const float a, const float b)
{
	return a < b ? b : a;
}

static int32_t draw_mini(const int32_t a, const int32_t b)
{
	return b < a ? b : a;
}

static int32_t draw_maxi(const int32_t a, const int32_t b)
{
	return a < b ? b : a;
}

static draw_polygon_point draw_canvas_point(const ld_pointf f)
{
	draw_polygon_point p;
	p.x = (double)f.x;
	p.y = (double)f.y;
	return p;
}

// The sample at offset s of the four-by-four grid, from the pixel's edge.
static double draw_sample_offset(const int32_t s)
{
	return ((double)s + 0.5) / (double)DRAW_CANVAS_SAMPLES;
}

void draw_blend_over(uint8_t* p, const draw_color c, const float coverage, const bool opaque)
{
	const float sa = c.a * coverage;
	if (sa <= 0.0f)
	{
		return;
	}

	if (sa >= 1.0f)
	{
		p[0] = draw_to_byte(c.b);
		p[1] = draw_to_byte(c.g);
		p[2] = draw_to_byte(c.r);
		p[3] = 255;
		return;
	}

	const float da = opaque ? 1.0f : (float)p[3] / 255.0f;
	const float out_a = sa + da * (1.0f - sa);

	if (out_a <= 0.0001f)
	{
		p[0] = 0;
		p[1] = 0;
		p[2] = 0;
		p[3] = 0;
		return;
	}

	const float inv = da * (1.0f - sa);
	const float out_b = (c.b * sa + ((float)p[0] / 255.0f) * inv) / out_a;
	const float out_g = (c.g * sa + ((float)p[1] / 255.0f) * inv) / out_a;
	const float out_r = (c.r * sa + ((float)p[2] / 255.0f) * inv) / out_a;

	p[0] = draw_to_byte(out_b);
	p[1] = draw_to_byte(out_g);
	p[2] = draw_to_byte(out_r);
	p[3] = (uint8_t)(opaque ? 255 : draw_to_byte(out_a));
}

// A straight-alpha BGRA sample, its channels from 0 to 255, over one pixel, as draw_blend_over does a colour. It is
// inline, so an image's row, blended pixel by pixel on a translucent canvas, is one loop with no call in it.
static inline void draw_blend_over_bgra(uint8_t* p, const int32_t sb, const int32_t sg, const int32_t sr,
                                        const float sa, const bool opaque)
{
	if (sa <= 0.0f)
	{
		return;
	}

	if (sa >= 1.0f)
	{
		p[0] = (uint8_t)sb;
		p[1] = (uint8_t)sg;
		p[2] = (uint8_t)sr;
		p[3] = 255;
		return;
	}

	const float da = opaque ? 1.0f : (float)p[3] / 255.0f;
	const float out_a = sa + da * (1.0f - sa);

	if (out_a <= 0.0001f)
	{
		p[0] = 0;
		p[1] = 0;
		p[2] = 0;
		p[3] = 0;
		return;
	}

	const float inv = da * (1.0f - sa);
	const float out_b = ((float)sb * sa + (float)p[0] * inv) / out_a;
	const float out_g = ((float)sg * sa + (float)p[1] * inv) / out_a;
	const float out_r = ((float)sr * sa + (float)p[2] * inv) / out_a;

	p[0] = draw_to_byte(out_b / 255.0f);
	p[1] = draw_to_byte(out_g / 255.0f);
	p[2] = draw_to_byte(out_r / 255.0f);
	p[3] = (uint8_t)(opaque ? 255 : draw_to_byte(out_a));
}

static void draw_fill_pixels(uint8_t* at, const size_t count, const uint32_t value)
{
	for (size_t i = 0; i < count; ++i)
	{
		memcpy(at + 4 * i, &value, sizeof value);
	}
}

// What a run of one colour takes: the colour, its kernel form, and whether it stores or blends each run.
// It is made once per primitive.
typedef struct draw_fill_colour
{
	draw_color colour;
	draw_solid solid;
	bool store;
	bool blend;
} draw_fill_colour;

static draw_fill_colour draw_fill_colour_make(const bool opaque, const draw_color c)
{
	draw_fill_colour f;
	f.colour = c;
	f.solid = draw_solid_make(0.0f, 0.0f, 0.0f, 0.0f);
	f.store = false;
	f.blend = false;
	if (!(c.a > 0.0f))
	{
		return f;
	}

	f.solid = draw_solid_make(c.r, c.g, c.b, c.a);
	f.store = c.a >= 1.0f || (opaque && f.solid.alpha >= DRAW_ALPHA_ONE);
	f.blend = !f.store && (!opaque || f.solid.alpha > 0);
	return f;
}

// Paints the run of pixels from x0 to x1 on row y.
static void draw_fill_colour_run(const draw_painter* p, const draw_fill_colour* f, const int32_t x0, const int32_t x1,
                                 const int32_t y)
{
	if (x1 <= x0)
	{
		return;
	}
	uint8_t* at = draw_pixel(p, x0, y);
	const size_t count = (size_t)(x1 - x0);

	if (f->store)
	{
		draw_fill_pixels(at, count, f->solid.pixel);
	}
	else if (f->blend && p->canvas.opaque)
	{
		p->k->blend_solid(draw_canvas_run(at, count), &f->solid, f->solid.alpha);
	}
	else if (f->blend)
	{
		for (size_t i = 0; i < count; ++i)
		{
			draw_blend_over(at + 4 * i, f->colour, 1.0f, false);
		}
	}
}

void draw_paint_fill_rect(const draw_painter* p, const ld_rect r, const draw_color c)
{
	const ld_rect cr = draw_clip_rect(p, r);
	if (ld_rect_is_empty(cr) || c.a <= 0.0f)
	{
		return;
	}

	const draw_fill_colour f = draw_fill_colour_make(p->canvas.opaque, c);
	for (int32_t y = cr.top; y < cr.bottom; ++y)
	{
		draw_fill_colour_run(p, &f, cr.left, cr.right, y);
	}
}

void draw_paint_clear(const draw_painter* p, const ld_rect r, const draw_color c)
{
	const ld_rect cr = draw_clip_rect(p, r);
	if (ld_rect_is_empty(cr))
	{
		return;
	}

	const uint8_t a = (uint8_t)(p->canvas.opaque ? 255 : draw_to_byte(c.a));
	const uint32_t value = (uint32_t)draw_to_byte(c.b) | (uint32_t)draw_to_byte(c.g) << 8 |
	                       (uint32_t)draw_to_byte(c.r) << 16 | (uint32_t)a << 24;
	for (int32_t y = cr.top; y < cr.bottom; ++y)
	{
		draw_fill_pixels(draw_pixel(p, cr.left, y), (size_t)(cr.right - cr.left), value);
	}
}

// The pixels x0 to x1 of row y in a corner centred at ccx, ccy, each covered by how far inside its arc it lies.
static void draw_rounded_corner(const draw_painter* p, const int32_t x0, const int32_t x1, const int32_t y,
                                const int32_t ccx, const int32_t ccy, const float rf, const draw_color c)
{
	if (x0 >= x1)
	{
		return;
	}
	uint8_t* at = draw_pixel(p, x0, y);

	for (int32_t x = x0; x < x1; ++x, at += 4)
	{
		const float dx = ((float)x + 0.5f) - (float)ccx;
		const float dy = ((float)y + 0.5f) - (float)ccy;
		const float dist = sqrtf(dx * dx + dy * dy);
		const float coverage = draw_clampf(rf - dist + 0.5f, 0.0f, 1.0f);
		if (coverage > 0.0f)
		{
			draw_blend_over(at, c, coverage, p->canvas.opaque);
		}
	}
}

void draw_paint_fill_rounded_rect(const draw_painter* p, const ld_rect bounds, int32_t radius, const draw_color c)
{
	// An inverted rectangle would make the largest radius negative, below the smallest.
	if (ld_rect_is_empty(bounds))
	{
		return;
	}

	const int32_t width = bounds.right - bounds.left;
	const int32_t height = bounds.bottom - bounds.top;
	const int32_t max_radius = draw_mini(width, height) / 2;
	radius = draw_clampi(radius, 0, max_radius);

	if (radius <= 0)
	{
		draw_paint_fill_rect(p, bounds, c);
		return;
	}

	const ld_rect r = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(r))
	{
		return;
	}

	const int32_t cxl = bounds.left + radius;
	const int32_t cxr = bounds.right - radius;
	const int32_t cyt = bounds.top + radius;
	const int32_t cyb = bounds.bottom - radius;
	const float rf = (float)radius;
	const draw_fill_colour whole = draw_fill_colour_make(p->canvas.opaque, c);

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		if (y >= cyt && y < cyb)
		{
			draw_fill_colour_run(p, &whole, r.left, r.right, y);
			continue;
		}

		const int32_t ccy = y < cyt ? cyt : cyb;
		draw_rounded_corner(p, r.left, draw_mini(cxl, r.right), y, cxl, ccy, rf, c);
		draw_fill_colour_run(p, &whole, draw_maxi(cxl, r.left), draw_mini(cxr, r.right), y);
		draw_rounded_corner(p, draw_maxi(cxr, r.left), r.right, y, cxr, ccy, rf, c);
	}
}

// A rounded box in float: its edges and its corners' radius.
typedef struct draw_round_box
{
	float left;
	float top;
	float right;
	float bottom;
	float radius;
} draw_round_box;

// How much of the pixel span [a, a + 1) lies in [lo, hi).
static float draw_axis_cover(const float lo, const float hi, const float a)
{
	return draw_clampf(draw_minf(a + 1.0f, hi) - draw_maxf(a, lo), 0.0f, 1.0f);
}

// How much of pixel (x, y) a rounded box covers: by area along each axis on its straight parts, and by its centre's
// distance inside the arc at a corner, as the rounded fill covers it, so a box of whole-pixel edges covers what the
// fill does.
static float draw_round_box_cover(const draw_round_box* b, const int32_t x, const int32_t y)
{
	const float px = (float)x + 0.5f;
	const float py = (float)y + 0.5f;
	const float cxl = b->left + b->radius;
	const float cxr = b->right - b->radius;
	const float cyt = b->top + b->radius;
	const float cyb = b->bottom - b->radius;
	if (b->radius > 0.0f && (px < cxl || px > cxr) && (py < cyt || py > cyb))
	{
		const float dx = px - (px < cxl ? cxl : cxr);
		const float dy = py - (py < cyt ? cyt : cyb);
		return draw_clampf(b->radius - sqrtf(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f);
	}
	return draw_axis_cover(b->left, b->right, (float)x) * draw_axis_cover(b->top, b->bottom, (float)y);
}

void draw_paint_stroke_rounded_rect(const draw_painter* p, const ld_rect bounds, int32_t radius, const float width,
                                    const draw_color c)
{
	if (ld_rect_is_empty(bounds) || !(width > 0.0f) || !(c.a > 0.0f))
	{
		return;
	}
	const int32_t w = bounds.right - bounds.left;
	const int32_t h = bounds.bottom - bounds.top;
	radius = draw_clampi(radius, 0, draw_mini(w, h) / 2);
	const ld_rect r = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(r))
	{
		return;
	}

	const draw_round_box outer = {(float)bounds.left, (float)bounds.top, (float)bounds.right, (float)bounds.bottom,
	                              (float)radius};
	// A width past half the smaller side leaves no inside: the ring is the whole box.
	const float inset = draw_minf(width, (float)draw_mini(w, h) * 0.5f);
	const draw_round_box inner = {outer.left + inset, outer.top + inset, outer.right - inset, outer.bottom - inset,
	                              draw_maxf(outer.radius - inset, 0.0f)};
	const bool hollow = inner.right > inner.left && inner.bottom > inner.top;
	// The rows and columns the inside covers whole, where the ring has nothing.
	const int32_t hole_top = (int32_t)ceilf(inner.top + inner.radius);
	const int32_t hole_bottom = (int32_t)floorf(inner.bottom - inner.radius);
	const int32_t hole_left = (int32_t)ceilf(inner.left);
	const int32_t hole_right = (int32_t)floorf(inner.right);

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const bool holed = hollow && y >= hole_top && y + 1 <= hole_bottom;
		uint8_t* at = draw_pixel(p, r.left, y);
		for (int32_t x = r.left; x < r.right; ++x, at += 4)
		{
			float coverage;
			if (holed && x >= hole_left && x + 1 <= hole_right)
			{
				const int32_t skip = draw_mini(hole_right, r.right) - x - 1;
				x += skip;
				at += (ptrdiff_t)skip * 4;
				continue;
			}
			coverage = draw_round_box_cover(&outer, x, y);
			if (hollow && coverage > 0.0f)
			{
				coverage = draw_clampf(coverage - draw_round_box_cover(&inner, x, y), 0.0f, 1.0f);
			}
			if (coverage > 0.0f)
			{
				draw_blend_over(at, c, coverage, p->canvas.opaque);
			}
		}
	}
}

// A bar's gradient colour at a pixel: the centre colour where the vertical term wins, the corner's where the
// horizontal one does, lerped by the larger of the two.
static draw_color draw_gradient_ramp(const draw_color centre, const draw_color corner, const float cx, const float hw,
                                     const float ty, const int32_t x)
{
	const float tx = draw_minf(fabsf(((float)x + 0.5f) - cx) / hw, 1.0f);
	return draw_color_lerp(centre, corner, draw_maxf(tx, ty));
}

void draw_paint_fill_rect_gradient(const draw_painter* p, const ld_rect bounds, const draw_color centre,
                                   const draw_color corner)
{
	const ld_rect r = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(r))
	{
		return;
	}
	if (centre.a <= 0.0f && corner.a <= 0.0f)
	{
		return;
	}

	const float cx = (float)(bounds.left + bounds.right) * 0.5f;
	const float cy = (float)(bounds.top + bounds.bottom) * 0.5f;
	const float hw = draw_maxf((float)(bounds.right - bounds.left) * 0.5f, 0.5f);
	const float hh = draw_maxf((float)(bounds.bottom - bounds.top) * 0.5f, 0.5f);
	const bool opaque = p->canvas.opaque;
	const bool opaque_fill = opaque && centre.a >= 1.0f && corner.a >= 1.0f;

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const float ty = draw_minf(fabsf(((float)y + 0.5f) - cy) / hh, 1.0f);
		const float span = ty * hw;

		// [mid_left, mid_right) is where the vertical term wins and the colour is constant.
		const int32_t mid_left = draw_clampi((int32_t)ceilf(cx - span - 0.5f), r.left, r.right);
		const int32_t mid_right = draw_clampi((int32_t)floorf(cx + span - 0.5f) + 1, mid_left, r.right);

		uint8_t* at = draw_pixel(p, r.left, y);

		for (int32_t x = r.left; x < mid_left; ++x, at += 4)
		{
			draw_blend_over(at, draw_gradient_ramp(centre, corner, cx, hw, ty, x), 1.0f, opaque);
		}

		if (mid_right > mid_left)
		{
			const draw_color mid = draw_color_lerp(centre, corner, ty);

			if (opaque_fill)
			{
				const uint32_t value = (uint32_t)draw_to_byte(mid.b) | (uint32_t)draw_to_byte(mid.g) << 8 |
				                       (uint32_t)draw_to_byte(mid.r) << 16 | 0xff000000u;
				draw_fill_pixels(at, (size_t)(mid_right - mid_left), value);
				at += (ptrdiff_t)(mid_right - mid_left) * 4;
			}
			else
			{
				for (int32_t x = mid_left; x < mid_right; ++x, at += 4)
				{
					draw_blend_over(at, mid, 1.0f, opaque);
				}
			}
		}

		for (int32_t x = mid_right; x < r.right; ++x, at += 4)
		{
			draw_blend_over(at, draw_gradient_ramp(centre, corner, cx, hw, ty, x), 1.0f, opaque);
		}
	}
}

// The distances, in pixels, from the outline's edges that a border's four bands measure.
typedef struct draw_border_terms
{
	float wl;
	float wr;
	float wt;
	float wb;
} draw_border_terms;

// One of the border's four bands, the pixels of band that the ring's mitres reach.
static void draw_border_band(const draw_painter* p, const ld_rect band, const ld_rect outside,
                             const draw_border_terms* t, const draw_color inner, const draw_color outer)
{
	const float never = FLT_MAX;
	const ld_rect r = draw_clip_rect(p, band);
	if (ld_rect_is_empty(r))
	{
		return;
	}

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const float py = (float)y + 0.5f;
		const float dt = t->wt > 0.0f ? (py - (float)outside.top) / t->wt : never;
		const float db = t->wb > 0.0f ? ((float)outside.bottom - py) / t->wb : never;
		const float ty = draw_minf(dt, db);

		uint8_t* at = draw_pixel(p, r.left, y);

		for (int32_t x = r.left; x < r.right; ++x, at += 4)
		{
			const float px = (float)x + 0.5f;
			const float dl = t->wl > 0.0f ? (px - (float)outside.left) / t->wl : never;
			const float dr = t->wr > 0.0f ? ((float)outside.right - px) / t->wr : never;
			const float tt = draw_minf(draw_minf(dl, dr), ty);

			// Everything the ring does not cover interpolates past the inner edge.
			if (tt > 1.0f)
			{
				continue;
			}
			draw_blend_over(at, draw_color_lerp(outer, inner, draw_maxf(tt, 0.0f)), 1.0f, p->canvas.opaque);
		}
	}
}

void draw_paint_fill_border(const draw_painter* p, const ld_rect inside, const ld_rect outside, const draw_color inner,
                            const draw_color outer)
{
	if (inner.a <= 0.0f && outer.a <= 0.0f)
	{
		return;
	}

	draw_border_terms t;
	t.wl = (float)(inside.left - outside.left);
	t.wr = (float)(outside.right - inside.right);
	t.wt = (float)(inside.top - outside.top);
	t.wb = (float)(outside.bottom - inside.bottom);

	const ld_rect left = {outside.left, outside.top, inside.left, outside.bottom};
	const ld_rect right = {inside.right, outside.top, outside.right, outside.bottom};
	const ld_rect top = {inside.left, outside.top, inside.right, inside.top};
	const ld_rect bottom = {inside.left, inside.bottom, inside.right, outside.bottom};
	draw_border_band(p, left, outside, &t, inner, outer);
	draw_border_band(p, right, outside, &t, inner, outer);
	draw_border_band(p, top, outside, &t, inner, outer);
	draw_border_band(p, bottom, outside, &t, inner, outer);
}

void draw_paint_fill_shadow(const draw_painter* p, const ld_rect bounds, const int32_t width, const float alpha)
{
	const ld_rect r = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(r) || width <= 0 || alpha <= 0.0f)
	{
		return;
	}

	const float w = (float)width;
	const float cx = (float)(bounds.left + bounds.right) / 2.0f;
	const float cy = (float)(bounds.top + bounds.bottom) / 2.0f;
	// Half the enclosed rectangle: nothing for a shadow too small to hold both its bands.
	const float hx = draw_maxf((float)(bounds.right - bounds.left) / 2.0f - w, 0.0f);
	const float hy = draw_maxf((float)(bounds.bottom - bounds.top) / 2.0f - w, 0.0f);
	const draw_color black = {0.0f, 0.0f, 0.0f, alpha};

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const float dy = draw_maxf(fabsf(((float)y + 0.5f) - cy) - hy, 0.0f) / w;
		uint8_t* at = draw_pixel(p, r.left, y);

		for (int32_t x = r.left; x < r.right; ++x, at += 4)
		{
			const float dx = draw_maxf(fabsf(((float)x + 0.5f) - cx) - hx, 0.0f) / w;
			if (dx + dy <= 0.0f)
			{
				continue;
			}

			const float k = 1.0f - (dx * dx + dy * dy);
			if (k > 0.0f)
			{
				draw_blend_over(at, black, k * k * k, p->canvas.opaque);
			}
		}
	}
}

void draw_paint_fill_triangle(const draw_painter* p, const ld_pointf a0, const ld_pointf b0, const ld_pointf c0,
                              const draw_color colour)
{
	const draw_polygon_point a = draw_canvas_point(a0);
	const draw_polygon_point b = draw_canvas_point(b0);
	const draw_polygon_point c = draw_canvas_point(c0);

	// The least and greatest of the three, the first of each tie.
	double lo_x = a.x;
	double hi_x = a.x;
	double lo_y = a.y;
	double hi_y = a.y;
	if (b.x < lo_x)
	{
		lo_x = b.x;
	}
	if (c.x < lo_x)
	{
		lo_x = c.x;
	}
	if (hi_x < b.x)
	{
		hi_x = b.x;
	}
	if (hi_x < c.x)
	{
		hi_x = c.x;
	}
	if (b.y < lo_y)
	{
		lo_y = b.y;
	}
	if (c.y < lo_y)
	{
		lo_y = c.y;
	}
	if (hi_y < b.y)
	{
		hi_y = b.y;
	}
	if (hi_y < c.y)
	{
		hi_y = c.y;
	}

	const ld_rect tri = {(int32_t)floor(lo_x), (int32_t)floor(lo_y), (int32_t)ceil(hi_x), (int32_t)ceil(hi_y)};
	const ld_rect r = draw_clip_rect(p, tri);
	if (ld_rect_is_empty(r))
	{
		return;
	}

	const double area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
	if (fabs(area) < 0.0001)
	{
		return;
	}
	const double inv_area = 1.0 / area;

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		uint8_t* at = draw_pixel(p, r.left, y);

		for (int32_t x = r.left; x < r.right; ++x, at += 4)
		{
			const double px = (double)x + 0.5;
			const double py = (double)y + 0.5;

			const double w0 = ((b.x - px) * (c.y - py) - (b.y - py) * (c.x - px)) * inv_area;
			const double w1 = ((c.x - px) * (a.y - py) - (c.y - py) * (a.x - px)) * inv_area;
			const double w2 = 1.0 - w0 - w1;

			if (w0 >= 0.0 && w1 >= 0.0 && w2 >= 0.0)
			{
				draw_blend_over(at, colour, 1.0f, p->canvas.opaque);
			}
		}
	}
}

// A segment of a stroke, with what its distance and coverage take, prepared once.
typedef struct draw_segment
{
	double ax;
	double ay;
	double dx;
	double dy;
	double inv_len_sq;
	double len;
	double ux;
	double uy;
	double abs_nx;
	double abs_ny;
} draw_segment;

static draw_segment draw_segment_make(const draw_polygon_point a, const draw_polygon_point b)
{
	draw_segment s;
	s.ax = a.x;
	s.ay = a.y;
	s.dx = b.x - a.x;
	s.dy = b.y - a.y;
	s.inv_len_sq = 0.0;
	s.len = 0.0;
	s.ux = 0.0;
	s.uy = 0.0;
	s.abs_nx = 0.0;
	s.abs_ny = 0.0;

	const double len_sq = s.dx * s.dx + s.dy * s.dy;
	if (len_sq > 0.0)
	{
		s.inv_len_sq = 1.0 / len_sq;
		s.len = sqrt(len_sq);
		const double inv_len = 1.0 / s.len;
		s.ux = s.dx * inv_len;
		s.uy = s.dy * inv_len;
		s.abs_nx = fabs(s.uy);
		s.abs_ny = fabs(s.ux);
	}
	return s;
}

static double draw_segment_distance_sq(const draw_segment* s, const double px, const double py)
{
	const double vx = px - s->ax;
	const double vy = py - s->ay;
	if (s->inv_len_sq <= 0.0)
	{
		return vx * vx + vy * vy;
	}

	const double t = draw_clampd((vx * s->dx + vy * s->dy) * s->inv_len_sq, 0.0, 1.0);
	const double ex = vx - t * s->dx;
	const double ey = vy - t * s->dy;
	return ex * ex + ey * ey;
}

// The exact area of {(u, v) in [-0.5, 0.5]^2 : nx*u + ny*v <= dist} for a unit normal (nx, ny),
// with non-negative components.
static double draw_half_plane_coverage(const double dist, const double nx, const double ny)
{
	const double a = draw_maxd(nx, ny);
	const double b = draw_mind(nx, ny);
	const double h = 0.5 * (a + b);
	if (dist >= h)
	{
		return 1.0;
	}
	if (dist <= -h)
	{
		return 0.0;
	}
	if (b <= 1e-6)
	{
		return draw_clampd(dist / a + 0.5, 0.0, 1.0);
	}

	const double t = dist + h;
	if (t <= b)
	{
		return 0.5 * t * t / (a * b);
	}
	if (t <= a)
	{
		return (t - 0.5 * b) / a;
	}
	const double rem = a + b - t;
	return 1.0 - 0.5 * rem * rem / (a * b);
}

// A pixel's stroke coverage: each segment's analytic body, and 4x4 samples at caps and joins.
static float draw_stroke_coverage(const int32_t x, const int32_t y, const double radius, const draw_segment* segs,
                                  const size_t count)
{
	const double cx = (double)x + 0.5;
	const double cy = (double)y + 0.5;

	if (count == 1 && segs[0].len > 0.0)
	{
		const draw_segment* seg = &segs[0];
		const double vx = cx - seg->ax;
		const double vy = cy - seg->ay;
		const double proj = vx * seg->ux + vy * seg->uy;

		// Strictly inside the straight body of the segment: every point of the pixel projects inside [0, len].
		if (proj >= 0.72 && proj <= seg->len - 0.72)
		{
			const double perp = vx * (-seg->uy) + vy * seg->ux;
			const double reach = 0.5 * (seg->abs_nx + seg->abs_ny);
			if (fabs(perp) + reach <= radius)
			{
				return 1.0f;
			}
			if (fabs(perp) - reach >= radius)
			{
				return 0.0f;
			}
			return (float)(draw_half_plane_coverage(radius - perp, seg->abs_nx, seg->abs_ny) -
			               draw_half_plane_coverage(-radius - perp, seg->abs_nx, seg->abs_ny));
		}
	}

	bool all_out = true;
	for (size_t i = 0; i < count; ++i)
	{
		const double centre = sqrt(draw_segment_distance_sq(&segs[i], cx, cy));
		if (centre + draw_sample_reach < radius - draw_decision_margin)
		{
			return 1.0f;
		}
		if (centre - draw_sample_reach <= radius + draw_decision_margin)
		{
			all_out = false;
		}
	}
	if (all_out)
	{
		return 0.0f;
	}

	const double radius_sq = radius * radius;
	int32_t covered = 0;

	for (int32_t sy = 0; sy < DRAW_CANVAS_SAMPLES; ++sy)
	{
		const double py = (double)y + draw_sample_offset(sy);
		for (int32_t sx = 0; sx < DRAW_CANVAS_SAMPLES; ++sx)
		{
			const double px = (double)x + draw_sample_offset(sx);
			for (size_t i = 0; i < count; ++i)
			{
				if (draw_segment_distance_sq(&segs[i], px, py) <= radius_sq)
				{
					++covered;
					break;
				}
			}
		}
	}

	return (float)covered / (float)DRAW_CANVAS_SAMPLE_COUNT;
}

// The pixels of row y that a stroke of this radius along a-b can reach; false when it reaches none of them.
static bool draw_stroke_reach(const draw_polygon_point a0, const draw_polygon_point b0, const double radius,
                              const int32_t y, int32_t* left, int32_t* right)
{
	draw_polygon_point a = a0;
	draw_polygon_point b = b0;
	if (!isfinite(a.x) || !isfinite(a.y) || !isfinite(b.x) || !isfinite(b.y))
	{
		return false;
	}
	if (a.y > b.y)
	{
		const draw_polygon_point t = a;
		a = b;
		b = t;
	}

	const double top = (double)y - radius;
	const double bottom = (double)y + 1.0 + radius;
	if (b.y < top || a.y > bottom)
	{
		return false;
	}

	double x0 = a.x;
	double x1 = b.x;
	const double dy = b.y - a.y;
	if (dy > 0.0)
	{
		x0 = a.x + (b.x - a.x) * draw_clampd((top - a.y) / dy, 0.0, 1.0);
		x1 = a.x + (b.x - a.x) * draw_clampd((bottom - a.y) / dy, 0.0, 1.0);
	}

	*left = draw_coord(floor(draw_mind(x0, x1) - radius - 1.0));
	*right = draw_coord(ceil(draw_maxd(x0, x1) + radius + 1.0));
	return true;
}

// A segment of a polyline with the rows its stroke can reach, and its geometry.
typedef struct draw_stroke_segment
{
	size_t index;
	int32_t top;
	int32_t bottom;
	draw_segment geom;
} draw_stroke_segment;

// A segment that reaches a row, with the pixels it reaches on it.
typedef struct draw_stroke_entry
{
	draw_segment seg;
	int32_t left;
	int32_t right;
} draw_stroke_entry;

typedef struct draw_stroke_run
{
	int32_t left;
	int32_t right;
} draw_stroke_run;

// A row of a stroke, left to right: whole pixels as runs in the colour, the rest blended by coverage.
// Each pixel's coverage comes from the segments whose reach takes it in; near is their scratch, one per entry.
static void draw_stroke_row(const draw_painter* p, const draw_fill_colour* whole, const draw_stroke_entry* entries,
                            const size_t count, draw_segment* near, const int32_t left, const int32_t right,
                            const int32_t y, const draw_color c, const double radius)
{
	int32_t run = -1;

	for (int32_t x = left; x < right; ++x)
	{
		size_t n = 0;
		for (size_t i = 0; i < count; ++i)
		{
			if (x >= entries[i].left && x < entries[i].right)
			{
				near[n++] = entries[i].seg;
			}
		}

		const float covered = draw_stroke_coverage(x, y, radius, near, n);

		if (covered >= 1.0f)
		{
			if (run < 0)
			{
				run = x;
			}
			continue;
		}

		if (run >= 0)
		{
			draw_fill_colour_run(p, whole, run, x, y);
			run = -1;
		}

		if (covered > 0.0f)
		{
			draw_blend_over(draw_pixel(p, x, y), c, covered, p->canvas.opaque);
		}
	}

	if (run >= 0)
	{
		draw_fill_colour_run(p, whole, run, right, y);
	}
}

void draw_paint_line(const draw_painter* p, const ld_pointf a0, const ld_pointf b0, const float width,
                     const draw_color c)
{
	const double w = (double)width;
	if (!(w > 0.0) || c.a <= 0.0f)
	{
		return;
	}

	const draw_polygon_point a = draw_canvas_point(a0);
	const draw_polygon_point b = draw_canvas_point(b0);
	const double radius = w * 0.5;
	const ld_rect bounds = {(int32_t)floor(draw_mind(a.x, b.x) - radius - 1.0),
	                        (int32_t)floor(draw_mind(a.y, b.y) - radius - 1.0),
	                        (int32_t)ceil(draw_maxd(a.x, b.x) + radius + 1.0),
	                        (int32_t)ceil(draw_maxd(a.y, b.y) + radius + 1.0)};
	const ld_rect r = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(r))
	{
		return;
	}

	const draw_fill_colour whole = draw_fill_colour_make(p->canvas.opaque, c);
	const draw_segment seg = draw_segment_make(a, b);

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		// Only the pixels the stroke reaches on this row are sampled, not the whole box a diagonal spans.
		int32_t left = 0;
		int32_t right = 0;
		if (!draw_stroke_reach(a, b, radius, y, &left, &right))
		{
			continue;
		}
		left = draw_maxi(left, r.left);
		right = draw_mini(right, r.right);
		if (left >= right)
		{
			continue;
		}

		draw_stroke_entry entry;
		entry.seg = seg;
		entry.left = left;
		entry.right = right;
		draw_segment near;
		draw_stroke_row(p, &whole, &entry, 1, &near, left, right, y, c, radius);
	}
}

// Sorts runs by their left edge, then right, insertion-wise: a row's runs are few.
static void draw_stroke_sort_runs(draw_stroke_run* runs, const size_t n)
{
	for (size_t i = 1; i < n; ++i)
	{
		const draw_stroke_run key = runs[i];
		size_t j = i;
		while (j > 0 &&
		       (runs[j - 1].left > key.left || (runs[j - 1].left == key.left && runs[j - 1].right > key.right)))
		{
			runs[j] = runs[j - 1];
			--j;
		}
		runs[j] = key;
	}
}

dd_status draw_paint_polyline(const draw_painter* p, const draw_pointf_view points, const float width,
                              const draw_color c)
{
	const double w = (double)width;
	if (points.len < 2 || !(w > 0.0) || c.a <= 0.0f)
	{
		return DD_OK;
	}

	const dd_arena_mark mark = dd_arena_save(p->scratch);
	const size_t n = points.len;
	const size_t segments = n - 1;
	draw_polygon_point* pts = draw_arena_array(p->scratch, n, sizeof(draw_polygon_point), _Alignof(draw_polygon_point));
	draw_stroke_segment* segs = draw_arena_array(p->scratch, segments, sizeof(draw_stroke_segment),
	                                             _Alignof(draw_stroke_segment));
	draw_stroke_entry* entries = draw_arena_array(p->scratch, segments, sizeof(draw_stroke_entry),
	                                              _Alignof(draw_stroke_entry));
	draw_segment* near = draw_arena_array(p->scratch, segments, sizeof(draw_segment), _Alignof(draw_segment));
	draw_stroke_run* runs = draw_arena_array(p->scratch, segments, sizeof(draw_stroke_run), _Alignof(draw_stroke_run));
	if (pts == NULL || segs == NULL || entries == NULL || near == NULL || runs == NULL)
	{
		dd_arena_restore(p->scratch, mark);
		return DD_NO_MEMORY;
	}

	const double radius = w * 0.5;
	for (size_t i = 0; i < n; ++i)
	{
		pts[i] = draw_canvas_point(points.p[i]);
	}

	double min_x = pts[0].x;
	double min_y = pts[0].y;
	double max_x = min_x;
	double max_y = min_y;
	for (size_t i = 0; i < n; ++i)
	{
		min_x = draw_mind(min_x, pts[i].x);
		min_y = draw_mind(min_y, pts[i].y);
		max_x = draw_maxd(max_x, pts[i].x);
		max_y = draw_maxd(max_y, pts[i].y);
	}

	const ld_rect bounds = {(int32_t)floor(min_x - radius - 1.0), (int32_t)floor(min_y - radius - 1.0),
	                        (int32_t)ceil(max_x + radius + 1.0), (int32_t)ceil(max_y + radius + 1.0)};
	const ld_rect r = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(r))
	{
		dd_arena_restore(p->scratch, mark);
		return DD_OK;
	}

	// Each segment's first and last rows: a superset of the rows draw_stroke_reach answers for.
	size_t seg_count = 0;
	for (size_t i = 1; i < n; ++i)
	{
		const draw_polygon_point a = pts[i - 1];
		const draw_polygon_point b = pts[i];
		if (!isfinite(a.x) || !isfinite(a.y) || !isfinite(b.x) || !isfinite(b.y))
		{
			continue;
		}

		const double top = floor(draw_mind(a.y, b.y) - radius - 1.0) - 1.0;
		const double bottom = ceil(draw_maxd(a.y, b.y) + radius) + 2.0;
		if (bottom <= (double)r.top || top >= (double)r.bottom)
		{
			continue;
		}

		draw_stroke_segment* s = &segs[seg_count++];
		s->index = i;
		s->top = (int32_t)draw_maxd(top, (double)r.top);
		s->bottom = (int32_t)draw_mind(bottom, (double)r.bottom);
		s->geom = draw_segment_make(a, b);
	}

	const draw_fill_colour whole = draw_fill_colour_make(p->canvas.opaque, c);

	// Per row: the segments that reach it with the pixels they reach, and the merged runs of those pixels.
	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		size_t reach_count = 0;
		size_t run_count = 0;

		for (size_t s = 0; s < seg_count; ++s)
		{
			const draw_stroke_segment* sg = &segs[s];
			if (sg->top > y || sg->bottom <= y)
			{
				continue;
			}

			int32_t left = 0;
			int32_t right = 0;
			if (!draw_stroke_reach(pts[sg->index - 1], pts[sg->index], radius, y, &left, &right))
			{
				continue;
			}
			left = draw_maxi(left, r.left);
			right = draw_mini(right, r.right);
			if (left >= right)
			{
				continue;
			}

			entries[reach_count].seg = sg->geom;
			entries[reach_count].left = left;
			entries[reach_count].right = right;
			++reach_count;
			runs[run_count].left = left;
			runs[run_count].right = right;
			++run_count;
		}

		if (run_count == 0)
		{
			continue;
		}
		draw_stroke_sort_runs(runs, run_count);

		for (size_t s = 0; s < run_count;)
		{
			const int32_t left = runs[s].left;
			int32_t right = runs[s].right;
			for (++s; s < run_count && runs[s].left <= right; ++s)
			{
				right = draw_maxi(right, runs[s].right);
			}
			draw_stroke_row(p, &whole, entries, reach_count, near, left, right, y, c, radius);
		}
	}

	dd_arena_restore(p->scratch, mark);
	return DD_OK;
}

// The coverage a row's ellipse reaches at its widest, or narrowest, over its sample lines: the half width in pixels, or
// negative where none reaches the ellipse.
static double draw_ellipse_half_width(const double rx, const double cy, const double ry, const int32_t y,
                                      const bool widest)
{
	double extreme = widest ? DBL_MAX : 0.0;

	for (int32_t s = 0; s < DRAW_CANVAS_SAMPLES; ++s)
	{
		const double py = ((double)y + draw_sample_offset(s) - cy) / ry;
		extreme = widest ? draw_mind(extreme, py * py) : draw_maxd(extreme, py * py);
	}

	if (widest)
	{
		return extreme > 1.0 ? -1.0 : rx * sqrt(draw_maxd(0.0, 1.0 - extreme));
	}
	return extreme >= 1.0 ? -1.0 : rx * sqrt(1.0 - extreme);
}

// A pixel on an ellipse's edge, covered by the share of its samples inside the ellipse.
static void draw_ellipse_edge_pixel(const draw_painter* p, const int32_t x, const int32_t y, const double cx,
                                    const double cy, const double rx, const double ry, const draw_color c)
{
	int32_t covered = 0;
	for (int32_t sy = 0; sy < DRAW_CANVAS_SAMPLES; ++sy)
	{
		for (int32_t sx = 0; sx < DRAW_CANVAS_SAMPLES; ++sx)
		{
			const double px = ((double)x + draw_sample_offset(sx) - cx) / rx;
			const double py = ((double)y + draw_sample_offset(sy) - cy) / ry;
			if (px * px + py * py <= 1.0)
			{
				++covered;
			}
		}
	}
	if (covered > 0)
	{
		draw_blend_over(draw_pixel(p, x, y), c, (float)covered / (float)DRAW_CANVAS_SAMPLE_COUNT, p->canvas.opaque);
	}
}

void draw_paint_fill_ellipse(const draw_painter* p, const ld_rect bounds, const draw_color c)
{
	if (ld_rect_is_empty(bounds) || c.a <= 0.0f)
	{
		return;
	}

	const double rx = (double)(bounds.right - bounds.left) * 0.5;
	const double ry = (double)(bounds.bottom - bounds.top) * 0.5;
	if (rx <= 0.0 || ry <= 0.0)
	{
		return;
	}

	const double cx = (double)(bounds.left + bounds.right) * 0.5;
	const double cy = (double)(bounds.top + bounds.bottom) * 0.5;
	const ld_rect r = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(r))
	{
		return;
	}

	const draw_fill_colour whole = draw_fill_colour_make(p->canvas.opaque, c);

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		// Pixels no sample line reaches are skipped.
		// Between the edges, a pixel whose samples all lie inside is whole; the rest are sampled.
		const double reach = draw_ellipse_half_width(rx, cy, ry, y, true);
		if (reach < 0.0)
		{
			continue;
		}

		const int32_t first = draw_maxi(r.left, (int32_t)floor(cx - reach) - 2);
		const int32_t last = draw_mini(r.right, (int32_t)ceil(cx + reach) + 2);
		const double inner = draw_ellipse_half_width(rx, cy, ry, y, false) - draw_decision_margin;
		int32_t whole_left = last;
		int32_t whole_right = last;

		if (inner > 0.0)
		{
			whole_left = draw_clampi((int32_t)ceil(cx - inner - draw_sample_offset(0)), first, last);
			whole_right = draw_clampi((int32_t)floor(cx + inner - draw_sample_offset(DRAW_CANVAS_SAMPLES - 1)) + 1,
			                          whole_left, last);
		}

		for (int32_t x = first; x < whole_left; ++x)
		{
			draw_ellipse_edge_pixel(p, x, y, cx, cy, rx, ry, c);
		}
		draw_fill_colour_run(p, &whole, whole_left, whole_right, y);
		for (int32_t x = whole_right; x < last; ++x)
		{
			draw_ellipse_edge_pixel(p, x, y, cx, cy, rx, ry, c);
		}
	}
}

// A pixel of an outline's ring, covered by the share of its samples that lie between the outer and inner ellipses.
static void draw_ellipse_ring_pixel(const draw_painter* p, const int32_t x, const int32_t y, const double cx,
                                    const double cy, const double rx, const double ry, const double inner_rx,
                                    const double inner_ry, const draw_color c)
{
	int32_t covered = 0;
	for (int32_t sy = 0; sy < DRAW_CANVAS_SAMPLES; ++sy)
	{
		for (int32_t sx = 0; sx < DRAW_CANVAS_SAMPLES; ++sx)
		{
			const double px = (double)x + draw_sample_offset(sx);
			const double py = (double)y + draw_sample_offset(sy);
			const double ox = (px - cx) / rx;
			const double oy = (py - cy) / ry;
			const double outer = ox * ox + oy * oy;
			const double ix = (px - cx) / inner_rx;
			const double iy = (py - cy) / inner_ry;
			const double inner = ix * ix + iy * iy;
			if (outer <= 1.0 && inner >= 1.0)
			{
				++covered;
			}
		}
	}
	if (covered > 0)
	{
		draw_blend_over(draw_pixel(p, x, y), c, (float)covered / (float)DRAW_CANVAS_SAMPLE_COUNT, p->canvas.opaque);
	}
}

void draw_paint_stroke_ellipse(const draw_painter* p, const ld_rect bounds, const float width, const draw_color c)
{
	const double w = (double)width;
	if (ld_rect_is_empty(bounds) || !(w > 0.0) || c.a <= 0.0f)
	{
		return;
	}

	const double rx = (double)(bounds.right - bounds.left) * 0.5;
	const double ry = (double)(bounds.bottom - bounds.top) * 0.5;
	if (rx <= 0.0 || ry <= 0.0)
	{
		return;
	}
	if (w >= draw_mind(rx, ry))
	{
		draw_paint_fill_ellipse(p, bounds, c);
		return;
	}

	const double cx = (double)(bounds.left + bounds.right) * 0.5;
	const double cy = (double)(bounds.top + bounds.bottom) * 0.5;
	const ld_rect r = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(r))
	{
		return;
	}
	const double inner_rx = rx - w;
	const double inner_ry = ry - w;

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const double reach = draw_ellipse_half_width(rx, cy, ry, y, true);
		if (reach < 0.0)
		{
			continue;
		}

		const int32_t first = draw_maxi(r.left, (int32_t)floor(cx - reach) - 2);
		const int32_t last = draw_mini(r.right, (int32_t)ceil(cx + reach) + 2);

		// Pixels whose every sample lies inside the inner ellipse are not in the ring.
		const double hole = draw_ellipse_half_width(inner_rx, cy, inner_ry, y, false) - draw_decision_margin;
		int32_t hole_left = last;
		int32_t hole_right = last;

		if (hole > 0.0)
		{
			hole_left = draw_clampi((int32_t)ceil(cx - hole - draw_sample_offset(0)), first, last);
			hole_right = draw_clampi((int32_t)floor(cx + hole - draw_sample_offset(DRAW_CANVAS_SAMPLES - 1)) + 1,
			                         hole_left, last);
		}

		for (int32_t x = first; x < hole_left; ++x)
		{
			draw_ellipse_ring_pixel(p, x, y, cx, cy, rx, ry, inner_rx, inner_ry, c);
		}
		for (int32_t x = hole_right; x < last; ++x)
		{
			draw_ellipse_ring_pixel(p, x, y, cx, cy, rx, ry, inner_rx, inner_ry, c);
		}
	}
}

// The part of a glyph's page that lands in the target: target (x, y) reads page (x - dx, y - dy),
// with (dx, dy) the offset from src's corner to dst's; only pixels reading inside src and the page are drawn.
static bool draw_glyph_window(const draw_painter* p, const dd_image_view* page, const ld_rect src, const ld_rect dst,
                              ld_rect* out, int32_t* dx, int32_t* dy)
{
	*dx = dst.left - src.left;
	*dy = dst.top - src.top;
	const ld_rect src_on_target = {dst.left, dst.top, dst.left + (src.right - src.left),
	                               dst.top + (src.bottom - src.top)};
	const ld_rect page_on_target = {*dx, *dy, *dx + page->width, *dy + page->height};
	const ld_rect window = ld_rect_intersect(ld_rect_intersect(dst, src_on_target), page_on_target);
	*out = draw_clip_rect(p, window);
	return !ld_rect_is_empty(*out);
}

void draw_paint_glyph_coverage(const draw_painter* p, const dd_image_view* page, const ld_rect src, const ld_rect dst,
                               const draw_color c)
{
	if (page == NULL || page->pixels == NULL)
	{
		return;
	}
	LD_CHECK(page->format == DD_PIXEL_GRAY8);

	ld_rect r = {0, 0, 0, 0};
	int32_t dx = 0;
	int32_t dy = 0;
	if (!draw_glyph_window(p, page, src, dst, &r, &dx, &dy))
	{
		return;
	}

	const ptrdiff_t stride = page->stride;
	if (p->canvas.opaque)
	{
		const draw_solid solid = draw_solid_make(c.r, c.g, c.b, c.a);
		if (solid.alpha == 0)
		{
			return;
		}

		const size_t count = (size_t)(r.right - r.left);
		const size_t rows = (size_t)(r.bottom - r.top);
		const uint8_t* const cover = page->pixels + (ptrdiff_t)(r.top - dy) * stride + (r.left - dx);
		p->k->blend_mask_rect(ld_slice_u8_make(draw_pixel(p, r.left, r.top),
		                                       (rows - 1) * (size_t)p->canvas.stride + count * 4),
		                      p->canvas.stride, ld_view_u8_make(cover, (rows - 1) * (size_t)stride + count), stride,
		                      count, rows, &solid);
		return;
	}

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const uint8_t* cover = page->pixels + (ptrdiff_t)(y - dy) * stride + (r.left - dx);
		uint8_t* at = draw_pixel(p, r.left, y);
		for (int32_t x = r.left; x < r.right; ++x, ++cover, at += 4)
		{
			const uint8_t a = *cover;
			if (a != 0)
			{
				draw_blend_over(at, c, (float)a / 255.0f, false);
			}
		}
	}
}

void draw_paint_glyph_colour(const draw_painter* p, const dd_image_view* page, const ld_rect src, const ld_rect dst)
{
	if (page == NULL || page->pixels == NULL)
	{
		return;
	}
	LD_CHECK(page->format == DD_PIXEL_BGRA8);

	ld_rect r = {0, 0, 0, 0};
	int32_t dx = 0;
	int32_t dy = 0;
	if (!draw_glyph_window(p, page, src, dst, &r, &dx, &dy))
	{
		return;
	}

	const ptrdiff_t stride = page->stride;
	const size_t count = (size_t)(r.right - r.left);
	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const uint8_t* row = page->pixels + (ptrdiff_t)(y - dy) * stride + (ptrdiff_t)(r.left - dx) * 4;
		uint8_t* at = draw_pixel(p, r.left, y);

		if (p->canvas.opaque)
		{
			p->k->blend_image(draw_canvas_run(at, count), ld_view_u32_make((const uint32_t*)(const void*)row, count),
			                  DRAW_ALPHA_ONE, true);
			continue;
		}

		for (size_t i = 0; i < count; ++i)
		{
			const uint8_t* sp = row + 4 * i;
			const float pixel_alpha = ((float)sp[3] / 255.0f) * 1.0f;
			draw_blend_over_bgra(at + 4 * i, sp[0], sp[1], sp[2], pixel_alpha, false);
		}
	}
}

// ---- Images ---------------------------------------------------------------------------------------------------------

// A picture as the image primitives read it: BGRA bytes, or for a wide one sixteen bits a channel, red first.
// Read a byte at a time as draw_surface_to_8_bit narrows it, or as a wide sample where a transform grades it.
typedef struct draw_image_src
{
	const uint8_t* pixels;
	ptrdiff_t stride;
	int32_t width;
	int32_t height;
	bool wide;
	bool has_alpha;
} draw_image_src;

// A channel narrowed from sixteen bits to a byte, rounded to the nearest, as draw_surface_to_8_bit rounds it.
static uint8_t draw_narrow(const uint16_t v)
{
	return (uint8_t)(((uint32_t)v * 255u + 32767u) / 65535u);
}

// A wide pixel as BGRA bytes: an opaque fourth byte unless the picture has alpha.
static void draw_narrow_pixel(const uint16_t* in, const bool has_alpha, uint8_t* out)
{
	out[0] = draw_narrow(in[2]);
	out[1] = draw_narrow(in[1]);
	out[2] = draw_narrow(in[0]);
	out[3] = (uint8_t)(has_alpha ? draw_narrow(in[3]) : 0xff);
}

// The BGRA bytes of row y: the picture's own row, or for a wide one a converted copy of it in row.
static const uint8_t* draw_source_row(const draw_image_src* s, const int32_t y, uint8_t* row)
{
	const uint8_t* src = s->pixels + (ptrdiff_t)y * s->stride;
	if (!s->wide)
	{
		return src;
	}

	for (int32_t x = 0; x < s->width; ++x)
	{
		uint16_t in[4];
		memcpy(in, src + (size_t)x * 8, sizeof in);
		draw_narrow_pixel(in, s->has_alpha, row + (size_t)x * 4);
	}
	return row;
}

// The BGRA bytes at (x, y) of a byte picture or, narrowed, of a wide one, clamped to the picture's edges.
static void draw_fetch8(const draw_image_src* s, const int32_t x, const int32_t y, uint8_t* out)
{
	const int32_t cx = draw_clampi(x, 0, s->width - 1);
	const int32_t cy = draw_clampi(y, 0, s->height - 1);
	const uint8_t* at = s->pixels + (ptrdiff_t)cy * s->stride;

	if (!s->wide)
	{
		memcpy(out, at + (size_t)cx * 4, 4);
		return;
	}

	uint16_t in[4];
	memcpy(in, at + (size_t)cx * 8, sizeof in);
	draw_narrow_pixel(in, s->has_alpha, out);
}

// The raw sixteen-bit channels at (x, y), clamped to the picture's edges.
static void draw_fetch16(const draw_image_src* s, const int32_t x, const int32_t y, uint16_t* out)
{
	const int32_t cx = draw_clampi(x, 0, s->width - 1);
	const int32_t cy = draw_clampi(y, 0, s->height - 1);
	memcpy(out, s->pixels + (ptrdiff_t)cy * s->stride + (size_t)cx * 8, 8);
}

// The four cubic weights of a fraction f between two samples.
static void draw_cubic_weights(const double f, double* w)
{
	w[0] = f * (-0.5 + f * (1.0 - 0.5 * f));
	w[1] = 1.0 + f * f * (1.5 * f - 2.5);
	w[2] = f * (0.5 + f * (2.0 - 1.5 * f));
	w[3] = f * f * (-0.5 + 0.5 * f);
}

// The BGRA channels at (x, y) through a sampler, each from 0 to 255.
static void draw_sample8(const draw_image_src* s, const double x, const double y, const draw_sampler sampler,
                         int32_t* out)
{
	uint8_t v[4];

	if (sampler == DRAW_SAMPLER_POINT)
	{
		draw_fetch8(s, (int32_t)floor(x + 0.5), (int32_t)floor(y + 0.5), v);
		for (size_t c = 0; c < 4; ++c)
		{
			out[c] = v[c];
		}
		return;
	}

	const int32_t x0 = (int32_t)floor(x);
	const int32_t y0 = (int32_t)floor(y);
	const double fx = x - (double)x0;
	const double fy = y - (double)y0;

	if (sampler == DRAW_SAMPLER_BILINEAR)
	{
		uint8_t p00[4];
		uint8_t p10[4];
		uint8_t p01[4];
		uint8_t p11[4];
		draw_fetch8(s, x0, y0, p00);
		draw_fetch8(s, x0 + 1, y0, p10);
		draw_fetch8(s, x0, y0 + 1, p01);
		draw_fetch8(s, x0 + 1, y0 + 1, p11);
		const double w00 = (1.0 - fx) * (1.0 - fy);
		const double w10 = fx * (1.0 - fy);
		const double w01 = (1.0 - fx) * fy;
		const double w11 = fx * fy;
		for (size_t c = 0; c < 4; ++c)
		{
			out[c] = (int32_t)((double)p00[c] * w00 + (double)p10[c] * w10 + (double)p01[c] * w01 +
			                   (double)p11[c] * w11);
		}
		return;
	}

	double wx[4];
	double wy[4];
	draw_cubic_weights(fx, wx);
	draw_cubic_weights(fy, wy);
	double channels[4] = {0.0, 0.0, 0.0, 0.0};
	for (int32_t yy = 0; yy < 4; ++yy)
	{
		for (int32_t xx = 0; xx < 4; ++xx)
		{
			draw_fetch8(s, x0 + xx - 1, y0 + yy - 1, v);
			const double weight = wx[xx] * wy[yy];
			for (size_t c = 0; c < 4; ++c)
			{
				channels[c] += (double)v[c] * weight;
			}
		}
	}
	for (size_t c = 0; c < 4; ++c)
	{
		out[c] = (int32_t)draw_clampd(channels[c], 0.0, 255.0);
	}
}

// The channels of a wide picture at (x, y) through a sampler, each from 0 to 1.
static void draw_sample16(const draw_image_src* s, const double x, const double y, const draw_sampler sampler,
                          float* out)
{
	double channels[4] = {0.0, 0.0, 0.0, 0.0};
	uint16_t v[4];

	if (sampler == DRAW_SAMPLER_POINT)
	{
		draw_fetch16(s, (int32_t)floor(x + 0.5), (int32_t)floor(y + 0.5), v);
		for (size_t c = 0; c < 4; ++c)
		{
			channels[c] = v[c];
		}
	}
	else
	{
		const int32_t x0 = (int32_t)floor(x);
		const int32_t y0 = (int32_t)floor(y);
		const double fx = x - (double)x0;
		const double fy = y - (double)y0;

		if (sampler == DRAW_SAMPLER_BILINEAR)
		{
			const int32_t tx[4] = {x0, x0 + 1, x0, x0 + 1};
			const int32_t ty[4] = {y0, y0, y0 + 1, y0 + 1};
			const double weights[4] = {(1.0 - fx) * (1.0 - fy), fx * (1.0 - fy), (1.0 - fx) * fy, fx * fy};
			for (size_t t = 0; t < 4; ++t)
			{
				draw_fetch16(s, tx[t], ty[t], v);
				for (size_t c = 0; c < 4; ++c)
				{
					channels[c] += (double)v[c] * weights[t];
				}
			}
		}
		else
		{
			double wx[4];
			double wy[4];
			draw_cubic_weights(fx, wx);
			draw_cubic_weights(fy, wy);
			for (int32_t yy = 0; yy < 4; ++yy)
			{
				for (int32_t xx = 0; xx < 4; ++xx)
				{
					draw_fetch16(s, x0 + xx - 1, y0 + yy - 1, v);
					const double weight = wx[xx] * wy[yy];
					for (size_t c = 0; c < 4; ++c)
					{
						channels[c] += (double)v[c] * weight;
					}
				}
			}
		}
	}

	for (size_t c = 0; c < 4; ++c)
	{
		out[c] = (float)draw_clampd(channels[c] / 65535.0, 0.0, 1.0);
	}
}

// Taps for a source coordinate s along a line of limit entries, step bytes apart, with their weights:
// the nearest for a point, the two neighbours for bilinear, the four cubic ones for bicubic.
// Offsets are clamped to the line.
static void draw_build_taps(const double s, const int32_t limit, const int32_t step, const int32_t taps,
                            int32_t* offsets, float* weights)
{
	if (taps == 1)
	{
		offsets[0] = draw_clampi((int32_t)floor(s + 0.5), 0, limit - 1) * step;
		weights[0] = 1.0f;
		return;
	}

	const int32_t p0 = (int32_t)floor(s);
	const double f = s - (double)p0;

	if (taps == 2)
	{
		weights[0] = (float)(1.0 - f);
		weights[1] = (float)f;
		offsets[0] = draw_clampi(p0, 0, limit - 1) * step;
		offsets[1] = draw_clampi(p0 + 1, 0, limit - 1) * step;
		return;
	}

	double w[4];
	draw_cubic_weights(f, w);
	for (int32_t t = 0; t < 4; ++t)
	{
		weights[t] = (float)w[t];
		offsets[t] = draw_clampi(p0 + t - 1, 0, limit - 1) * step;
	}
}

// The picture's rows at the source's own precision, from a draw view.
// Planar pictures, and those no draw reads, are invalid; an empty view draws nothing.
static dd_status draw_image_source(const dd_image_view* v, draw_image_src* s)
{
	s->pixels = NULL;
	s->stride = 0;
	s->width = 0;
	s->height = 0;
	s->wide = false;
	s->has_alpha = false;
	if (v == NULL || v->pixels == NULL || v->width <= 0 || v->height <= 0)
	{
		return DD_OK;
	}
	if (!draw_pixel_is_packed(v->format) && !draw_pixel_is_wide(v->format))
	{
		return DD_INVALID_ARGUMENT;
	}

	LD_CHECK(v->stride >= 0 && (size_t)v->stride >= (size_t)v->width * draw_pixel_size(v->format));
	s->pixels = v->pixels;
	s->stride = v->stride;
	s->width = v->width;
	s->height = v->height;
	s->wide = draw_pixel_is_wide(v->format);
	s->has_alpha = draw_pixel_has_alpha(v->format);
	return DD_OK;
}

// A source rect that is empty stands for the whole picture.
static ld_rect draw_image_crop(const draw_image_src* s, const ld_rect src)
{
	if (!ld_rect_is_empty(src))
	{
		return src;
	}
	const ld_rect whole = {0, 0, s->width, s->height};
	return whole;
}

// The source rows as they are, from the crop's first pixel that lands at r.
static void draw_image_copy(const draw_painter* p, const draw_image_src* s, uint8_t* conv, const ld_rect src,
                            const ld_rect dst, const ld_rect r, const float alpha)
{
	const size_t width = (size_t)(r.right - r.left);
	const bool opaque_write = p->canvas.opaque && !s->has_alpha && alpha >= 0.999f;
	const uint32_t a = draw_to_alpha(alpha);

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const uint8_t* row = draw_source_row(s, y - dst.top + src.top, conv);
		const uint8_t* from = row + (ptrdiff_t)(r.left - dst.left + src.left) * 4;
		uint8_t* at = draw_pixel(p, r.left, y);

		if (opaque_write)
		{
			memcpy(at, from, width * 4);
		}
		else if (p->canvas.opaque)
		{
			if (a > 0)
			{
				p->k->blend_image(draw_canvas_run(at, width),
				                  ld_view_u32_make((const uint32_t*)(const void*)from, width), a, s->has_alpha);
			}
		}
		else
		{
			for (size_t i = 0; i < width; ++i)
			{
				const uint8_t* sp = from + 4 * i;
				const float pixel_alpha = (s->has_alpha ? (float)sp[3] / 255.0f : 1.0f) * alpha;
				draw_blend_over_bgra(at + 4 * i, sp[0], sp[1], sp[2], pixel_alpha, false);
			}
		}
	}
}

// A picture resampled: each source row filtered across, then the rows filtered down,
// by the taps of point, bilinear or bicubic. A filtered row is kept while the rows below still read it.
static dd_status draw_image_resample(const draw_painter* p, const draw_image_src* s, uint8_t* conv, const ld_rect src,
                                     const ld_rect dst, const ld_rect r, const float alpha, const draw_sampler sampler)
{
	const int32_t taps = sampler == DRAW_SAMPLER_POINT ? 1 : (sampler == DRAW_SAMPLER_BILINEAR ? 2 : 4);
	const int32_t width = r.right - r.left;
	const size_t count = (size_t)width * (size_t)taps;

	uint32_t* pixels = draw_arena_array_uninit(p->scratch, (size_t)width, sizeof(uint32_t), _Alignof(uint32_t));
	uint16_t* alphas = draw_arena_array_uninit(p->scratch, (size_t)width, sizeof(uint16_t), _Alignof(uint16_t));
	float* filtered = draw_arena_array_uninit(p->scratch, (size_t)taps * (size_t)width * 4, sizeof(float),
	                                          _Alignof(float));
	if (pixels == NULL || alphas == NULL || filtered == NULL)
	{
		return DD_NO_MEMORY;
	}

	// The columns' taps: the same for every band of this image, so a painter with its image's table keeps them. The
	// table was reserved in the task's arena for the frame, and a painter without one works the taps out in scratch.
	const double scale_x = (double)(src.right - src.left) / (double)(dst.right - dst.left);
	const double scale_y = (double)(src.bottom - src.top) / (double)(dst.bottom - dst.top);
	const int32_t key[8] = {r.left,   width, dst.left, dst.right - dst.left, src.left, src.right - src.left,
	                        s->width, taps};
	draw_taps* slot = p->table;
	int32_t* col_offsets;
	float* col_weights;
	if (slot != NULL && slot->cap >= count)
	{
		col_offsets = slot->offsets;
		col_weights = slot->weights;
	}
	else
	{
		slot = NULL;
		col_offsets = draw_arena_array_uninit(p->scratch, count, sizeof(int32_t), _Alignof(int32_t));
		col_weights = draw_arena_array_uninit(p->scratch, count, sizeof(float), _Alignof(float));
		if (col_offsets == NULL || col_weights == NULL)
		{
			return DD_NO_MEMORY;
		}
	}
	if (slot == NULL || !slot->valid || memcmp(slot->key, key, sizeof key) != 0)
	{
		for (int32_t i = 0; i < width; ++i)
		{
			const double sx = ((double)(r.left + i - dst.left) + 0.5) * scale_x + (double)src.left - 0.5;
			draw_build_taps(sx, s->width, 4, taps, col_offsets + (size_t)i * (size_t)taps,
			                col_weights + (size_t)i * (size_t)taps);
		}
		if (slot != NULL)
		{
			memcpy(slot->key, key, sizeof key);
			slot->valid = true;
		}
	}

	const bool opaque_write = p->canvas.opaque && !s->has_alpha && alpha >= 0.999f;
	const uint32_t a = draw_to_alpha(alpha);
	const float scale = s->has_alpha ? alpha * (float)DRAW_ALPHA_ONE / 255.0f : alpha * (float)DRAW_ALPHA_ONE;

	if (taps == 1)
	{
		// An enlarged picture's successive rows often sample one source row: such a row is the row above it, copied.
		int32_t previous = -1;
		for (int32_t y = r.top; y < r.bottom; ++y)
		{
			const double sy = ((double)(y - dst.top) + 0.5) * scale_y + (double)src.top - 0.5;
			int32_t row_index = 0;
			float row_weight = 1.0f;
			draw_build_taps(sy, s->height, 1, 1, &row_index, &row_weight);
			uint8_t* at = draw_pixel(p, r.left, y);

			if (opaque_write)
			{
				if (row_index == previous)
				{
					memcpy(at, draw_pixel(p, r.left, y - 1), (size_t)width * 4);
				}
				else
				{
					const uint8_t* row = draw_source_row(s, row_index, conv);
					for (int32_t i = 0; i < width; ++i)
					{
						uint32_t v;
						memcpy(&v, row + col_offsets[i], sizeof v);
						v |= 0xff000000u;
						memcpy(at + 4 * (size_t)i, &v, sizeof v);
					}
				}
				previous = row_index;
				continue;
			}

			const uint8_t* row = draw_source_row(s, row_index, conv);
			for (int32_t i = 0; i < width; ++i)
			{
				memcpy(&pixels[i], row + col_offsets[i], sizeof pixels[i]);
			}

			if (p->canvas.opaque)
			{
				if (a > 0)
				{
					p->k->blend_image(draw_canvas_run(at, (size_t)width), ld_view_u32_make(pixels, (size_t)width), a,
					                  s->has_alpha);
				}
				continue;
			}

			for (int32_t i = 0; i < width; ++i)
			{
				const uint32_t v = pixels[i];
				const float pixel_alpha = (s->has_alpha ? (float)(v >> 24) / 255.0f : 1.0f) * alpha;
				draw_blend_over_bgra(at + 4 * (size_t)i, (int32_t)(v & 0xff), (int32_t)(v >> 8 & 0xff),
				                     (int32_t)(v >> 16 & 0xff), pixel_alpha, false);
			}
		}
		return DD_OK;
	}

	// Up to four filtered rows, each keyed by its source row, kept while the rows below read them.
	int32_t keys[4] = {-1, -1, -1, -1};
	uint64_t stamps[4] = {0, 0, 0, 0};
	uint64_t clock = 0;
	const float* rows[4] = {NULL, NULL, NULL, NULL};

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		const double sy = ((double)(y - dst.top) + 0.5) * scale_y + (double)src.top - 0.5;
		int32_t row_index[4] = {0, 0, 0, 0};
		float row_weight[4] = {0.0f, 0.0f, 0.0f, 0.0f};
		draw_build_taps(sy, s->height, 1, taps, row_index, row_weight);

		int32_t slots[4] = {-1, -1, -1, -1};
		for (int32_t j = 0; j < taps; ++j)
		{
			for (int32_t k = 0; k < taps; ++k)
			{
				if (keys[k] == row_index[j])
				{
					slots[j] = k;
				}
			}
		}

		for (int32_t j = 0; j < taps; ++j)
		{
			if (slots[j] >= 0)
			{
				continue;
			}

			// A row a tap above already holds is shared with it.
			for (int32_t k = 0; k < j; ++k)
			{
				if (row_index[k] == row_index[j])
				{
					slots[j] = slots[k];
				}
			}
			if (slots[j] >= 0)
			{
				continue;
			}

			// The least recently used slot that no tap of this row needs.
			int32_t victim = -1;
			for (int32_t sl = 0; sl < taps; ++sl)
			{
				bool needed = false;
				for (int32_t t = 0; t < taps; ++t)
				{
					if (slots[t] == sl)
					{
						needed = true;
					}
				}
				if (!needed && (victim < 0 || stamps[sl] < stamps[victim]))
				{
					victim = sl;
				}
			}

			float* out = filtered + (size_t)victim * (size_t)width * 4;
			p->k->filter_row(ld_slice_f32_make(out, (size_t)width * 4),
			                 ld_view_u8_make(draw_source_row(s, row_index[j], conv), (size_t)s->width * 4),
			                 ld_view_i32_make(col_offsets, count), ld_view_f32_make(col_weights, count), taps);
			keys[victim] = row_index[j];
			slots[j] = victim;
		}

		++clock;
		for (int32_t j = 0; j < taps; ++j)
		{
			stamps[slots[j]] = clock;
			rows[j] = filtered + (size_t)slots[j] * (size_t)width * 4;
		}

		uint8_t* at = draw_pixel(p, r.left, y);
		const draw_kernel_rows filter_rows = {rows, (size_t)taps};
		const dd_view_f32 filter_weights = ld_view_f32_make(row_weight, (size_t)taps);

		if (opaque_write)
		{
			p->k->filter_column(draw_canvas_run(at, (size_t)width), ld_slice_u16_make(NULL, 0), filter_rows,
			                    filter_weights, 0.0f, false);
			continue;
		}

		p->k->filter_column(ld_slice_u32_make(pixels, (size_t)width), ld_slice_u16_make(alphas, (size_t)width),
		                    filter_rows, filter_weights, scale, s->has_alpha);

		if (p->canvas.opaque)
		{
			p->k->blend_pixels(draw_canvas_run(at, (size_t)width), ld_view_u32_make(pixels, (size_t)width),
			                   ld_view_u16_make(alphas, (size_t)width));
			continue;
		}

		for (int32_t i = 0; i < width; ++i)
		{
			const uint32_t v = pixels[i];
			draw_blend_over_bgra(at + 4 * (size_t)i, (int32_t)(v & 0xff), (int32_t)(v >> 8 & 0xff),
			                     (int32_t)(v >> 16 & 0xff), (float)alphas[i] / (float)DRAW_ALPHA_ONE, false);
		}
	}

	return DD_OK;
}

// A picture into a rect: a crop the size of its destination and inside the picture copies rows;
// anything else is resampled. Scratch holds the working rows and is restored before the call returns.
static dd_status draw_image_blit(const draw_painter* p, const draw_image_src* s, const ld_rect src, const ld_rect dst,
                                 const float alpha, const draw_sampler sampler)
{
	const ld_rect r = draw_clip_rect(p, dst);
	if (ld_rect_is_empty(r))
	{
		return DD_OK;
	}

	const dd_arena_mark mark = dd_arena_save(p->scratch);
	dd_status st = DD_OK;
	uint8_t* conv = NULL;
	if (s->wide)
	{
		conv = draw_arena_array_uninit(p->scratch, (size_t)s->width * 4, 1, _Alignof(uint32_t));
		if (conv == NULL)
		{
			st = DD_NO_MEMORY;
		}
	}

	if (st == DD_OK)
	{
		const bool same_size = src.right - src.left == dst.right - dst.left &&
		                       src.bottom - src.top == dst.bottom - dst.top;
		const bool inside = src.left >= 0 && src.top >= 0 && src.right <= s->width && src.bottom <= s->height;
		if (same_size && inside)
		{
			draw_image_copy(p, s, conv, src, dst, r, alpha);
		}
		else
		{
			st = draw_image_resample(p, s, conv, src, dst, r, alpha, sampler);
		}
	}

	dd_arena_restore(p->scratch, mark);
	return st;
}

dd_status draw_paint_image(const draw_painter* p, const dd_image_view* src, const ld_rect src_rect, const ld_rect dst,
                           int32_t radius, const float alpha, const draw_sampler sampler)
{
	// A texture's radius is kept by the list and not applied.
	(void)radius;

	draw_image_src s;
	const dd_status st = draw_image_source(src, &s);
	if (st != DD_OK || s.pixels == NULL || ld_rect_is_empty(dst))
	{
		return st;
	}

	return draw_image_blit(p, &s, draw_image_crop(&s, src_rect), dst, alpha, sampler);
}

// Whether a quad is an upright rectangle, which draw_texture draws as a rectangle: the rect it covers, rounded.
static bool draw_quad_upright(const draw_quad* q, ld_rect* out)
{
	const double eps = 0.01;
	const draw_polygon_point p0 = draw_canvas_point(q->a);
	const draw_polygon_point p1 = draw_canvas_point(q->b);
	const draw_polygon_point p2 = draw_canvas_point(q->c);
	const draw_polygon_point p3 = draw_canvas_point(q->d);

	if (fabs(p0.y - p1.y) < eps && fabs(p2.y - p3.y) < eps && fabs(p0.x - p3.x) < eps && fabs(p1.x - p2.x) < eps &&
	    p1.x - p0.x > eps && p3.y - p0.y > eps)
	{
		out->left = (int32_t)round(p0.x);
		out->top = (int32_t)round(p0.y);
		out->right = (int32_t)round(p1.x);
		out->bottom = (int32_t)round(p2.y);
		return true;
	}
	return false;
}

// A picture on a quad. A wide source is sampled at its own precision where a transform grades it;
// otherwise it is read as its byte copy, as it draws without a transform.
static void draw_blit_quad(const draw_painter* p, const draw_image_src* s, const ld_rect src, const draw_quad* q,
                           const float alpha, const draw_sampler sampler, const draw_transform* transform)
{
	const draw_polygon_point o = draw_canvas_point(q->a);
	const draw_polygon_point b = draw_canvas_point(q->b);
	const draw_polygon_point c = draw_canvas_point(q->c);
	const draw_polygon_point d = draw_canvas_point(q->d);

	const double left = draw_mind(draw_mind(o.x, b.x), draw_mind(c.x, d.x));
	const double top = draw_mind(draw_mind(o.y, b.y), draw_mind(c.y, d.y));
	const double right = draw_maxd(draw_maxd(o.x, b.x), draw_maxd(c.x, d.x));
	const double bottom = draw_maxd(draw_maxd(o.y, b.y), draw_maxd(c.y, d.y));
	const ld_rect bounds = {(int32_t)round(left), (int32_t)round(top), (int32_t)round(right), (int32_t)round(bottom)};
	const ld_rect r = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(r))
	{
		return;
	}

	const draw_polygon_point ex = {b.x - o.x, b.y - o.y};
	const draw_polygon_point ey = {d.x - o.x, d.y - o.y};
	const double det = ex.x * ey.y - ex.y * ey.x;
	if (fabs(det) < 1e-9)
	{
		return;
	}
	const double inv_det = 1.0 / det;

	const double src_fw = (double)(src.right - src.left);
	const double src_fh = (double)(src.bottom - src.top);
	const bool wide = s->wide && transform != NULL;
	const bool opaque_write = p->canvas.opaque && !s->has_alpha && alpha >= 0.999f;
	const bool grade = transform != NULL && transform->has_color_changes;

	for (int32_t y = r.top; y < r.bottom; ++y)
	{
		uint8_t* at = draw_pixel(p, r.left, y);

		for (int32_t x = r.left; x < r.right; ++x, at += 4)
		{
			const double dx = ((double)x + 0.5) - o.x;
			const double dy = ((double)y + 0.5) - o.y;

			double u = (dx * ey.y - dy * ey.x) * inv_det;
			double v = (ex.x * dy - ex.y * dx) * inv_det;

			if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0)
			{
				continue;
			}

			if (transform != NULL && transform->has_perspective)
			{
				const double normalized_x = u - 0.5;
				const double normalized_y = v - 0.5;
				const double denominator = 1.0 + (double)transform->perspective_horizontal * normalized_x +
				                           (double)transform->perspective_vertical * normalized_y;
				if (denominator <= 0.0)
				{
					continue;
				}
				u = 0.5 + normalized_x / denominator;
				v = 0.5 + normalized_y / denominator;
				if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0)
				{
					continue;
				}
			}

			const double sx = (double)src.left + u * src_fw - 0.5;
			const double sy = (double)src.top + v * src_fh - 0.5;

			int32_t sb = 0;
			int32_t sg = 0;
			int32_t sr = 0;
			int32_t sample_a = 0;

			if (wide)
			{
				// Graded from the sixteen-bit sample, and rounded to a byte once, at the end.
				float sampled[4];
				draw_sample16(s, sx, sy, sampler, sampled);
				float red = sampled[0];
				float green = sampled[1];
				float blue = sampled[2];
				if (grade)
				{
					draw_grade_pixel(&red, &green, &blue, transform);
				}
				sr = (int32_t)roundf(draw_clampf(red, 0.0f, 1.0f) * 255.0f);
				sg = (int32_t)roundf(draw_clampf(green, 0.0f, 1.0f) * 255.0f);
				sb = (int32_t)roundf(draw_clampf(blue, 0.0f, 1.0f) * 255.0f);
				sample_a = (int32_t)roundf(draw_clampf(sampled[3], 0.0f, 1.0f) * 255.0f);
			}
			else
			{
				int32_t sampled[4];
				draw_sample8(s, sx, sy, sampler, sampled);
				sb = sampled[0];
				sg = sampled[1];
				sr = sampled[2];
				sample_a = sampled[3];

				if (grade)
				{
					float red = (float)sr / 255.0f;
					float green = (float)sg / 255.0f;
					float blue = (float)sb / 255.0f;
					draw_grade_pixel(&red, &green, &blue, transform);
					sr = (int32_t)roundf(draw_clampf(red, 0.0f, 1.0f) * 255.0f);
					sg = (int32_t)roundf(draw_clampf(green, 0.0f, 1.0f) * 255.0f);
					sb = (int32_t)roundf(draw_clampf(blue, 0.0f, 1.0f) * 255.0f);
				}
			}

			if (opaque_write)
			{
				at[0] = (uint8_t)sb;
				at[1] = (uint8_t)sg;
				at[2] = (uint8_t)sr;
				at[3] = 255;
			}
			else
			{
				const float pixel_alpha = (s->has_alpha ? (float)sample_a / 255.0f : 1.0f) * alpha;
				draw_blend_over_bgra(at, sb, sg, sr, pixel_alpha, p->canvas.opaque);
			}
		}
	}
}

dd_status draw_paint_image_quad(const draw_painter* p, const dd_image_view* src, const ld_rect src_rect,
                                const draw_quad* quad, const float alpha, const draw_sampler sampler,
                                const draw_transform* transform)
{
	draw_image_src s;
	const dd_status st = draw_image_source(src, &s);
	if (st != DD_OK || s.pixels == NULL)
	{
		return st;
	}
	if (quad == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	const ld_rect crop = draw_image_crop(&s, src_rect);
	if (transform == NULL)
	{
		// draw_texture draws an upright quad as the rectangle it covers, through the copy path.
		ld_rect rect = {0, 0, 0, 0};
		if (draw_quad_upright(quad, &rect))
		{
			return draw_paint_image(p, src, crop, rect, 0, alpha, sampler);
		}
	}

	draw_blit_quad(p, &s, crop, quad, alpha, sampler, transform);
	return DD_OK;
}

// ---- The polygon ----------------------------------------------------------------------------------------

// Draws a polygon: its fill, then its border's pieces in the border's colour, as software_polygon draws them.
// Everything it needs is allocated first, so a polygon the scratch refuses draws nothing.
static dd_status draw_polygon_draw(const draw_painter* p, const draw_pointf_view outline,
                                   const draw_polygon_style* style)
{
	const size_t n = outline.len;
	if (n < 3)
	{
		return DD_OK;
	}

	draw_polygon_point* points = draw_arena_array(p->scratch, n, sizeof(draw_polygon_point),
	                                              _Alignof(draw_polygon_point));
	draw_polygon_point* cleaned = draw_arena_array(p->scratch, n, sizeof(draw_polygon_point),
	                                               _Alignof(draw_polygon_point));
	if (points == NULL || cleaned == NULL)
	{
		return DD_NO_MEMORY;
	}

	for (size_t i = 0; i < n; ++i)
	{
		points[i] = draw_canvas_point(outline.p[i]);
	}
	size_t m = 0;
	if (!draw_polygon_clean(points, n, cleaned, &m))
	{
		return DD_OK;
	}

	const bool fill = draw_polygon_paint_visible(&style->fill);
	const bool border = style->border.a > 0.0f && style->border_width > 0.0f;
	if (!fill && !border)
	{
		return DD_OK;
	}

	const ld_rect bounds = draw_polygon_bounds(cleaned, m, style);
	if (!ld_rect_intersects(p->clip, bounds))
	{
		return DD_OK;
	}

	draw_polygon_corner* corners = NULL;
	draw_polygon_point* pieces = NULL;
	size_t piece_count = 0;
	if (border)
	{
		corners = draw_arena_array(p->scratch, m, sizeof(draw_polygon_corner), _Alignof(draw_polygon_corner));
		pieces = draw_arena_array(p->scratch, 8 * m, sizeof(draw_polygon_point), _Alignof(draw_polygon_point));
		if (corners == NULL || pieces == NULL)
		{
			return DD_NO_MEMORY;
		}
		draw_polygon_corners(cleaned, m, corners);
		const dd_status st = draw_polygon_border_pieces(p->scratch, corners, m, (double)style->border_width, pieces,
		                                                &piece_count);
		if (st != DD_OK)
		{
			return st;
		}
	}

	draw_polygon_scan scan;
	const dd_status scan_status = draw_polygon_scan_alloc(p->scratch, 8 * m + 1, p->canvas.width, &scan);
	if (scan_status != DD_OK)
	{
		return scan_status;
	}

	size_t* ends = draw_arena_array(p->scratch, piece_count / 4 + 1, sizeof(size_t), _Alignof(size_t));
	if (ends == NULL)
	{
		return DD_NO_MEMORY;
	}
	for (size_t i = 0; i < piece_count / 4; ++i)
	{
		ends[i] = 4 * (i + 1);
	}

	const bool smooth = !style->crisp;
	if (fill)
	{
		const size_t fill_end = m;
		draw_polygon_fill(p, &scan, cleaned, m, &fill_end, 1, &style->fill, smooth);
	}
	if (border && piece_count != 0)
	{
		const draw_paint border_paint = draw_paint_solid(style->border);
		draw_polygon_fill(p, &scan, pieces, piece_count, ends, piece_count / 4, &border_paint, smooth);
	}
	return DD_OK;
}

dd_status draw_paint_polygon(const draw_painter* p, const draw_pointf_view outline, const draw_polygon_style* style)
{
	if (style == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}

	const dd_arena_mark mark = dd_arena_save(p->scratch);
	const dd_status st = draw_polygon_draw(p, outline, style);
	dd_arena_restore(p->scratch, mark);
	return st;
}

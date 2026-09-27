// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the canvas primitives: what one draw list command paints into a canvas, each with the colour, coverage and
// source mapping it takes from its own geometry alone. A painter's clip is a write mask: a primitive writes only inside
// it, so a clipped painter draws exactly what the whole canvas does inside the clip. Internal to draw; tests/draw holds
// the primitives to what they drew before they moved to C, and to hand-worked pixels.

#ifndef LIBDESKTOP_DRAW_CANVAS_INTERNAL_H
#define LIBDESKTOP_DRAW_CANVAS_INTERNAL_H

#include "libdesktop/base.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/grade.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/paint.h"
#include "libdesktop/draw/surface.h"
#include "kernels.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The pixels a painter writes: rows of BGRA, four bytes a pixel, the caller's. opaque treats them as fully opaque - a
// BGRX8 target, presented by copy - and writes 255 into the fourth byte, except where an opaque picture is copied
// unscaled with the fourth byte it has; otherwise alpha is straight and blended.
typedef struct draw_canvas
{
	uint8_t* pixels;
	ptrdiff_t stride;
	int32_t width;
	int32_t height;
	bool opaque;
} draw_canvas;

// The canvas over a BGRA8 or BGRX8 picture, opaque for BGRX8.
static inline draw_canvas draw_canvas_of(dd_image_slice target)
{
	draw_canvas c;
	c.pixels = target.pixels;
	c.stride = target.stride;
	c.width = target.width;
	c.height = target.height;
	c.opaque = target.format == DD_PIXEL_BGRX8;
	return c;
}

// A run of count pixels of the canvas at at, as the kernels take it.
static inline dd_slice_u32 draw_canvas_run(uint8_t* at, size_t count)
{
	return ld_slice_u32_make((uint32_t*)(void*)at, count);
}

// The column taps of an image draw, kept for the bands of one image that a task replays: every band resamples the same
// columns, so the table is worked out once and reused while its key holds. What the table depends on is the key.
typedef struct draw_taps
{
	int32_t key[8];
	int32_t* offsets;
	float* weights;
	size_t cap; // the entries offsets and weights hold: columns times taps
	bool valid;
} draw_taps;

// What a primitive paints with: the canvas, the write mask, the kernels, and the scratch its geometry and filter rows
// take. A primitive restores the scratch it takes, so the caller's mark is kept. table, when set, is the image's column
// table, which lasts the frame; with none, an image draw works its taps out each time.
typedef struct draw_painter
{
	draw_canvas canvas;
	// The canvas's top left, in the coordinates the primitives draw in: zero for a frame's target, and a layer's
	// content origin for the group that layer draws into.
	ld_point origin;
	ld_rect clip;
	const draw_kernels* k;
	dd_arena* scratch;
	draw_taps* table;
} draw_painter;

// Each primitive writes only the pixels inside p's clip and the canvas, and the bounds it names.

// The canvas's own rect, the clip intersected with it, and a pixel's address: what every primitive writes through.
static inline ld_rect draw_clip_rect(const draw_painter* p, const ld_rect r)
{
	const ld_rect canvas = {p->origin.x, p->origin.y, p->origin.x + p->canvas.width, p->origin.y + p->canvas.height};
	return ld_rect_intersect(ld_rect_intersect(r, p->clip), canvas);
}

static inline uint8_t* draw_pixel(const draw_painter* p, const int32_t x, const int32_t y)
{
	return p->canvas.pixels + (ptrdiff_t)(y - p->origin.y) * p->canvas.stride + (ptrdiff_t)(x - p->origin.x) * 4;
}

// An array of count elements of size bytes from a, zeroed and aligned. An empty request takes the room of one element,
// so the pointer is never null for want of size. Null, with the arena failed, when the arena refuses it.
static inline void* draw_arena_array(dd_arena* a, const size_t count, const size_t size, const size_t align)
{
	return dd_arena_array(a, count != 0 ? count : 1, size, align);
}

// The same array, not zeroed: for a buffer whose every element is written before it is read. Null when the arena
// refuses it, or when its size overflows.
static inline void* draw_arena_array_uninit(dd_arena* a, const size_t count, const size_t size, const size_t align)
{
	size_t bytes;
	if (!dd_mul_size(count != 0 ? count : 1, size, &bytes))
	{
		return NULL;
	}
	return dd_arena_alloc_uninit(a, bytes, align);
}

// A colour blended over one pixel, straight alpha over straight alpha. opaque treats the destination as
// fully opaque, as a canvas presented by copy is; otherwise its alpha takes part.
void draw_blend_over(uint8_t* p, draw_color c, float coverage, bool opaque);

// Blends colour over the rect.
void draw_paint_fill_rect(const draw_painter* p, ld_rect r, draw_color c);
// Writes colour over the rect unconditionally, ignoring the destination's alpha: a render target's clear.
void draw_paint_clear(const draw_painter* p, ld_rect r, draw_color c);
void draw_paint_fill_rounded_rect(const draw_painter* p, ld_rect r, int32_t radius, draw_color c);
// The ring between the rect, with corners of the radius, and the rect moved in by width, with corners of the radius
// less width: each pixel covered by the outer shape less the inner, each shape's edge as the rounded fill's.
void draw_paint_stroke_rounded_rect(const draw_painter* p, ld_rect r, int32_t radius, float width, draw_color c);
// A bar: the centre colour at the rect's middle, the corner colour at its corners.
void draw_paint_fill_rect_gradient(const draw_painter* p, ld_rect r, draw_color centre, draw_color corner);
// The ring between inside and outside, inner colour at the inside edge and outer at the outside edge, mitred.
void draw_paint_fill_border(const draw_painter* p, ld_rect inside, ld_rect outside, draw_color inner, draw_color outer);
// A soft black shadow in the width just inside the rect, of the alpha, falling away past the rect enclosed.
void draw_paint_fill_shadow(const draw_painter* p, ld_rect r, int32_t width, float alpha);
void draw_paint_fill_ellipse(const draw_painter* p, ld_rect r, draw_color c);
void draw_paint_stroke_ellipse(const draw_painter* p, ld_rect r, float width, draw_color c);
void draw_paint_fill_triangle(const draw_painter* p, ld_pointf a, ld_pointf b, ld_pointf c, draw_color colour);
void draw_paint_line(const draw_painter* p, ld_pointf a, ld_pointf b, float width, draw_color c);
// A polyline's points, each stroked to the width; the scratch holds its segments. DD_NO_MEMORY when the scratch refuses
// them: nothing is drawn.
dd_status draw_paint_polyline(const draw_painter* p, draw_pointf_view points, float width, draw_color c);
// A polygon's fill and border, as its style says. DD_NO_MEMORY when scratch refuses it: nothing is drawn.
dd_status draw_paint_polygon(const draw_painter* p, draw_pointf_view outline, const draw_polygon_style* style);

// A glyph's coverage, from a GRAY8 page, blended in colour over the destination rect, cropped to the source rect.
void draw_paint_glyph_coverage(const draw_painter* p, const dd_image_view* page, ld_rect src, ld_rect dst,
                               draw_color c);
// A colour glyph, from a BGRA8 page, blended over the destination rect with its own alpha.
void draw_paint_glyph_colour(const draw_painter* p, const dd_image_view* page, ld_rect src, ld_rect dst);

// A texture drawn into dst, cropped to src (empty for the whole picture), with alpha.
// radius is accepted and not applied: a backend draws a texture square, as the list's IMAGE says.
// DD_INVALID_ARGUMENT for a planar source the kernels cannot read: nothing is drawn.
dd_status draw_paint_image(const draw_painter* p, const dd_image_view* src, ld_rect src_rect, ld_rect dst,
                           int32_t radius, float alpha, draw_sampler sampler);
// A texture on a quad, cropped to src and through an optional grade transform.
dd_status draw_paint_image_quad(const draw_painter* p, const dd_image_view* src, ld_rect src_rect,
                                const draw_quad* quad, float alpha, draw_sampler sampler,
                                const draw_transform* transform);

// ---- Polygon geometry and fill: polygon.c --------------------------------------------------------------------------
// render's polygon.cpp, in doubles as it computes. Each function writes into arrays the caller gives, and notes
// how many entries it takes; those that take scratch say so, and restoring the arena drops what they took.

typedef struct draw_polygon_point
{
	double x;
	double y;
} draw_polygon_point;

// A corner of a clean outline: its point, its left normals in and out, and its mitre: the move per unit offset
// that keeps both edges' offsets meeting, held to the limit. bevel_side: the side a too-sharp corner bevels on:
// +1 or -1, 0 for neither, 2 for both.
typedef struct draw_polygon_corner
{
	draw_polygon_point point;
	draw_polygon_point normal_in;
	draw_polygon_point normal_out;
	draw_polygon_point miter;
	int32_t bevel_side;
} draw_polygon_corner;

// An outline moved to one side of its travel: corner i's points are points[first[i]] up to points[first[i + 1]], one or
// two where a bevel is wanted. points takes 2 * corners; first takes corners + 1, its last entry being the point count.
typedef struct draw_polygon_outline
{
	draw_polygon_point* points;
	size_t* first;
	size_t corners;
} draw_polygon_outline;

// A band's quadrilateral: the four points a, b, c, d that band emits.
typedef struct draw_polygon_quad
{
	draw_polygon_point point[4];
} draw_polygon_quad;

typedef struct draw_polygon_vertex
{
	draw_polygon_point position;
	float coverage;
} draw_polygon_vertex;

// A mesh: vertices, and the indices that cut them into triangles. The caller gives room for 33 times the outline's
// points in vertices and 51 in indices. A mesh needing more sets overflow, and the build reports too small.
typedef struct draw_polygon_mesh
{
	draw_polygon_vertex* vertices;
	size_t vertex_cap;
	size_t vertex_count;
	uint32_t* indices;
	size_t index_cap;
	size_t index_count;
	size_t border_vertex;
	size_t border_index;
	bool overflow;
} draw_polygon_mesh;

// One edge of a contour: from its upper end (x0, y0) down to y1, its x changing by dxdy a row, and its direction.
typedef struct draw_polygon_edge
{
	double x0;
	double y0;
	double y1;
	double dxdy;
	int32_t direction;
} draw_polygon_edge;

// Where one row's sample line crosses an edge, and how far the crossing moves by the next line.
typedef struct draw_polygon_crossing
{
	double x;
	double step;
	size_t edge;
	int32_t direction;
} draw_polygon_crossing;

// The working storage of a fill, sized by draw_polygon_scan_alloc: room for edge_cap edges, and for the coverage, the
// whole-pixel counts and the alphas of one row, each as wide as the canvas.
typedef struct draw_polygon_scan
{
	draw_polygon_edge* edges;
	size_t edge_cap;
	size_t* active;
	draw_polygon_crossing* crossings;
	float* coverage;
	int32_t* whole_runs;
	uint16_t* alphas;
	int32_t width;
} draw_polygon_scan;

// Twice the area an outline encloses, positive when it turns positively.
double draw_polygon_twice_signed_area(const draw_polygon_point* outline, size_t n);
// Writes the outline's points without repeats, closing or non-finite ones into out, and sets *count.
// False when what is left encloses nothing; *count is set all the same.
bool draw_polygon_clean(const draw_polygon_point* outline, size_t n, draw_polygon_point* out, size_t* count);
// Writes the corner of each point of a clean outline into out, which takes n.
void draw_polygon_corners(const draw_polygon_point* outline, size_t n, draw_polygon_corner* out);
// The corners moved a distance to the left of travel, or to the right when negative. out->points takes 2 * n and
// out->first takes n + 1.
void draw_polygon_offset(const draw_polygon_corner* corners, size_t n, double distance, bool bevels,
                         draw_polygon_outline* out);
// The band between two offsets of one outline: a quad at each bevelled corner, and one along each edge.
// out takes 2 * from->corners quads. Returns their number.
size_t draw_polygon_band(const draw_polygon_outline* from, const draw_polygon_outline* to, draw_polygon_quad* out);
// The border's pieces, four points each, turned alike: out takes 8 * n points, sets *count. Scratch holds its
// offsets; DD_NO_MEMORY when it refuses them.
dd_status draw_polygon_border_pieces(dd_arena* scratch, const draw_polygon_corner* corners, size_t n, double width,
                                     draw_polygon_point* out, size_t* count);
// The triangles that cut a clean outline, three indices each, into out (3 * n). *clean is false when no clean
// cut was left, though every corner is still cut away. Scratch holds the cut's working arrays.
dd_status draw_polygon_triangulate(dd_arena* scratch, const draw_polygon_point* outline, size_t n, uint32_t* out,
                                   size_t* count, bool* clean);
// The mesh of a polygon in style, empty when it draws nothing. Scratch holds the working outlines.
dd_status draw_polygon_build_mesh(dd_arena* scratch, const draw_polygon_point* outline, size_t n,
                                  const draw_polygon_style* style, draw_polygon_mesh* out);
// The pixels a polygon can touch: its outline's bounds, with its border and an anti-aliased edge's fringe.
ld_rect draw_polygon_bounds(const draw_polygon_point* outline, size_t n, const draw_polygon_style* style);
// Whether a paint shows anything: its colour, or either end of a gradient, has alpha.
bool draw_polygon_paint_visible(const draw_paint* paint);
// The storage a fill takes for up to edge_cap edges over a canvas width wide; DD_NO_MEMORY if scratch refuses it.
dd_status draw_polygon_scan_alloc(dd_arena* scratch, size_t edge_cap, int32_t width, draw_polygon_scan* out);
// Fills the union of the contours of count points, ends marking each contour's end, by the non-zero rule: in
// paint, smooth or crisp, over the painter's clip. scan holds the working storage, sized for the fill.
void draw_polygon_fill(const draw_painter* p, draw_polygon_scan* scan, const draw_polygon_point* points, size_t count,
                       const size_t* ends, size_t ends_count, const draw_paint* paint, bool smooth);

#ifdef __cplusplus
}
#endif

#endif

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the polygon geometry render's polygon.cpp computes, in doubles as it does, and the scanline fill that
// draws a polygon's contours over the canvas. Internal to draw.

#include "canvas.h"

#include <float.h>
#include <math.h>
#include <string.h>

// A corner whose mitre would reach past this many half widths is bevelled instead.
static const double draw_polygon_miter_limit = 4.0;

// A smooth fill samples this many lines a row, each exactly across; a crisp fill samples the centre line alone.
enum
{
	DRAW_POLYGON_SMOOTH_LINES = 16
};

static draw_polygon_point draw_polygon_at(const double x, const double y)
{
	draw_polygon_point p;
	p.x = x;
	p.y = y;
	return p;
}

// The lesser and greater of two values: each answers its first argument on a tie or a NaN.
static double draw_polygon_min(const double a, const double b)
{
	return b < a ? b : a;
}

static double draw_polygon_max(const double a, const double b)
{
	return a < b ? b : a;
}

static float draw_polygon_minf(const float a, const float b)
{
	return b < a ? b : a;
}

static double draw_polygon_clamp(const double v, const double lo, const double hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

// A coordinate held to the range every int32 holds, then converted.
static int32_t draw_polygon_coord(const double v)
{
	return (int32_t)draw_polygon_clamp(v, -1e9, 1e9);
}

static bool draw_polygon_finite(const draw_polygon_point p)
{
	return isfinite(p.x) && isfinite(p.y);
}

// Equal when each coordinate lies within DBL_EPSILON of the other's.
static bool draw_polygon_same(const draw_polygon_point a, const draw_polygon_point b)
{
	return fabs(a.x - b.x) <= DBL_EPSILON && fabs(a.y - b.y) <= DBL_EPSILON;
}

static draw_polygon_point draw_polygon_unit(const draw_polygon_point v)
{
	const double length = sqrt(v.x * v.x + v.y * v.y);
	if (length > 1e-12)
	{
		return draw_polygon_at(v.x / length, v.y / length);
	}
	return draw_polygon_at(0.0, 0.0);
}

static double draw_polygon_cross(const draw_polygon_point a, const draw_polygon_point b, const draw_polygon_point c)
{
	return (b.x - a.x) * (c.y - b.y) - (b.y - a.y) * (c.x - b.x);
}

static double draw_polygon_edge_side(const draw_polygon_point a, const draw_polygon_point b, const draw_polygon_point p)
{
	return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

// Inside or on the edge of a triangle turned positively; the corners themselves are not inside.
static bool draw_polygon_in_triangle(const draw_polygon_point a, const draw_polygon_point b, const draw_polygon_point c,
                                     const draw_polygon_point p)
{
	if (draw_polygon_same(p, a) || draw_polygon_same(p, b) || draw_polygon_same(p, c))
	{
		return false;
	}
	return draw_polygon_edge_side(a, b, p) >= 0.0 && draw_polygon_edge_side(b, c, p) >= 0.0 &&
	       draw_polygon_edge_side(c, a, p) >= 0.0;
}

double draw_polygon_twice_signed_area(const draw_polygon_point* outline, const size_t n)
{
	double area = 0.0;
	for (size_t i = 0; i < n; ++i)
	{
		const draw_polygon_point a = outline[i];
		const draw_polygon_point b = outline[(i + 1) % n];
		area += a.x * b.y - b.x * a.y;
	}
	return area;
}

bool draw_polygon_clean(const draw_polygon_point* outline, const size_t n, draw_polygon_point* out, size_t* count)
{
	size_t m = 0;
	for (size_t i = 0; i < n; ++i)
	{
		const draw_polygon_point p = outline[i];
		if (!draw_polygon_finite(p))
		{
			continue;
		}
		if (m != 0 && draw_polygon_same(out[m - 1], p))
		{
			continue;
		}
		out[m++] = p;
	}
	while (m > 1 && draw_polygon_same(out[m - 1], out[0]))
	{
		--m;
	}
	*count = m;
	return m >= 3 && fabs(draw_polygon_twice_signed_area(out, m)) > 1e-9;
}

void draw_polygon_corners(const draw_polygon_point* outline, const size_t n, draw_polygon_corner* out)
{
	for (size_t i = 0; i < n; ++i)
	{
		const draw_polygon_point p = outline[i];
		const draw_polygon_point in = draw_polygon_unit(
			draw_polygon_at(p.x - outline[(i + n - 1) % n].x, p.y - outline[(i + n - 1) % n].y));
		const draw_polygon_point next = outline[(i + 1) % n];
		const draw_polygon_point out_dir = draw_polygon_unit(draw_polygon_at(next.x - p.x, next.y - p.y));
		draw_polygon_corner* c = &out[i];

		c->point = p;
		c->normal_in = draw_polygon_at(-in.y, in.x);
		c->normal_out = draw_polygon_at(-out_dir.y, out_dir.x);
		c->bevel_side = 0;

		// The offsets of both edges meet where the move's projection on each normal is one.
		const double cos_turn = c->normal_in.x * c->normal_out.x + c->normal_in.y * c->normal_out.y;

		if (cos_turn < -0.9999)
		{
			// The outline doubles back on itself: no mitre on either side.
			c->miter = c->normal_out;
			c->bevel_side = 2;
			continue;
		}

		const double scale = 1.0 + cos_turn;
		draw_polygon_point miter = draw_polygon_at((c->normal_in.x + c->normal_out.x) / scale,
		                                           (c->normal_in.y + c->normal_out.y) / scale);
		const double length = sqrt(miter.x * miter.x + miter.y * miter.y);

		if (length > draw_polygon_miter_limit)
		{
			const double shrink = draw_polygon_miter_limit / length;
			miter = draw_polygon_at(miter.x * shrink, miter.y * shrink);
			// The offsets part on the side away from the turn.
			c->bevel_side = in.x * out_dir.y - in.y * out_dir.x > 0.0 ? -1 : 1;
		}

		c->miter = miter;
	}
}

void draw_polygon_offset(const draw_polygon_corner* corners, const size_t n, const double distance, const bool bevels,
                         draw_polygon_outline* out)
{
	const int32_t side = distance > 0.0 ? 1 : distance < 0.0 ? -1 : 0;
	size_t m = 0;

	for (size_t i = 0; i < n; ++i)
	{
		const draw_polygon_corner* c = &corners[i];
		out->first[i] = m;

		if (bevels && side != 0 && (c->bevel_side == side || c->bevel_side == 2))
		{
			out->points[m++] = draw_polygon_at(c->point.x + c->normal_in.x * distance,
			                                   c->point.y + c->normal_in.y * distance);
			out->points[m++] = draw_polygon_at(c->point.x + c->normal_out.x * distance,
			                                   c->point.y + c->normal_out.y * distance);
		}
		else
		{
			out->points[m++] = draw_polygon_at(c->point.x + c->miter.x * distance, c->point.y + c->miter.y * distance);
		}
	}

	out->first[n] = m;
	out->corners = n;
}

size_t draw_polygon_band(const draw_polygon_outline* from, const draw_polygon_outline* to, draw_polygon_quad* out)
{
	const size_t count = from->corners;
	size_t q = 0;

	for (size_t i = 0; i < count; ++i)
	{
		const size_t next = (i + 1) % count;
		const size_t from_first = from->first[i];
		const size_t from_last = from->first[i + 1] - 1;
		const size_t to_first = to->first[i];
		const size_t to_last = to->first[i + 1] - 1;

		if (from_first != from_last || to_first != to_last)
		{
			draw_polygon_quad* quad = &out[q++];
			quad->point[0] = from->points[from_first];
			quad->point[1] = from->points[from_last];
			quad->point[2] = to->points[to_last];
			quad->point[3] = to->points[to_first];
		}

		draw_polygon_quad* quad = &out[q++];
		quad->point[0] = from->points[from_last];
		quad->point[1] = from->points[from->first[next]];
		quad->point[2] = to->points[to->first[next]];
		quad->point[3] = to->points[to_last];
	}

	return q;
}

static dd_status draw_polygon_outline_alloc(dd_arena* scratch, const size_t corners, draw_polygon_outline* out)
{
	out->points = draw_arena_array(scratch, 2 * corners, sizeof(draw_polygon_point), _Alignof(draw_polygon_point));
	out->first = draw_arena_array(scratch, corners + 1, sizeof(size_t), _Alignof(size_t));
	out->corners = corners;
	return out->points != NULL && out->first != NULL ? DD_OK : DD_NO_MEMORY;
}

dd_status draw_polygon_border_pieces(dd_arena* scratch, const draw_polygon_corner* corners, const size_t n,
                                     const double width, draw_polygon_point* out, size_t* count)
{
	*count = 0;
	if (n == 0)
	{
		return DD_OK;
	}

	draw_polygon_outline from;
	draw_polygon_outline to;
	if (draw_polygon_outline_alloc(scratch, n, &from) != DD_OK || draw_polygon_outline_alloc(scratch, n, &to) != DD_OK)
	{
		return DD_NO_MEMORY;
	}
	draw_polygon_quad* quads = draw_arena_array(scratch, 2 * n, sizeof(draw_polygon_quad), _Alignof(draw_polygon_quad));
	if (quads == NULL)
	{
		return DD_NO_MEMORY;
	}

	const double half = width / 2.0;
	draw_polygon_offset(corners, n, half, true, &from);
	draw_polygon_offset(corners, n, -half, true, &to);
	const size_t quad_count = draw_polygon_band(&from, &to, quads);

	for (size_t q = 0; q < quad_count; ++q)
	{
		const draw_polygon_quad* piece = &quads[q];
		const double area = draw_polygon_twice_signed_area(piece->point, 4);
		if (fabs(area) < 1e-9)
		{
			continue;
		}

		if (area > 0.0)
		{
			for (size_t k = 0; k < 4; ++k)
			{
				out[(*count)++] = piece->point[k];
			}
		}
		else
		{
			for (size_t k = 4; k-- > 0;)
			{
				out[(*count)++] = piece->point[k];
			}
		}
	}

	return DD_OK;
}

// The state of a triangulation's ear test: the outline, the turn its tests are made against, and the corners that are
// not convex, which are the only ones an ear can contain.
typedef struct draw_polygon_cutter
{
	const draw_polygon_point* outline;
	double turn;
	const uint32_t* reflex;
	size_t reflex_count;
	uint8_t* removed;
} draw_polygon_cutter;

static double draw_polygon_convex_at(const draw_polygon_point* outline, const uint32_t a, const uint32_t b,
                                     const uint32_t c, const double turn)
{
	return draw_polygon_cross(outline[a], outline[b], outline[c]) * turn;
}

static bool draw_polygon_is_ear(const draw_polygon_cutter* k, const uint32_t a, const uint32_t b, const uint32_t c)
{
	if (draw_polygon_convex_at(k->outline, a, b, c, k->turn) <= 0.0)
	{
		return false;
	}

	const draw_polygon_point pa = k->turn > 0.0 ? k->outline[a] : k->outline[c];
	const draw_polygon_point pc = k->turn > 0.0 ? k->outline[c] : k->outline[a];

	for (size_t i = 0; i < k->reflex_count; ++i)
	{
		const uint32_t r = k->reflex[i];
		if (k->removed[r] || r == a || r == b || r == c)
		{
			continue;
		}
		if (draw_polygon_in_triangle(pa, k->outline[b], pc, k->outline[r]))
		{
			return false;
		}
	}

	return true;
}

static void draw_polygon_add_triangle(uint32_t* out, size_t* count, const uint32_t a, const uint32_t b,
                                      const uint32_t c)
{
	out[*count * 3 + 0] = a;
	out[*count * 3 + 1] = b;
	out[*count * 3 + 2] = c;
	++*count;
}

dd_status draw_polygon_triangulate(dd_arena* scratch, const draw_polygon_point* outline, const size_t n, uint32_t* out,
                                   size_t* count, bool* clean)
{
	*count = 0;
	*clean = false;
	if (n < 3)
	{
		return DD_OK;
	}

	// Every test below is made as if the outline turned positively.
	const double turn = draw_polygon_twice_signed_area(outline, n) >= 0.0 ? 1.0 : -1.0;
	const uint32_t cnt = (uint32_t)n;

	bool convex = true;
	for (uint32_t i = 0; i < cnt && convex; ++i)
	{
		convex = draw_polygon_convex_at(outline, (i + cnt - 1) % cnt, i, (i + 1) % cnt, turn) >= 0.0;
	}

	if (convex)
	{
		for (uint32_t i = 1; i + 1 < cnt; ++i)
		{
			draw_polygon_add_triangle(out, count, 0, i, i + 1);
		}
		*clean = true;
		return DD_OK;
	}

	uint32_t* prev = draw_arena_array(scratch, cnt, sizeof(uint32_t), _Alignof(uint32_t));
	uint32_t* next = draw_arena_array(scratch, cnt, sizeof(uint32_t), _Alignof(uint32_t));
	uint8_t* removed = draw_arena_array(scratch, cnt, sizeof(uint8_t), 1);
	uint32_t* reflex = draw_arena_array(scratch, cnt, sizeof(uint32_t), _Alignof(uint32_t));
	if (prev == NULL || next == NULL || removed == NULL || reflex == NULL)
	{
		return DD_NO_MEMORY;
	}

	// Only a corner that is not convex can lie inside an ear; one that becomes convex never turns back.
	size_t reflex_count = 0;
	for (uint32_t i = 0; i < cnt; ++i)
	{
		prev[i] = (i + cnt - 1) % cnt;
		next[i] = (i + 1) % cnt;
		if (draw_polygon_convex_at(outline, prev[i], i, next[i], turn) <= 0.0)
		{
			reflex[reflex_count++] = i;
		}
	}

	draw_polygon_cutter k;
	k.outline = outline;
	k.turn = turn;
	k.reflex = reflex;
	k.reflex_count = reflex_count;
	k.removed = removed;

	bool ok = true;
	uint32_t remaining = cnt;
	uint32_t i = 0;
	uint32_t stalled = 0;

	while (remaining > 3)
	{
		const uint32_t a = prev[i];
		const uint32_t c = next[i];
		const double turn_here = draw_polygon_convex_at(outline, a, i, c, turn);
		const bool ear = turn_here == 0.0 || draw_polygon_is_ear(&k, a, i, c);

		if (!ear && stalled <= remaining)
		{
			i = c;
			++stalled;
			continue;
		}

		// With no clean ear left the outline crosses itself; cutting anyway still ends.
		if (!ear)
		{
			ok = false;
		}

		// A corner on a straight line encloses nothing, so it goes without a triangle.
		if (turn_here != 0.0)
		{
			draw_polygon_add_triangle(out, count, a, i, c);
		}
		removed[i] = 1;
		next[a] = c;
		prev[c] = a;
		--remaining;
		stalled = 0;
		i = a;
	}

	draw_polygon_add_triangle(out, count, prev[i], i, next[i]);
	*clean = ok;
	return DD_OK;
}

static void draw_polygon_mesh_vertex_add(draw_polygon_mesh* m, const draw_polygon_point p, const float coverage)
{
	if (m->vertex_count >= m->vertex_cap)
	{
		m->overflow = true;
		return;
	}
	m->vertices[m->vertex_count].position = p;
	m->vertices[m->vertex_count].coverage = coverage;
	++m->vertex_count;
}

static void draw_polygon_mesh_index_add(draw_polygon_mesh* m, const uint32_t index)
{
	if (m->index_count >= m->index_cap)
	{
		m->overflow = true;
		return;
	}
	m->indices[m->index_count++] = index;
}

// The band's quadrilaterals as mesh triangles: the first two points at one coverage, the last two at the other.
static void draw_polygon_mesh_band(draw_polygon_mesh* m, const draw_polygon_outline* from, const float from_coverage,
                                   const draw_polygon_outline* to, const float to_coverage, draw_polygon_quad* quads)
{
	static const uint32_t order[6] = {0, 1, 2, 0, 2, 3};
	const size_t count = draw_polygon_band(from, to, quads);

	for (size_t q = 0; q < count; ++q)
	{
		const uint32_t first = (uint32_t)m->vertex_count;
		for (size_t k = 0; k < 4; ++k)
		{
			draw_polygon_mesh_vertex_add(m, quads[q].point[k], k < 2 ? from_coverage : to_coverage);
		}
		for (size_t k = 0; k < 6; ++k)
		{
			draw_polygon_mesh_index_add(m, first + order[k]);
		}
	}
}

dd_status draw_polygon_build_mesh(dd_arena* scratch, const draw_polygon_point* outline, const size_t n,
                                  const draw_polygon_style* style, draw_polygon_mesh* out)
{
	out->vertex_count = 0;
	out->index_count = 0;
	out->border_vertex = 0;
	out->border_index = 0;
	out->overflow = false;

	draw_polygon_point* points = draw_arena_array(scratch, n, sizeof(draw_polygon_point), _Alignof(draw_polygon_point));
	if (points == NULL)
	{
		return DD_NO_MEMORY;
	}
	size_t m = 0;
	if (!draw_polygon_clean(outline, n, points, &m))
	{
		return DD_OK;
	}

	draw_polygon_corner* corners = draw_arena_array(scratch, m, sizeof(draw_polygon_corner),
	                                                _Alignof(draw_polygon_corner));
	draw_polygon_quad* quads = draw_arena_array(scratch, 2 * m, sizeof(draw_polygon_quad), _Alignof(draw_polygon_quad));
	uint32_t* triangles = draw_arena_array(scratch, 3 * m, sizeof(uint32_t), _Alignof(uint32_t));
	if (corners == NULL || quads == NULL || triangles == NULL)
	{
		return DD_NO_MEMORY;
	}

	draw_polygon_corners(points, m, corners);
	// A left normal points inward when the outline turns positively.
	const double inward = draw_polygon_twice_signed_area(points, m) > 0.0 ? 1.0 : -1.0;
	const bool fill = draw_polygon_paint_visible(&style->fill);
	const bool smooth = !style->crisp;
	const double border_width = (double)style->border_width;
	const bool has_border = style->border.a > 0.0f && border_width > 0.0;

	if (fill)
	{
		size_t triangle_count = 0;
		bool clean = false;
		if (draw_polygon_triangulate(scratch, points, m, triangles, &triangle_count, &clean) != DD_OK)
		{
			return DD_NO_MEMORY;
		}
		// The mesh draws the triangles whether or not the cut was clean.
		(void)clean;

		if (smooth)
		{
			// The fill stops half a pixel inside its edge, and a fringe fades from there to half a pixel outside.
			draw_polygon_outline inside;
			draw_polygon_outline outside;
			if (draw_polygon_outline_alloc(scratch, m, &inside) != DD_OK ||
			    draw_polygon_outline_alloc(scratch, m, &outside) != DD_OK)
			{
				return DD_NO_MEMORY;
			}
			draw_polygon_offset(corners, m, 0.5 * inward, false, &inside);
			draw_polygon_offset(corners, m, -0.5 * inward, false, &outside);

			for (size_t i = 0; i < inside.first[m]; ++i)
			{
				draw_polygon_mesh_vertex_add(out, inside.points[i], 1.0f);
			}
			for (size_t i = 0; i < 3 * triangle_count; ++i)
			{
				draw_polygon_mesh_index_add(out, triangles[i]);
			}
			draw_polygon_mesh_band(out, &inside, 1.0f, &outside, 0.0f, quads);
		}
		else
		{
			for (size_t i = 0; i < m; ++i)
			{
				draw_polygon_mesh_vertex_add(out, points[i], 1.0f);
			}
			for (size_t i = 0; i < 3 * triangle_count; ++i)
			{
				draw_polygon_mesh_index_add(out, triangles[i]);
			}
		}
	}

	out->border_vertex = out->vertex_count;
	out->border_index = out->index_count;

	if (has_border)
	{
		const double half = border_width / 2.0;
		draw_polygon_outline a;
		draw_polygon_outline b;
		draw_polygon_outline c;
		draw_polygon_outline d;
		if (draw_polygon_outline_alloc(scratch, m, &a) != DD_OK || draw_polygon_outline_alloc(scratch, m, &b) != DD_OK)
		{
			return DD_NO_MEMORY;
		}

		if (!smooth)
		{
			draw_polygon_offset(corners, m, half, true, &a);
			draw_polygon_offset(corners, m, -half, true, &b);
			draw_polygon_mesh_band(out, &a, 1.0f, &b, 1.0f, quads);
		}
		else
		{
			if (draw_polygon_outline_alloc(scratch, m, &c) != DD_OK ||
			    draw_polygon_outline_alloc(scratch, m, &d) != DD_OK)
			{
				return DD_NO_MEMORY;
			}
			// The border's edges and their fringes, each an offset of the outline.
			draw_polygon_offset(corners, m, half + 0.5, true, &a);
			draw_polygon_offset(corners, m, -(half + 0.5), true, &b);
			if (border_width >= 1.0)
			{
				draw_polygon_offset(corners, m, half - 0.5, true, &c);
				draw_polygon_offset(corners, m, -(half - 0.5), true, &d);
				if (half > 0.5)
				{
					draw_polygon_mesh_band(out, &c, 1.0f, &d, 1.0f, quads);
				}
				draw_polygon_mesh_band(out, &c, 1.0f, &a, 0.0f, quads);
				draw_polygon_mesh_band(out, &d, 1.0f, &b, 0.0f, quads);
			}
			else
			{
				// Thinner than a pixel: it covers that share of the pixels it crosses.
				draw_polygon_offset(corners, m, 0.0, true, &c);
				const float coverage = (float)border_width;
				draw_polygon_mesh_band(out, &c, coverage, &a, 0.0f, quads);
				draw_polygon_mesh_band(out, &c, coverage, &b, 0.0f, quads);
			}
		}
	}

	return out->overflow ? DD_TOO_SMALL : DD_OK;
}

ld_rect draw_polygon_bounds(const draw_polygon_point* outline, const size_t n, const draw_polygon_style* style)
{
	double min_x = DBL_MAX;
	double min_y = DBL_MAX;
	double max_x = -DBL_MAX;
	double max_y = -DBL_MAX;

	for (size_t i = 0; i < n; ++i)
	{
		const draw_polygon_point p = outline[i];
		if (!draw_polygon_finite(p))
		{
			continue;
		}
		min_x = draw_polygon_min(min_x, p.x);
		min_y = draw_polygon_min(min_y, p.y);
		max_x = draw_polygon_max(max_x, p.x);
		max_y = draw_polygon_max(max_y, p.y);
	}

	ld_rect r = {0, 0, 0, 0};
	if (min_x > max_x)
	{
		return r;
	}

	// A mitre reaches out to its limit, and an anti-aliased edge a pixel past that.
	const bool border = style->border.a > 0.0f && (double)style->border_width > 0.0;
	const double reach = (border ? (double)style->border_width / 2.0 * draw_polygon_miter_limit : 0.0) + 2.0;
	r.left = draw_polygon_coord(floor(min_x - reach));
	r.top = draw_polygon_coord(floor(min_y - reach));
	r.right = draw_polygon_coord(ceil(max_x + reach));
	r.bottom = draw_polygon_coord(ceil(max_y + reach));
	return r;
}

bool draw_polygon_paint_visible(const draw_paint* paint)
{
	switch (paint->kind)
	{
	case DRAW_PAINT_LINEAR:
	case DRAW_PAINT_RADIAL: return paint->from_colour.a > 0.0f || paint->to_colour.a > 0.0f;
	case DRAW_PAINT_SOLID: return paint->from_colour.a > 0.0f;
	}
	return false;
}

// How far along a gradient a point is: zero at the start or centre, one at the end or radius, past them beyond.
static double draw_polygon_paint_position(const draw_paint* paint, const double px, const double py)
{
	switch (paint->kind)
	{
	case DRAW_PAINT_LINEAR:
	{
		const double ax = (double)paint->to.x - (double)paint->from.x;
		const double ay = (double)paint->to.y - (double)paint->from.y;
		const double length_sq = ax * ax + ay * ay;
		if (!(length_sq > 1e-12))
		{
			return 1.0;
		}
		return ((px - (double)paint->from.x) * ax + (py - (double)paint->from.y) * ay) / length_sq;
	}
	case DRAW_PAINT_RADIAL:
	{
		const double radius = (double)paint->radius;
		if (!(radius > 1e-6))
		{
			return 1.0;
		}
		const double dx = px - (double)paint->from.x;
		const double dy = py - (double)paint->from.y;
		return sqrt(dx * dx + dy * dy) / radius;
	}
	case DRAW_PAINT_SOLID: return 0.0;
	}
	return 0.0;
}

// The colour at a gradient position, held to its ends and mixed premultiplied.
static draw_color draw_polygon_blend_stops(const draw_color from, const draw_color to, const double position)
{
	const float t = (float)draw_polygon_clamp(position, 0.0, 1.0);
	const float a = from.a + (to.a - from.a) * t;
	draw_color out;
	if (a <= 0.0f)
	{
		out = from;
		out.a = 0.0f;
		return out;
	}
	out.r = (from.r * from.a + (to.r * to.a - from.r * from.a) * t) / a;
	out.g = (from.g * from.a + (to.g * to.a - from.g * from.a) * t) / a;
	out.b = (from.b * from.a + (to.b * to.a - from.b * from.a) * t) / a;
	out.a = a;
	return out;
}

static draw_color draw_polygon_paint_at(const draw_paint* paint, const double position)
{
	if (paint->kind == DRAW_PAINT_SOLID)
	{
		return paint->from_colour;
	}
	return draw_polygon_blend_stops(paint->from_colour, paint->to_colour, position);
}

// The row being filled: its area, the coverage and whole-pixel counts indexed from area.left, and the touched span.
typedef struct draw_polygon_row
{
	ld_rect area;
	float* coverage;
	int32_t* whole_runs;
	float weight;
	int32_t touched_left;
	int32_t touched_right;
} draw_polygon_row;

// The state a fill sweeps the rows with.
typedef struct draw_polygon_sweep
{
	const draw_polygon_edge* edges;
	size_t edge_count;
	size_t next_edge;
	size_t* active;
	size_t active_count;
	draw_polygon_crossing* crossings;
	draw_polygon_row row;
} draw_polygon_sweep;

dd_status draw_polygon_scan_alloc(dd_arena* scratch, const size_t edge_cap, const int32_t width, draw_polygon_scan* out)
{
	const size_t w = width > 0 ? (size_t)width : 0;
	out->edges = draw_arena_array_uninit(scratch, edge_cap, sizeof(draw_polygon_edge), _Alignof(draw_polygon_edge));
	out->active = draw_arena_array_uninit(scratch, edge_cap, sizeof(size_t), _Alignof(size_t));
	out->crossings = draw_arena_array_uninit(scratch, edge_cap, sizeof(draw_polygon_crossing),
	                                         _Alignof(draw_polygon_crossing));
	out->coverage = draw_arena_array_uninit(scratch, w, sizeof(float), _Alignof(float));
	out->whole_runs = draw_arena_array_uninit(scratch, w + 1, sizeof(int32_t), _Alignof(int32_t));
	out->alphas = draw_arena_array_uninit(scratch, w, sizeof(uint16_t), _Alignof(uint16_t));
	out->edge_cap = edge_cap;
	out->width = width;
	if (out->edges == NULL || out->active == NULL || out->crossings == NULL || out->coverage == NULL ||
	    out->whole_runs == NULL || out->alphas == NULL)
	{
		return DD_NO_MEMORY;
	}
	return DD_OK;
}

// The edges a fill's contours make, sorted by their upper ends, and the pixels they can reach, clipped to the rows the
// painter's clip covers: an edge wholly above or below those rows cannot reach a row it draws.
static ld_rect draw_polygon_collect(const draw_painter* p, const draw_polygon_point* points, const size_t count,
                                    const size_t* ends, const size_t ends_count, const size_t edge_cap,
                                    draw_polygon_edge* edges, size_t* edge_count)
{
	const double clip_top = (double)p->clip.top;
	const double clip_bottom = (double)p->clip.bottom;
	double min_x = DBL_MAX;
	double min_y = DBL_MAX;
	double max_x = -DBL_MAX;
	double max_y = -DBL_MAX;
	size_t n = 0;
	size_t begin = 0;

	for (size_t e = 0; e < ends_count; ++e)
	{
		const size_t end = ends[e];
		if (end > count || end < begin + 3)
		{
			begin = end;
			continue;
		}

		for (size_t i = begin; i < end; ++i)
		{
			draw_polygon_point a = points[i];
			draw_polygon_point b = points[i + 1 < end ? i + 1 : begin];
			if (!draw_polygon_finite(a) || !draw_polygon_finite(b))
			{
				continue;
			}
			if (a.y == b.y)
			{
				continue;
			}

			int32_t direction = 1;
			if (a.y > b.y)
			{
				const draw_polygon_point t = a;
				a = b;
				b = t;
				direction = -1;
			}
			if (b.y <= clip_top || a.y >= clip_bottom)
			{
				continue;
			}

			min_x = draw_polygon_min(min_x, draw_polygon_min(a.x, b.x));
			min_y = draw_polygon_min(min_y, a.y);
			max_x = draw_polygon_max(max_x, draw_polygon_max(a.x, b.x));
			max_y = draw_polygon_max(max_y, b.y);

			LD_CHECK(n < edge_cap);
			edges[n].x0 = a.x;
			edges[n].y0 = a.y;
			edges[n].y1 = b.y;
			edges[n].dxdy = (b.x - a.x) / (b.y - a.y);
			edges[n].direction = direction;
			++n;
		}
		begin = end;
	}

	*edge_count = n;
	ld_rect r = {0, 0, 0, 0};
	if (n == 0)
	{
		return r;
	}
	r.left = draw_polygon_coord(floor(min_x));
	r.top = draw_polygon_coord(floor(min_y));
	r.right = draw_polygon_coord(ceil(max_x)) + 1;
	r.bottom = draw_polygon_coord(ceil(max_y)) + 1;
	return r;
}

static bool draw_polygon_edge_before(const draw_polygon_edge* a, const draw_polygon_edge* b)
{
	return a->y0 < b->y0;
}

static void draw_polygon_sift(draw_polygon_edge* e, const size_t start, const size_t end)
{
	size_t root = start;
	while (2 * root + 1 < end)
	{
		size_t child = 2 * root + 1;
		if (child + 1 < end && draw_polygon_edge_before(&e[child], &e[child + 1]))
		{
			++child;
		}
		if (!draw_polygon_edge_before(&e[root], &e[child]))
		{
			return;
		}
		const draw_polygon_edge t = e[root];
		e[root] = e[child];
		e[child] = t;
		root = child;
	}
}

// Sorts edges by y0: an insertion sort for a few, which keeps equal edges in their order for small
// sets, and a heap sort beyond that.
static void draw_polygon_sort_edges(draw_polygon_edge* e, const size_t n)
{
	if (n <= 32)
	{
		for (size_t i = 1; i < n; ++i)
		{
			const draw_polygon_edge key = e[i];
			size_t j = i;
			while (j > 0 && key.y0 < e[j - 1].y0)
			{
				e[j] = e[j - 1];
				--j;
			}
			e[j] = key;
		}
		return;
	}

	for (size_t i = n / 2; i-- > 0;)
	{
		draw_polygon_sift(e, i, n);
	}
	for (size_t end = n - 1; end > 0; --end)
	{
		const draw_polygon_edge t = e[0];
		e[0] = e[end];
		e[end] = t;
		draw_polygon_sift(e, 0, end);
	}
}

static bool draw_polygon_crosses_after(const draw_polygon_crossing* a, const draw_polygon_crossing* b)
{
	return a->x > b->x || (a->x == b->x && a->edge > b->edge);
}

// The crossings sorted by x, and those at one x by their edges. They come in the last line's order, so there is little
// to move.
static void draw_polygon_sort_crossings(draw_polygon_crossing* c, const size_t n)
{
	for (size_t i = 1; i < n; ++i)
	{
		if (!draw_polygon_crosses_after(&c[i - 1], &c[i]))
		{
			continue;
		}
		const draw_polygon_crossing key = c[i];
		size_t j = i;
		do
		{
			c[j] = c[j - 1];
			--j;
		} while (j > 0 && draw_polygon_crosses_after(&c[j - 1], &key));
		c[j] = key;
	}
}

// The coverage a smooth span adds: each pixel it covers in part takes its share, and the whole ones are counted by
// their differences, so a long span costs two writes.
static void draw_polygon_emit_smooth(draw_polygon_row* row, const double span_start, const double span_end)
{
	const double x0 = draw_polygon_max(span_start, (double)row->area.left);
	const double x1 = draw_polygon_min(span_end, (double)row->area.right);
	if (x1 <= x0)
	{
		return;
	}

	const int32_t first = (int32_t)floor(x0);
	const int32_t last = (int32_t)floor(x1);
	row->touched_left = first < row->touched_left ? first : row->touched_left;
	const int32_t reach = last + 1 < row->area.right ? last + 1 : row->area.right;
	row->touched_right = reach > row->touched_right ? reach : row->touched_right;

	if (first == last)
	{
		row->coverage[first - row->area.left] += (float)(x1 - x0) * row->weight;
		return;
	}

	int32_t whole = first;
	if (x0 > (double)first)
	{
		row->coverage[first - row->area.left] += (float)((double)(first + 1) - x0) * row->weight;
		++whole;
	}
	++row->whole_runs[whole - row->area.left];
	--row->whole_runs[last - row->area.left];
	if (last < row->area.right)
	{
		row->coverage[last - row->area.left] += (float)(x1 - (double)last) * row->weight;
	}
}

// A crisp span covers the pixels whose centres lie inside it: left-edge centres are in, right-edge centres are not.
static void draw_polygon_emit_crisp(draw_polygon_row* row, const double span_start, const double span_end)
{
	const int32_t first_wanted = draw_polygon_coord(ceil(span_start - 0.5));
	const int32_t last_wanted = draw_polygon_coord(ceil(span_end - 0.5));
	const int32_t first = first_wanted > row->area.left ? first_wanted : row->area.left;
	const int32_t last = last_wanted < row->area.right ? last_wanted : row->area.right;
	for (int32_t px = first; px < last; ++px)
	{
		row->coverage[px - row->area.left] = 1.0f;
	}
	if (first < last)
	{
		row->touched_left = first < row->touched_left ? first : row->touched_left;
		row->touched_right = last > row->touched_right ? last : row->touched_right;
	}
}

static void draw_polygon_emit(draw_polygon_row* row, const bool smooth, const double span_start, const double span_end)
{
	if (smooth)
	{
		draw_polygon_emit_smooth(row, span_start, span_end);
	}
	else
	{
		draw_polygon_emit_crisp(row, span_start, span_end);
	}
}

// Walks the sorted crossings, emitting each span the non-zero rule fills.
static void draw_polygon_walk(const draw_polygon_crossing* c, const size_t n, draw_polygon_row* row, const bool smooth)
{
	int32_t winding = 0;
	double span_start = 0.0;

	for (size_t i = 0; i < n; ++i)
	{
		const int32_t before = winding;
		winding += c[i].direction;
		if (before == 0 && winding != 0)
		{
			span_start = c[i].x;
			continue;
		}
		if (before == 0 || winding != 0)
		{
			continue;
		}
		draw_polygon_emit(row, smooth, span_start, c[i].x);
	}
}

// The active edges' crossings with a sample line, sorted, with the edges put in the same order for the next line.
static void draw_polygon_find_crossings(draw_polygon_sweep* s, const double sample_y)
{
	const size_t n = s->active_count;
	for (size_t i = 0; i < n; ++i)
	{
		const size_t e = s->active[i];
		const draw_polygon_edge* ed = &s->edges[e];
		s->crossings[i].x = ed->x0 + (sample_y - ed->y0) * ed->dxdy;
		s->crossings[i].step = ed->dxdy * (double)s->row.weight;
		s->crossings[i].edge = e;
		s->crossings[i].direction = ed->direction;
	}
	draw_polygon_sort_crossings(s->crossings, n);
	for (size_t i = 0; i < n; ++i)
	{
		s->active[i] = s->crossings[i].edge;
	}
}

static void draw_polygon_advance(draw_polygon_sweep* s, const double sample_y)
{
	while (s->next_edge < s->edge_count && s->edges[s->next_edge].y0 <= sample_y)
	{
		s->active[s->active_count++] = s->next_edge++;
	}

	size_t kept = 0;
	for (size_t i = 0; i < s->active_count; ++i)
	{
		const size_t e = s->active[i];
		if (!(s->edges[e].y1 <= sample_y))
		{
			s->active[kept++] = e;
		}
	}
	s->active_count = kept;
}

// A row whose active edges all run through it, so its sample lines move in steps and need no new edge: each line's
// crossings are the last line's plus one step.
static void draw_polygon_steady(draw_polygon_sweep* s, const double first_y, const int32_t samples)
{
	const float weight = s->row.weight;
	if (s->active_count < 2)
	{
		return;
	}

	if (s->active_count == 2)
	{
		const draw_polygon_edge* e0 = &s->edges[s->active[0]];
		const draw_polygon_edge* e1 = &s->edges[s->active[1]];
		if (e0->direction + e1->direction != 0)
		{
			return;
		}

		double x0 = e0->x0 + (first_y - e0->y0) * e0->dxdy;
		double x1 = e1->x0 + (first_y - e1->y0) * e1->dxdy;
		const double dx0 = e0->dxdy * (double)weight;
		const double dx1 = e1->dxdy * (double)weight;
		for (int32_t k = 0; k < samples; ++k, x0 += dx0, x1 += dx1)
		{
			if (x0 <= x1)
			{
				draw_polygon_emit(&s->row, true, x0, x1);
			}
			else
			{
				draw_polygon_emit(&s->row, true, x1, x0);
			}
		}
		return;
	}

	draw_polygon_find_crossings(s, first_y);
	draw_polygon_walk(s->crossings, s->active_count, &s->row, true);
	for (int32_t k = 1; k < samples; ++k)
	{
		for (size_t i = 0; i < s->active_count; ++i)
		{
			s->crossings[i].x += s->crossings[i].step;
		}
		draw_polygon_sort_crossings(s->crossings, s->active_count);
		draw_polygon_walk(s->crossings, s->active_count, &s->row, true);
	}
	for (size_t i = 0; i < s->active_count; ++i)
	{
		s->active[i] = s->crossings[i].edge;
	}
}

static void draw_polygon_smooth_row(draw_polygon_sweep* s, const int32_t y, const int32_t samples)
{
	const double y_bot = (double)(y + 1);
	const double first_y = (double)y + 0.5 / (double)samples;
	draw_polygon_advance(s, first_y);

	bool steady = s->next_edge >= s->edge_count || s->edges[s->next_edge].y0 >= y_bot;
	for (size_t i = 0; steady && i < s->active_count; ++i)
	{
		if (s->edges[s->active[i]].y1 < y_bot)
		{
			steady = false;
		}
	}

	if (steady)
	{
		draw_polygon_steady(s, first_y, samples);
		return;
	}

	for (int32_t k = 0; k < samples; ++k)
	{
		const double sample_y = (double)y + ((double)k + 0.5) / (double)samples;
		if (k > 0)
		{
			draw_polygon_advance(s, sample_y);
		}

		if (s->active_count >= 2)
		{
			draw_polygon_find_crossings(s, sample_y);
			draw_polygon_walk(s->crossings, s->active_count, &s->row, true);
		}
	}
}

static void draw_polygon_crisp_row(draw_polygon_sweep* s, const int32_t y)
{
	const double sample_y = (double)y + 0.5;
	draw_polygon_advance(s, sample_y);

	if (s->active_count >= 2)
	{
		draw_polygon_find_crossings(s, sample_y);
		draw_polygon_walk(s->crossings, s->active_count, &s->row, false);
	}
}

void draw_polygon_fill(const draw_painter* p, draw_polygon_scan* scan, const draw_polygon_point* points,
                       const size_t count, const size_t* ends, const size_t ends_count, const draw_paint* paint,
                       const bool smooth)
{
	if (!draw_polygon_paint_visible(paint) || count < 3)
	{
		return;
	}

	size_t edge_count = 0;
	const ld_rect bounds = draw_polygon_collect(p, points, count, ends, ends_count, scan->edge_cap, scan->edges,
	                                            &edge_count);
	if (edge_count == 0)
	{
		return;
	}

	const ld_rect area = draw_clip_rect(p, bounds);
	if (ld_rect_is_empty(area))
	{
		return;
	}

	draw_polygon_sort_edges(scan->edges, edge_count);
	const int32_t width = area.right - area.left;
	LD_CHECK(width <= scan->width);
	for (int32_t i = 0; i < width; ++i)
	{
		scan->coverage[i] = 0.0f;
	}
	for (int32_t i = 0; i <= width; ++i)
	{
		scan->whole_runs[i] = 0;
	}

	// Smooth samples sixteen lines a row and takes each one's coverage exactly across; crisp samples the centre.
	const int32_t samples = smooth ? DRAW_POLYGON_SMOOTH_LINES : 1;
	const float weight = 1.0f / (float)samples;
	const bool solid_paint = paint->kind == DRAW_PAINT_SOLID;
	const draw_color zero = {0.0f, 0.0f, 0.0f, 0.0f};
	const draw_color solid = solid_paint ? paint->from_colour : zero;
	// An opaque colour over a whole pixel replaces it, as blend_over would.
	const bool opaque_solid = solid_paint && solid.a >= 1.0f;
	const uint8_t solid_pixel[4] = {draw_to_byte(solid.b), draw_to_byte(solid.g), draw_to_byte(solid.r), 255};
	// A solid paint onto an opaque canvas blends each row's coverage as alphas, in one call of the kernels.
	const bool kernel_blend = solid_paint && p->canvas.opaque;
	const draw_solid solid_lanes = draw_solid_make(solid.r, solid.g, solid.b, solid.a);

	draw_polygon_sweep sweep;
	sweep.edges = scan->edges;
	sweep.edge_count = edge_count;
	sweep.next_edge = 0;
	sweep.active = scan->active;
	sweep.active_count = 0;
	sweep.crossings = scan->crossings;
	sweep.row.area = area;
	sweep.row.coverage = scan->coverage;
	sweep.row.whole_runs = scan->whole_runs;
	sweep.row.weight = weight;

	for (int32_t y = area.top; y < area.bottom; ++y)
	{
		sweep.row.touched_left = area.right;
		sweep.row.touched_right = area.left;

		if (smooth)
		{
			draw_polygon_smooth_row(&sweep, y, samples);
		}
		else
		{
			draw_polygon_crisp_row(&sweep, y);
		}

		const int32_t touched_left = sweep.row.touched_left;
		const int32_t touched_right = sweep.row.touched_right;
		if (touched_left >= touched_right)
		{
			continue;
		}

		uint8_t* at = draw_pixel(p, touched_left, y);
		int32_t crossed_whole = 0;

		if (kernel_blend)
		{
			for (int32_t x = touched_left; x < touched_right; ++x)
			{
				const int32_t i = x - area.left;
				crossed_whole += scan->whole_runs[i];
				scan->whole_runs[i] = 0;
				const float covered = draw_polygon_minf(scan->coverage[i] + (float)crossed_whole * weight, 1.0f);
				scan->coverage[i] = 0.0f;
				uint32_t alpha = 0;
				if (covered >= 1.0f / 512.0f)
				{
					alpha = opaque_solid && covered >= 1.0f ? DRAW_ALPHA_ONE : draw_to_alpha(solid.a * covered);
				}
				scan->alphas[x - touched_left] = (uint16_t)alpha;
			}
			p->k->blend_alpha(draw_canvas_run(at, (size_t)(touched_right - touched_left)),
			                  ld_view_u16_make(scan->alphas, (size_t)(touched_right - touched_left)), &solid_lanes);
			scan->whole_runs[touched_right - area.left] = 0;
			continue;
		}

		for (int32_t x = touched_left; x < touched_right; ++x, at += 4)
		{
			const int32_t i = x - area.left;
			crossed_whole += scan->whole_runs[i];
			scan->whole_runs[i] = 0;
			const float covered = draw_polygon_minf(scan->coverage[i] + (float)crossed_whole * weight, 1.0f);
			scan->coverage[i] = 0.0f;
			if (covered < 1.0f / 512.0f)
			{
				continue;
			}

			if (opaque_solid && covered >= 1.0f)
			{
				memcpy(at, solid_pixel, sizeof solid_pixel);
				continue;
			}

			const draw_color c = solid_paint
			                         ? solid
			                         : draw_polygon_paint_at(paint, draw_polygon_paint_position(paint, (double)x + 0.5,
			                                                                                    (double)y + 0.5));
			draw_blend_over(at, c, covered, p->canvas.opaque);
		}

		scan->whole_runs[touched_right - area.left] = 0;
	}
}

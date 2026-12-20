// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the points, sizes and rectangles every layer passes, in integers and in floats, and their operations. C17
// that also compiles as C++.

#ifndef LIBDESKTOP_BASE_GEOMETRY_H
#define LIBDESKTOP_BASE_GEOMETRY_H

#include <float.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The integer set. ld_rect holds edges: right and bottom are the coordinates of its far edges, not a size, so its width
   is right - left and it is empty when left >= right or top >= bottom. */
typedef struct ld_point
{
	int32_t x;
	int32_t y;
} ld_point;

typedef struct ld_size
{
	int32_t width;
	int32_t height;
} ld_size;

typedef struct ld_rect
{
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
} ld_rect;

/* The float set, in float. ld_rectf holds an origin and an extent: x and y are its origin, width and height its extent,
   so its right edge is x + width and its bottom edge y + height. */
typedef struct ld_pointf
{
	float x;
	float y;
} ld_pointf;

typedef struct ld_sizef
{
	float width;
	float height;
} ld_sizef;

typedef struct ld_rectf
{
	float x;
	float y;
	float width;
	float height;
} ld_rectf;

/* p moved by by. */
static inline ld_point ld_point_offset(ld_point p, ld_size by)
{
	ld_point r;
	r.x = p.x + by.width;
	r.y = p.y + by.height;
	return r;
}

/* Whether either side is zero. */
static inline bool ld_size_is_empty(ld_size s)
{
	return s.width == 0 || s.height == 0;
}

/* s with n added to each side. */
static inline ld_size ld_size_inflate(ld_size s, int32_t n)
{
	ld_size r;
	r.width = s.width + n;
	r.height = s.height + n;
	return r;
}

/* r moved by by. */
static inline ld_rect ld_rect_offset(ld_rect r, ld_point by)
{
	ld_rect o;
	o.left = r.left + by.x;
	o.top = r.top + by.y;
	o.right = r.right + by.x;
	o.bottom = r.bottom + by.y;
	return o;
}

/* r grown by by: its left and top move out by by.width and by.height, its right and bottom out by the same. */
static inline ld_rect ld_rect_inflate(ld_rect r, ld_size by)
{
	ld_rect o;
	o.left = r.left - by.width;
	o.top = r.top - by.height;
	o.right = r.right + by.width;
	o.bottom = r.bottom + by.height;
	return o;
}

/* Whether r has no area: its left is not before its right, or its top is not before its bottom. */
static inline bool ld_rect_is_empty(ld_rect r)
{
	return r.left >= r.right || r.top >= r.bottom;
}

/* Whether p lies in r, its edges included. */
static inline bool ld_rect_contains(ld_rect r, ld_point p)
{
	return r.left <= p.x && r.right >= p.x && r.top <= p.y && r.bottom >= p.y;
}

/* Whether a and b share some area; rectangles that only touch do not. */
static inline bool ld_rect_intersects(ld_rect a, ld_rect b)
{
	return a.left < b.right && a.top < b.bottom && a.right > b.left && a.bottom > b.top;
}

/* The area a and b share, or the zero rectangle when they share none. */
static inline ld_rect ld_rect_intersect(ld_rect a, ld_rect b)
{
	ld_rect r;
	if (!ld_rect_intersects(a, b))
	{
		r.left = 0;
		r.top = 0;
		r.right = 0;
		r.bottom = 0;
		return r;
	}
	r.left = a.left > b.left ? a.left : b.left;
	r.top = a.top > b.top ? a.top : b.top;
	r.right = a.right < b.right ? a.right : b.right;
	r.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
	return r;
}

/* The smallest rectangle holding a and b. An empty one adds nothing, so the other is answered as it is. */
static inline ld_rect ld_rect_union(ld_rect a, ld_rect b)
{
	ld_rect r;
	if (ld_rect_is_empty(a))
	{
		return b;
	}
	if (ld_rect_is_empty(b))
	{
		return a;
	}
	r.left = a.left < b.left ? a.left : b.left;
	r.top = a.top < b.top ? a.top : b.top;
	r.right = a.right > b.right ? a.right : b.right;
	r.bottom = a.bottom > b.bottom ? a.bottom : b.bottom;
	return r;
}

/* p moved by by. */
static inline ld_pointf ld_pointf_offset(ld_pointf p, ld_sizef by)
{
	ld_pointf r;
	r.x = p.x + by.width;
	r.y = p.y + by.height;
	return r;
}

/* Whether both sides are zero, where ld_size_is_empty needs only one. */
static inline bool ld_sizef_is_empty(ld_sizef s)
{
	return s.width == 0.0f && s.height == 0.0f;
}

/* r moved by by. */
static inline ld_rectf ld_rectf_offset(ld_rectf r, ld_pointf by)
{
	ld_rectf o;
	o.x = r.x + by.x;
	o.y = r.y + by.y;
	o.width = r.width;
	o.height = r.height;
	return o;
}

/* r grown by by on each side: x and y move out by by.width and by.height, and the extent grows by twice as much. */
static inline ld_rectf ld_rectf_inflate(ld_rectf r, ld_sizef by)
{
	ld_rectf o;
	o.x = r.x - by.width;
	o.y = r.y - by.height;
	o.width = r.width + 2.0f * by.width;
	o.height = r.height + 2.0f * by.height;
	return o;
}

/* Whether either extent is zero, to within FLT_EPSILON. */
static inline bool ld_rectf_is_empty(ld_rectf r)
{
	return (r.width <= FLT_EPSILON && r.width >= -FLT_EPSILON) || (r.height <= FLT_EPSILON && r.height >= -FLT_EPSILON);
}

/* Whether p lies in r: the left and top edges are in it, the right and bottom are not. */
static inline bool ld_rectf_contains(ld_rectf r, ld_pointf p)
{
	return p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height;
}

/* Whether other lies wholly within r. */
static inline bool ld_rectf_contains_rect(ld_rectf r, ld_rectf other)
{
	return r.x <= other.x && other.x + other.width <= r.x + r.width && r.y <= other.y &&
	       other.y + other.height <= r.y + r.height;
}

/* Whether a and b share some area; rectangles that only touch do not. */
static inline bool ld_rectf_intersects(ld_rectf a, ld_rectf b)
{
	return a.x < b.x + b.width && a.y < b.y + b.height && a.x + a.width > b.x && a.y + a.height > b.y;
}

/* The area a and b share, or the zero rectangle when they share none. */
static inline ld_rectf ld_rectf_intersect(ld_rectf a, ld_rectf b)
{
	const float a_right = a.x + a.width;
	const float a_bottom = a.y + a.height;
	const float b_right = b.x + b.width;
	const float b_bottom = b.y + b.height;
	const float left = a.x > b.x ? a.x : b.x;
	const float top = a.y > b.y ? a.y : b.y;
	const float right = a_right < b_right ? a_right : b_right;
	const float bottom = a_bottom < b_bottom ? a_bottom : b_bottom;
	ld_rectf r;
	if (right <= left || bottom <= top)
	{
		r.x = 0.0f;
		r.y = 0.0f;
		r.width = 0.0f;
		r.height = 0.0f;
		return r;
	}
	r.x = left;
	r.y = top;
	r.width = right - left;
	r.height = bottom - top;
	return r;
}

#ifdef __cplusplus
}
#endif

#endif

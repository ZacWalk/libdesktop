// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: draw's paints: what fills a shape - one colour, or a linear or radial gradient - and the style a polygon is
// filled and bordered with. A zeroed style is the anti-aliased one: crisp is the flag that is zero by default. Nothing
// here allocates. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_PAINT_H
#define LIBDESKTOP_DRAW_PAINT_H

#include "libdesktop/base.h"
#include "libdesktop/draw/color.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef enum draw_paint_kind
{
	DRAW_PAINT_SOLID = 0,
	DRAW_PAINT_LINEAR = 1,
	DRAW_PAINT_RADIAL = 2
} draw_paint_kind;

enum
{
	DRAW_PAINT_KIND_COUNT = 3
};

// A paint in the target's pixels. A gradient holds its end colours beyond its ends, and a gradient with no length is
// its end colour throughout; colours mix premultiplied, so one fading to transparent keeps its hue.
typedef struct draw_paint
{
	draw_paint_kind kind;
	ld_pointf from;         // linear: the start; radial: the centre
	ld_pointf to;           // linear: the end
	float radius;           // radial: the radius, where the edge colour is reached
	draw_color from_colour; // solid: the colour; linear: at the start; radial: at the centre
	draw_color to_colour;   // linear: at the end; radial: at the edge
} draw_paint;

static inline draw_paint draw_paint_solid(draw_color colour)
{
	draw_paint p;
	p.kind = DRAW_PAINT_SOLID;
	p.from.x = 0.0f;
	p.from.y = 0.0f;
	p.to.x = 0.0f;
	p.to.y = 0.0f;
	p.radius = 0.0f;
	p.from_colour = colour;
	p.to_colour = colour;
	return p;
}

static inline draw_paint draw_paint_linear(ld_pointf from, draw_color from_colour, ld_pointf to, draw_color to_colour)
{
	draw_paint p;
	p.kind = DRAW_PAINT_LINEAR;
	p.from = from;
	p.to = to;
	p.radius = 0.0f;
	p.from_colour = from_colour;
	p.to_colour = to_colour;
	return p;
}

static inline draw_paint draw_paint_radial(ld_pointf centre, float radius, draw_color centre_colour,
                                           draw_color edge_colour)
{
	draw_paint p;
	p.kind = DRAW_PAINT_RADIAL;
	p.from = centre;
	p.to.x = 0.0f;
	p.to.y = 0.0f;
	p.radius = radius;
	p.from_colour = centre_colour;
	p.to_colour = edge_colour;
	return p;
}

// How a polygon is drawn: its fill, then a border centred on its outline, half inside and half outside, mitred at its
// corners or bevelled where a mitre would reach past four times the border's half width.
typedef struct draw_polygon_style
{
	draw_paint fill;
	draw_color border;
	float border_width;
	// Crisp fills the pixels whose centres are inside, so polygons sharing an edge meet with neither gap nor overlap.
	bool crisp;
} draw_polygon_style;

#ifdef __cplusplus
}
#endif

#endif

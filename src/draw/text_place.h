// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: where a resident glyph's quad lands, shared by the quads text makes and the boxes the rasteriser culls by,
// so the two agree to the pixel.

#ifndef LIBDESKTOP_DRAW_TEXT_PLACE_H
#define LIBDESKTOP_DRAW_TEXT_PLACE_H

#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/text.h"

/* A placed glyph stays within this many pixels of the plane's origin, so its box's sums fit an int32. */
#define DRAW_TEXT_PLACE_LIMIT 1073741824.0f

/* v rounded half up, held to the place limit; false when v is not finite. Without the maths library. */
static inline bool draw_text_place_round(const float v, int64_t* out)
{
	int64_t i;
	if (!(v >= -DRAW_TEXT_PLACE_LIMIT && v <= DRAW_TEXT_PLACE_LIMIT))
	{
		if (v - v != 0.0f) /* NaN, or an infinity */
		{
			return false;
		}
		*out = v < 0.0f ? -(int64_t)DRAW_TEXT_PLACE_LIMIT : (int64_t)DRAW_TEXT_PLACE_LIMIT;
		return true;
	}
	i = (int64_t)(v + 0.5f);
	if ((float)i > v + 0.5f)
	{
		--i;
	}
	*out = i;
	return true;
}

static inline int32_t draw_text_place_clamp(const int64_t v)
{
	const int64_t limit = (int64_t)DRAW_TEXT_PLACE_LIMIT;
	return v < -limit ? (int32_t)-limit : v > limit ? (int32_t)limit : (int32_t)v;
}

/* The box a glyph's quad covers: its pen at origin, and the atlas slot's bearings and box. False when its raster is
   empty or its position is not finite, so it draws nothing. */
static inline bool draw_text_place_glyph(const draw_glyph* g, const draw_atlas_slot* slot, const ld_point origin,
                                         ld_rect* out)
{
	const int32_t w = slot->rect.right - slot->rect.left;
	const int32_t h = slot->rect.bottom - slot->rect.top;
	int64_t x;
	int64_t y;
	if (w <= 0 || h <= 0 || !draw_text_place_round(g->x + (float)slot->left, &x) || !draw_text_place_round(g->y, &y))
	{
		return false;
	}
	out->left = draw_text_place_clamp((int64_t)origin.x + x);
	out->top = draw_text_place_clamp((int64_t)origin.y + y - slot->top);
	out->right = out->left + w;
	out->bottom = out->top + h;
	return true;
}

#endif

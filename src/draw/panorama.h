// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the rasteriser takes from panoramas: a picture's area-reduced levels, and the projection painted
// through a camera.

#ifndef LIBDESKTOP_DRAW_PANORAMA_INTERNAL_H
#define LIBDESKTOP_DRAW_PANORAMA_INTERNAL_H

#include "canvas.h"

#include "libdesktop/draw/panorama.h"

enum
{
	DRAW_PANORAMA_LEVELS = 31
};

/* A picture and its reductions, each half the last on each side, down to 64 by 32. */
typedef struct draw_panorama_levels
{
	dd_image_view views[DRAW_PANORAMA_LEVELS];
	size_t count;
} draw_panorama_levels;

/* Whether a view can be projected: an upright packed or wide picture with consistent rows. */
dd_status draw_panorama_view_ok(dd_image_view view);

/* The levels of source, an upright packed or wide picture: the source itself, then each reduction in pixels from
   pixels; scratch holds the reductions' weights, and pixels and scratch may be one arena. DD_NO_MEMORY when either
   refuses. */
dd_status draw_panorama_prepare(dd_image_view source, dd_arena* pixels, dd_arena* scratch, draw_panorama_levels* out);

/* The levels a source holds: its picture, then each reduction. */
const draw_panorama_levels* draw_panorama_source_levels(const draw_panorama_source* source);

/* Paints the projection op describes, through the camera in params, from levels, within the painter's clip. */
void draw_panorama_paint(const draw_painter* painter, const draw_panorama_levels* levels, const draw_panorama_op* op,
                         const draw_panorama_params* params);

#endif

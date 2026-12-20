// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what a backend that draws a list itself - Direct3D 11 on Windows - needs to draw it as the rasteriser does:
// where each layer's group lands and what of it to render, the matrix a planar texture converts with, a raised bar's
// shadow, and whether a panorama's camera can be drawn. A backend that cannot draw a command as the rasteriser does
// draws the frame with draw_raster instead. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_REPLAY_H
#define LIBDESKTOP_DRAW_REPLAY_H

#include "libdesktop/base.h"
#include "libdesktop/draw/atlas.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/textures.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Layers --------------------------------------------------------------------------------------------------- */

/* Where a layer's group is rendered and composited. push is the layer's LAYER_PUSH in the list and depth its nesting,
   zero for a layer on the frame. dst is where the composite lands, in its parent's coordinates: the frame's, or the
   buffer of the layer it lies in. buffer is the part of the layer's own coordinates its group renders, with margins for
   the sampler, empty for a layer the frame does not need; src is the layer's bounds within that buffer, what the
   composite samples. */
typedef struct draw_layer_placement
{
	size_t push;
	uint32_t depth;
	ld_rect dst;
	ld_rect buffer;
	ld_rect src;
} draw_layer_placement;

typedef struct draw_layer_placement_view
{
	const draw_layer_placement* p;
	size_t len;
} draw_layer_placement_view;

/* The placement of each of the list's layers, in push order, for a frame of damage, into scratch, where they live until
   the caller restores it. The list's text must have been resolved into atlas this frame, which is read only; textures
   may be null. DD_NO_MEMORY when scratch refuses them. */
dd_status draw_layers_plan(const draw_list* list, const draw_textures* textures, draw_atlas* atlas, ld_rect damage,
                           dd_arena* scratch, draw_layer_placement_view* out);

/* ---- Planar textures ------------------------------------------------------------------------------------------ */

/* How a planar texture's samples become RGB: each of rgb's rows is red, green and blue in turn, the luma, Cb and Cr
   weights and an offset, applied to samples from 0 to 1 (a P010 sample read as a 16-bit unorm, which the weights
   correct for). chroma_x and chroma_y are where its chroma lies against its luma, in chroma samples: 0.5 to the left
   or up, -0.5 down, 0 for centred. */
typedef struct draw_yuv_params
{
	float rgb[3][4];
	float chroma_x;
	float chroma_y;
	float pad[2];
} draw_yuv_params;

/* The parameters of an NV12 or P010 picture: its matrix (the default is BT.601), its range and its siting. */
draw_yuv_params draw_yuv_params_of(const dd_image_view* view);

/* ---- Raised bars ---------------------------------------------------------------------------------------------- */

enum
{
	DRAW_BAR_SOFTWARE_SHADOW = 8, /* the width of the soft shadow the rasteriser casts around a bar */
	DRAW_BAR_GLASS_SHADOW = 11    /* how far a GPU's glass shadow may reach past a bar */
};

/* A bar's rect grown by reach on every side, held to the int32 range: the pixels its shadow may touch. */
static inline ld_rect draw_bar_shadow_bounds(ld_rect r, int32_t reach)
{
	r.left = r.left < INT32_MIN + reach ? INT32_MIN : r.left - reach;
	r.top = r.top < INT32_MIN + reach ? INT32_MIN : r.top - reach;
	r.right = r.right > INT32_MAX - reach ? INT32_MAX : r.right + reach;
	r.bottom = r.bottom > INT32_MAX - reach ? INT32_MAX : r.bottom + reach;
	return r;
}

/* A bar's colour at its centre: each channel moved a tenth of the way towards mid-grey. */
static inline draw_color draw_bar_emphasized(draw_color colour)
{
	colour.r = (colour.r - 0.5f) * 0.9f + 0.5f;
	colour.g = (colour.g - 0.5f) * 0.9f + 0.5f;
	colour.b = (colour.b - 0.5f) * 0.9f + 0.5f;
	return colour;
}

/* ---- Panoramas ------------------------------------------------------------------------------------------------ */

/* Whether a camera can be drawn: every value finite, and the field of view, aspect and scales above zero. */
bool draw_panorama_camera_valid(const draw_panorama_params* camera);

#ifdef __cplusplus
}
#endif

#endif

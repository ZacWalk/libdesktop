// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: colour grading: a picture's tone curve and colour controls, and the per-pixel arithmetic a texture takes
// through a transform. The curve is read in place of the identity wherever has_color_changes is set. Nothing here
// allocates: a grade and a transform are fixed records the caller holds. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_GRADE_H
#define LIBDESKTOP_DRAW_GRADE_H

#include "libdesktop/base.h"
#include "libdesktop/draw/surface.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DRAW_TRANSFORM_CURVE_LEN = 0x100,
	DRAW_GRADE_CURVE_LEN = 0x1000
};

/* A texture's transform as a backend applies it: a perspective, and the colour changes the tone curve and gains make.
   The curve holds the tone at i / (curve length - 1) and is read between entries. A transform with no changes draws
   the texture as it is; a zeroed one is not an identity, so start from draw_transform_identity. */
typedef struct draw_transform
{
	float curve[DRAW_TRANSFORM_CURVE_LEN];
	float perspective_horizontal;
	float perspective_vertical;
	float saturation;
	float vibrance;
	float red_gain;
	float green_gain;
	float blue_gain;
	bool has_perspective;
	bool has_color_changes;
} draw_transform;

static inline void draw_transform_identity(draw_transform* t)
{
	int32_t i;
	for (i = 0; i < DRAW_TRANSFORM_CURVE_LEN; ++i)
	{
		t->curve[i] = (float)i / (float)(DRAW_TRANSFORM_CURVE_LEN - 1);
	}
	t->perspective_horizontal = 0.0f;
	t->perspective_vertical = 0.0f;
	t->saturation = 1.0f;
	t->vibrance = 0.0f;
	t->red_gain = 1.0f;
	t->green_gain = 1.0f;
	t->blue_gain = 1.0f;
	t->has_perspective = false;
	t->has_color_changes = false;
}

static inline bool draw_transform_has_changes(const draw_transform* t)
{
	return t->has_perspective || t->has_color_changes;
}

/* A picture's colour controls: the tone curve on luma and the gains, saturation and vibrance. Zero is not an identity
   either; start from draw_grade_identity. */
typedef struct draw_grade
{
	double curve[DRAW_GRADE_CURVE_LEN];
	double saturation;
	double vibrance;
	double red_gain;
	double green_gain;
	double blue_gain;
} draw_grade;

/* Leaves a picture alone. */
void draw_grade_identity(draw_grade* g);

/* Sets the controls, each from -1 to 1 with 0 leaving the picture alone; values past that range are held to it. */
void draw_grade_set(draw_grade* g, double vibrance, double saturation, double darks, double midtones, double lights,
                    double contrast, double brightness, double temperature, double tint);

/* The transform that applies g to a texture: its curve sampled at draw_transform's resolution, and its gains,
   saturation and vibrance. It sets has_color_changes and leaves the perspective as it was. */
void draw_grade_transform(const draw_grade* g, draw_transform* t);

/* The tone curve at x, from 0 to 1, as draw_grade_apply reads it. */
double draw_grade_tone(const draw_grade* g, double x);

/* Grades src, a packed or wide picture, into dst, which is src's size and format; the fourth channel is unchanged. dst
   may be src itself. DD_INVALID_ARGUMENT for a planar or grey picture, an empty one, or a dst of another size or
   format. */
dd_status draw_grade_apply(const draw_grade* g, dd_image_view src, dd_image_slice dst);

/* One pixel's grade on gamma-encoded RGB, each channel from 0 to 1, in place: white balance gains, the tone curve on
   BT.709 luma with every channel scaled by the same ratio, saturation and vibrance about that luma, and a fit into the
   cube that desaturates towards the luma. The float form reads a transform, the double form a grade; the arithmetic is
   the same. */
void draw_grade_pixel(float* r, float* g, float* b, const draw_transform* t);
void draw_grade_pixel_d(double* r, double* g, double* b, const draw_grade* grade);

#ifdef __cplusplus
}
#endif

#endif

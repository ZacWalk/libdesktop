// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: draw's colour: straight-alpha RGBA as floats, with the helpers that build, convert and mix it. Floats, so a
// fractional alpha, a fade or a gradient's end is exact and the rasteriser blends what was asked. Nothing here
// allocates. C17 that also compiles as C++.

#ifndef LIBDESKTOP_DRAW_COLOR_H
#define LIBDESKTOP_DRAW_COLOR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* Each channel from 0 to 1, straight alpha. */
typedef struct draw_color
{
	float r;
	float g;
	float b;
	float a;
} draw_color;

/* Channels from 0 to 255, each held to that range: each channel is its byte over 255. */
static inline draw_color draw_color_rgba8(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
	draw_color c;
	c.r = (float)(r > 255u ? 255u : r) / 255.0f;
	c.g = (float)(g > 255u ? 255u : g) / 255.0f;
	c.b = (float)(b > 255u ? 255u : b) / 255.0f;
	c.a = (float)(a > 255u ? 255u : a) / 255.0f;
	return c;
}

/* A colour packed as 0xAABBGGRR, red in the low byte. */
static inline draw_color draw_color_from_color32(uint32_t aabbggrr)
{
	return draw_color_rgba8(aabbggrr & 0xffu, (aabbggrr >> 8) & 0xffu, (aabbggrr >> 16) & 0xffu, aabbggrr >> 24);
}

/* A channel as a byte: truncated, and held to 0 to 255; a NaN is 0. */
static inline uint32_t draw_color_channel8(float f)
{
	const float v = f * 255.0f;
	if (!(v > 0.0f))
	{
		return 0;
	}
	if (v >= 255.0f)
	{
		return 255;
	}
	return (uint32_t)v;
}

/* The colour packed as 0xAABBGGRR, red in the low byte, each channel truncated as draw_color_channel8 does. */
static inline uint32_t draw_color_to_color32(draw_color c)
{
	return draw_color_channel8(c.r) | draw_color_channel8(c.g) << 8 | draw_color_channel8(c.b) << 16 |
	       draw_color_channel8(c.a) << 24;
}

static inline draw_color draw_color_with_alpha(draw_color c, float a)
{
	c.a = a;
	return c;
}

/* Each channel mixed linearly, t from 0 to 1 and beyond; the alpha mixes with the rest. */
static inline draw_color draw_color_lerp(draw_color from, draw_color to, float t)
{
	draw_color c;
	c.r = from.r + (to.r - from.r) * t;
	c.g = from.g + (to.g - from.g) * t;
	c.b = from.b + (to.b - from.b) * t;
	c.a = from.a + (to.a - from.a) * t;
	return c;
}

/* A packed colour darkened or lightened: each red, green and blue byte moves toward black or white by fraction of
   itself and is truncated back to a byte. The alpha is not moved, but takes the same float round trip. A draw_color
   darkens or lightens through its packed colour. */
uint32_t draw_color32_darken(uint32_t aabbggrr, float fraction);
uint32_t draw_color32_lighten(uint32_t aabbggrr, float fraction);
draw_color draw_color_darken(draw_color c, float fraction);
draw_color draw_color_lighten(draw_color c, float fraction);

/* A channel from 0 to 1 as a byte, rounded to the nearest and held to the range; a NaN is 0. */
static inline uint8_t draw_to_byte(float f)
{
	const float v = f * 255.0f + 0.5f;
	if (!(v >= 1.0f))
	{
		return 0;
	}
	if (v >= 255.0f)
	{
		return 255;
	}
	return (uint8_t)v;
}

#ifdef __cplusplus
}
#endif

#endif

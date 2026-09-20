// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "libdesktop/draw/color.h"

// The levels go to bytes through draw_color_channel8, which truncates them.
static uint32_t draw_color32_pack(const float r, const float g, const float b, const float a)
{
	return draw_color_channel8(r) | draw_color_channel8(g) << 8 | draw_color_channel8(b) << 16 |
	       draw_color_channel8(a) << 24;
}

uint32_t draw_color32_darken(const uint32_t aabbggrr, const float fraction)
{
	const float rr = (float)(aabbggrr & 0xffu) / 255.0f;
	const float gg = (float)((aabbggrr >> 8) & 0xffu) / 255.0f;
	const float bb = (float)((aabbggrr >> 16) & 0xffu) / 255.0f;
	const float aa = (float)(aabbggrr >> 24) / 255.0f;
	return draw_color32_pack(rr - rr * fraction, gg - gg * fraction, bb - bb * fraction, aa);
}

uint32_t draw_color32_lighten(const uint32_t aabbggrr, const float fraction)
{
	const float rr = (float)(aabbggrr & 0xffu) / 255.0f;
	const float gg = (float)((aabbggrr >> 8) & 0xffu) / 255.0f;
	const float bb = (float)((aabbggrr >> 16) & 0xffu) / 255.0f;
	const float aa = (float)(aabbggrr >> 24) / 255.0f;
	return draw_color32_pack(rr + rr * fraction, gg + gg * fraction, bb + bb * fraction, aa);
}

draw_color draw_color_darken(const draw_color c, const float fraction)
{
	return draw_color_from_color32(draw_color32_darken(draw_color_to_color32(c), fraction));
}

draw_color draw_color_lighten(const draw_color c, const float fraction)
{
	return draw_color_from_color32(draw_color32_lighten(draw_color_to_color32(c), fraction));
}

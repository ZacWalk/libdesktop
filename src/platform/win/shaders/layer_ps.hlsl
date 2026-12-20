// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "common.hlsli"

Texture2D<float4> layer_tex : register(t0);

float4 straight_texel(int2 at)
{
	const float4 pixel = layer_tex.Load(int3(at, 0));
	return float4(pixel.a > 0.0f ? saturate(pixel.rgb / pixel.a) : 0.0f, pixel.a);
}

float4 cubic_weights(float f)
{
	return float4(f * (-0.5f + f * (1.0f - 0.5f * f)),
	              1.0f + f * f * (1.5f * f - 2.5f),
	              f * (0.5f + f * (2.0f - 1.5f * f)),
	              f * f * (-0.5f + 0.5f * f));
}

float4 main(PS_INPUT input) : SV_Target
{
	const float mode = input.tex_size.x;
	if (mode < 0.0f) return input.c; // a clear replaces the group's premultiplied pixel

	// Blending into a transparent target stores premultiplied pixels. Match the CPU's straight-alpha filtering,
	// then let the ordinary blend state multiply by the resulting alpha (and the group's opacity) once.
	float4 pixel;
	if (mode == 0.0f)
	{
		pixel = straight_texel(int2(floor(input.uv)));
	}
	else
	{
		const float2 pos = input.uv - 0.5f;
		const int2 at = int2(floor(pos));
		const float2 f = frac(pos);
		if (mode == 1.0f)
		{
			pixel = lerp(lerp(straight_texel(at), straight_texel(at + int2(1, 0)), f.x),
			             lerp(straight_texel(at + int2(0, 1)), straight_texel(at + 1), f.x), f.y);
		}
		else
		{
			const float4 wx = cubic_weights(f.x);
			const float4 wy = cubic_weights(f.y);
			pixel = 0.0f;
			[unroll] for (int y = 0; y < 4; ++y)
			{
				[unroll] for (int x = 0; x < 4; ++x)
					pixel += straight_texel(at + int2(x - 1, y - 1)) * (wx[x] * wy[y]);
			}
		}
	}
	pixel = saturate(pixel);
	pixel.a *= input.c.a;
	return pixel;
}

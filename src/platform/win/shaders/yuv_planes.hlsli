// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#include "common.hlsli"

Texture2D<float4> luma : register(t0);
Texture2D<float4> chroma : register(t1);
SamplerState chroma_sampler : register(s1);

cbuffer yuv_params : register(b0)
{
	row_major float3x4 yuv_to_rgb;
	float4 chroma_shift;
};

float4 main(PS_INPUT input) : SV_Target
{
	const float2 dx = ddx(input.uv);
	const float2 dy = ddy(input.uv);
	const float2 size = input.tex_size;
#ifdef USE_BICUBIC
	const float y = beyond_bicubic(size, dx, dy)
	                    ? sample_footprint(luma, tex_sampler, input.uv, size, dx, dy).x
	                    : sample_texture_catmull_rom(luma, tex_sampler, input.uv, size).x;
#else
	const float y = sample_footprint(luma, tex_sampler, input.uv, size, dx, dy).x;
#endif
	uint cw, ch;
	chroma.GetDimensions(cw, ch);
	const float2 chroma_size = float2(cw, ch);
	// Chroma's last sample may cover just one pixel when the luma dimension is odd.
	const float2 luma_to_chroma = size / (2.0f * chroma_size);
	const float2 uv = input.uv * luma_to_chroma + chroma_shift.xy / (2.0f * chroma_size);
	const float2 cbcr = sample_footprint(chroma, chroma_sampler, uv, chroma_size, dx * luma_to_chroma,
	                                    dy * luma_to_chroma).xy;
	const float3 rgb = saturate(mul(yuv_to_rgb, float4(y, cbcr, 1.0f)));
	return dither_color(float4(rgb, input.c.a), input.pos.xy);
}

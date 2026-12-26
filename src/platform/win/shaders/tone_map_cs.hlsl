// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

Texture2D<float> luma : register(t0);
Texture2D<float2> chroma : register(t1);
Texture2D<float> cr : register(t2);
Texture3D<float4> cube : register(t3);
SamplerState linear_clamp : register(s0);
RWTexture2D<unorm float4> result : register(u0);

cbuffer params : register(b0)
{
	row_major float3x4 yuv_to_rgb;
	float2 shift;
	float layout; // -1: decoder to RGBA, 0: interleaved to BGRX, 1: separate to BGRX
	float side;
};

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	uint w, h;
	result.GetDimensions(w, h);
	if (id.x >= w || id.y >= h)
		return;
	// The decoder pads each plane. Clamp bilinear taps to the last visible chroma sample.
	const float2 last = float2((w + 1) / 2, (h + 1) / 2) - 0.5f;
	chroma.GetDimensions(w, h);
	const float2 uv = min((float2(id.xy) + 0.5f + shift) * 0.5f, last) / float2(w, h);
	float2 cbcr = chroma.SampleLevel(linear_clamp, uv, 0);
	if (layout > 0)
		cbcr.y = cr.SampleLevel(linear_clamp, uv, 0);
	const float3 rgb = saturate(mul(yuv_to_rgb, float4(luma[id.xy], cbcr, 1)));
	float3 mapped = rgb;
	if (side > 0)
		mapped = cube.SampleLevel(linear_clamp, (rgb * (side - 1) + 0.5f) / side, 0).rgb;
	const float3 rounded = floor(mapped * 255 + 0.5f) / 255;
	result[id.xy] = float4(layout < 0 ? rounded : rounded.bgr, 1);
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Fast RGB pixel shader for plain draws with no perspective or colour grading,
// and either 1:1/magnified scale or a hardware mipmap chain (single hardware sample per pixel).

#include "common.hlsli"

Texture2D tx : register(t0);

float4 main(PS_INPUT input) : SV_Target
{
	return dither_inexact(tx.Sample(tex_sampler, input.uv) * input.c, input.pos.xy);
}

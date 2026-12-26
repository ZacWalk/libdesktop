// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the kernels a frame draws with: the solid colours the blends take, and the choice of the set the cpu bits
// allow among those this build has.

#include "../kernels.h"

static float draw_solid_clamp(float f)
{
	if (!(f > 0.0f))
	{
		return 0.0f;
	}
	return f >= 1.0f ? 1.0f : f;
}

static uint32_t draw_solid_byte(float f)
{
	return (uint32_t)(draw_solid_clamp(f) * 255.0f + 0.5f);
}

static int16_t draw_solid_q6(float f)
{
	return (int16_t)(draw_solid_clamp(f) * 255.0f * 64.0f + 0.5f);
}

draw_solid draw_solid_make(float r, float g, float b, float a)
{
	draw_solid s;
	s.pixel = draw_solid_byte(b) | draw_solid_byte(g) << 8 | draw_solid_byte(r) << 16 | 0xff000000u;
	s.b6 = draw_solid_q6(b);
	s.g6 = draw_solid_q6(g);
	s.r6 = draw_solid_q6(r);
	s.alpha = (uint16_t)draw_to_alpha(a);
	return s;
}

// The set when the processor runs it and the build has it, else null.
static const draw_kernels* draw_kernels_if(uint32_t cpu, uint32_t bit, const draw_kernels* set)
{
	return (cpu & bit) != 0 ? set : NULL;
}

const draw_kernels* draw_kernels_select(uint32_t cpu, draw_kernels_level level)
{
	const draw_kernels* avx2 = draw_kernels_if(cpu, DRAW_CPU_AVX2, draw_kernels_avx2());
	const draw_kernels* sse2 = draw_kernels_if(cpu, DRAW_CPU_SSE2, draw_kernels_sse2());
	const draw_kernels* neon = draw_kernels_if(cpu, DRAW_CPU_NEON, draw_kernels_neon());
	const draw_kernels* chosen = NULL;
	switch (level)
	{
	case DRAW_KERNELS_SSE2: chosen = sse2; break;
	case DRAW_KERNELS_AVX2: chosen = avx2; break;
	case DRAW_KERNELS_NEON: chosen = neon; break;
	case DRAW_KERNELS_BEST: chosen = avx2 != NULL ? avx2 : (sse2 != NULL ? sse2 : neon); break;
	case DRAW_KERNELS_PLAIN: chosen = NULL; break;
	}
	return chosen != NULL ? chosen : draw_kernels_plain();
}

const draw_kernels* draw_kernels_baseline(void)
{
	if (draw_kernels_sse2() != NULL)
	{
		return draw_kernels_sse2();
	}
	return draw_kernels_neon() != NULL ? draw_kernels_neon() : draw_kernels_plain();
}

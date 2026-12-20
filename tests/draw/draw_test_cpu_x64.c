// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the processor's features on x64, for the kernel suites: a fenced file, which CMake builds for x64 alone.
// SSE2 is the baseline; AVX2 is reported where CPUID has it and the operating system saves the upper halves of the
// registers it needs.

#include "draw_tests.h"

#if defined(_MSC_VER)
#include <immintrin.h>
#include <intrin.h>
#endif

uint32_t draw_test_cpu(void)
{
	uint32_t bits = DRAW_CPU_SSE2;
#if defined(_MSC_VER)
	int regs[4];
	__cpuid(regs, 1);
	const bool osxsave = (regs[2] & (1 << 27)) != 0;
	const bool avx = (regs[2] & (1 << 28)) != 0;
	if (osxsave && avx && (_xgetbv(0) & 6) == 6)
	{
		__cpuidex(regs, 7, 0);
		if ((regs[1] & (1 << 5)) != 0)
		{
			bits |= DRAW_CPU_AVX2;
		}
	}
#else
	__builtin_cpu_init();
	if (__builtin_cpu_supports("avx2"))
	{
		bits |= DRAW_CPU_AVX2;
	}
#endif
	return bits;
}

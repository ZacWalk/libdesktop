// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the processor's features as Windows and the CPU report them - CPUID for x86-64, the processor feature query for
// Arm - and the number of logical processors.

#include "sys_win.h"

#include "libdesktop/sys/cpu.h"

#if defined(_M_X64) || defined(_M_IX86)
#include <intrin.h>
#endif

uint32_t sys_cpu_features(void)
{
#if defined(_M_X64) || defined(_M_IX86)
	int regs[4];
	uint32_t features = 0;

	__cpuid(regs, 0);
	const int max_leaf = regs[0];

	__cpuid(regs, 1);
	const uint32_t leaf1_ecx = (uint32_t)regs[2];
	const uint32_t leaf1_edx = (uint32_t)regs[3];
	if (leaf1_edx & (1u << 26))
	{
		features |= SYS_CPU_SSE2;
	}
	if (leaf1_ecx & (1u << 9))
	{
		features |= SYS_CPU_SSSE3;
	}
	if (leaf1_ecx & (1u << 19))
	{
		features |= SYS_CPU_SSE41;
	}
	if (leaf1_ecx & (1u << 20))
	{
		features |= SYS_CPU_CRC32;
	}

	// The wider registers are usable only when the processor has them and the operating system saves them.
	const bool osxsave = (leaf1_ecx & (1u << 27)) != 0;
	const bool avx_bit = (leaf1_ecx & (1u << 28)) != 0;
	const uint64_t xcr0 = osxsave ? (uint64_t)_xgetbv(0) : 0;
	const bool avx_saved = osxsave && (xcr0 & 0x6) == 0x6;
	const bool avx512_saved = avx_saved && (xcr0 & 0xe0) == 0xe0;
	if (avx_bit && avx_saved)
	{
		features |= SYS_CPU_AVX;
		if (leaf1_ecx & (1u << 12))
		{
			features |= SYS_CPU_FMA;
		}
		if (leaf1_ecx & (1u << 29))
		{
			features |= SYS_CPU_F16C;
		}
	}

	if (max_leaf >= 7)
	{
		__cpuidex(regs, 7, 0);
		const uint32_t leaf7_ebx = (uint32_t)regs[1];
		if (avx_bit && avx_saved && (leaf7_ebx & (1u << 5)))
		{
			features |= SYS_CPU_AVX2;
		}
		if (leaf7_ebx & (1u << 8))
		{
			features |= SYS_CPU_BMI2;
		}
		if (avx512_saved && (leaf7_ebx & (1u << 16)))
		{
			features |= SYS_CPU_AVX512F;
		}
	}
	return features;
#elif defined(_M_ARM64)
	uint32_t features = 0;
	if (IsProcessorFeaturePresent(PF_ARM_NEON_INSTRUCTIONS_AVAILABLE))
	{
		features |= SYS_CPU_NEON;
	}
	if (IsProcessorFeaturePresent(PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE))
	{
		features |= SYS_CPU_CRC32;
	}
	return features;
#else
	return 0;
#endif
}

bool sys_cpu_has(const uint32_t feature)
{
	return (sys_cpu_features() & feature) != 0;
}

uint32_t sys_cpu_count(void)
{
	const uint32_t count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
	return count != 0 ? count : 1;
}

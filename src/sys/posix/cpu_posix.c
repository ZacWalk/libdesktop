// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the processor's features as POSIX systems meet them - CPUID and XGETBV on x86, the same rules Windows applies
// for the wide registers, and the seams' Arm features beyond the ones AArch64 always has - and the logical processor count.

#include "sys_posix.h"

#include "seams.h"

#include "libdesktop/sys/cpu.h"

#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>

static uint64_t sys_posix_xgetbv(void)
{
	uint32_t low = 0;
	uint32_t high = 0;
	__asm__ __volatile__("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
	return ((uint64_t)high << 32) | low;
}

static uint32_t sys_posix_x86_features(void)
{
	uint32_t a = 0;
	uint32_t b = 0;
	uint32_t c = 0;
	uint32_t d = 0;
	uint32_t features = 0;
	const uint32_t max_leaf = __get_cpuid_max(0, NULL);
	if (max_leaf < 1)
	{
		return 0;
	}

	__cpuid(1, a, b, c, d);
	if (d & (1u << 26))
	{
		features |= SYS_CPU_SSE2;
	}
	if (c & (1u << 9))
	{
		features |= SYS_CPU_SSSE3;
	}
	if (c & (1u << 19))
	{
		features |= SYS_CPU_SSE41;
	}
	if (c & (1u << 20))
	{
		features |= SYS_CPU_CRC32;
	}

	// The wider registers are usable only when the processor has them and the operating system saves them.
	const bool osxsave = (c & (1u << 27)) != 0;
	const bool avx_bit = (c & (1u << 28)) != 0;
	const uint64_t xcr0 = osxsave ? sys_posix_xgetbv() : 0;
	const bool avx_saved = osxsave && (xcr0 & 0x6) == 0x6;
	const bool avx512_saved = avx_saved && (xcr0 & 0xe0) == 0xe0;
	if (avx_bit && avx_saved)
	{
		features |= SYS_CPU_AVX;
		if (c & (1u << 12))
		{
			features |= SYS_CPU_FMA;
		}
		if (c & (1u << 29))
		{
			features |= SYS_CPU_F16C;
		}
	}

	if (max_leaf >= 7)
	{
		__cpuid_count(7, 0, a, b, c, d);
		if (avx_bit && avx_saved && (b & (1u << 5)))
		{
			features |= SYS_CPU_AVX2;
		}
		if (b & (1u << 8))
		{
			features |= SYS_CPU_BMI2;
		}
		if (avx512_saved && (b & (1u << 16)))
		{
			features |= SYS_CPU_AVX512F;
		}
	}
	return features;
}
#endif

uint32_t sys_cpu_features(void)
{
#if defined(__x86_64__) || defined(__i386__)
	return sys_posix_x86_features();
#elif defined(__aarch64__)
	return SYS_CPU_NEON | sys_posix_arm_features();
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
	const long count = sysconf(_SC_NPROCESSORS_ONLN);
	return count > 0 && count <= INT32_MAX ? (uint32_t)count : 1;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the processor - the instruction-set features the code may select at run time, and how many logical processors
// there are.

#ifndef LIBDESKTOP_SYS_CPU_H
#define LIBDESKTOP_SYS_CPU_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Features, combined with |. A feature is set only when the processor has it and, where the feature needs saved
// registers (AVX and what follows it), the operating system saves them too.
typedef enum sys_cpu_feature
{
	SYS_CPU_SSE2 = 1u << 0,
	SYS_CPU_SSSE3 = 1u << 1,
	SYS_CPU_SSE41 = 1u << 2,
	SYS_CPU_AVX = 1u << 3,
	SYS_CPU_AVX2 = 1u << 4,
	SYS_CPU_FMA = 1u << 5,
	SYS_CPU_F16C = 1u << 6,
	SYS_CPU_BMI2 = 1u << 7,
	SYS_CPU_AVX512F = 1u << 8,
	SYS_CPU_NEON = 1u << 9,
	// The CRC-32 instruction: SSE4.2's on x86, the CRC32 extension on Arm.
	SYS_CPU_CRC32 = 1u << 10,
} sys_cpu_feature;

// The features the processor and the operating system both provide, as the bits above.
uint32_t sys_cpu_features(void);

// Whether one feature is among sys_cpu_features().
bool sys_cpu_has(uint32_t feature);

// The number of logical processors the system runs threads on, at least 1.
uint32_t sys_cpu_count(void);

#ifdef __cplusplus
}
#endif

#endif

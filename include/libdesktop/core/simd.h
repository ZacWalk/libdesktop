// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: CRC-32C through the SSE4.2 or ARM CRC instructions where the processor has them,
// and the portable slice-by-4 loop where it does not.

#pragma once

#include <array>
#include <bit>
#include "libdesktop/core/util.h"

// Include proper SIMD intrinsics headers
#if defined(COMPILE_SIMD_INTRINSIC)
#include <emmintrin.h> // For SSE2 intrinsics
#include <nmmintrin.h> // For CRC32 intrinsics
#endif

// crc32 is SSE4.2, which is above the x86-64 baseline, and the caller reaches it only after a
// runtime check. MSVC emits any intrinsic on request; GCC and Clang want the function that uses
// one to say so.
#if defined(COMPILE_SIMD_INTRINSIC) && !defined(_MSC_VER)
#define DF_TARGET_SSE42 __attribute__((target("sse4.2")))
#define DF_TARGET_SSSE3 __attribute__((target("ssse3")))
#else
#define DF_TARGET_SSE42
#define DF_TARGET_SSSE3
#endif

#if defined(COMPILE_ARM_INTRINSIC)
#if defined(_MSC_VER)
#include <intrin.h> // For ARM64 CRC intrinsics on MSVC
#else
#include <arm_acle.h> // For ARM CRC intrinsics
#endif
#endif

///////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////

/* CRC-32C (iSCSI) polynomial in reversed bit order. */
static constexpr uint32_t CRCPOLY = 0x82f63b78;
static constexpr uint32_t CRCINIT = 0xFFFFFFFF;

inline std::array<std::array<uint32_t, 256>, 4> create_crc32_precalc()
{
	std::array<std::array<uint32_t, 256>, 4> result;

	for (auto i = 0u; i <= 0xFF; i++)
	{
		uint32_t x = i;

		for (uint32_t j = 0; j < 8; j++) x = (x >> 1) ^ (CRCPOLY & -static_cast<int32_t>(x & 1));

		result[0][i] = x;
	}

	for (auto i = 0u; i <= 0xFF; i++)
	{
		uint32_t c = result[0][i];

		for (auto j = 1u; j < 4; j++)
		{
			c = result[0][c & 0xFF] ^ c >> 8;
			result[j][i] = c;
		}
	}

	return result;
}

inline uint32_t calc_crc32c_c(uint32_t crc, const void* data, const size_t len)
{
	static const auto crc_precalc = create_crc32_precalc();

	const auto* p = static_cast<const uint8_t*>(data);
	const auto* const end = p + len;

	// Align only to the width the slice-by-4 loop reads; over-aligning pushes short
	// strings entirely through the byte loop.
	while (p < end && std::bit_cast<uintptr_t>(p) & 0x03)
	{
		crc = crc_precalc[0][(crc ^ *p++) & 0xFF] ^ crc >> 8;
	}

	while (static_cast<size_t>(end - p) >= sizeof(uint32_t))
	{
		crc ^= *std::bit_cast<const uint32_t*>(p);
		crc = crc_precalc[3][crc & 0xFF] ^ crc_precalc[2][crc >> 8 & 0xFF] ^ crc_precalc[1][crc >> 16 & 0xFF] ^
		      crc_precalc[0][crc >> 24 & 0xFF];

		p += sizeof(uint32_t);
	}

	while (p < end)
	{
		crc = crc_precalc[0][(crc ^ *p++) & 0xFF] ^ crc >> 8;
	}

	return crc;
}

DF_TARGET_SSE42 inline uint32_t calc_crc32c_x86(uint32_t crc, const void* data, const size_t len)
{
#if defined(COMPILE_SIMD_INTRINSIC)
	const auto* p = static_cast<const uint8_t*>(data);
	const auto* const end = p + len;

	// Align to an 8-byte boundary so the wide loop below reads aligned words.
	while (p < end && (std::bit_cast<uintptr_t>(p) & 0x07))
	{
		crc = _mm_crc32_u8(crc, *p++);
	}

#if defined(_M_X64) || defined(__x86_64__)
	// _mm_crc32_u64 consumes 8 bytes per instruction (64-bit targets only),
	// roughly doubling throughput versus the 32-bit path on large buffers.
	uint64_t crc64 = crc;

	while (static_cast<size_t>(end - p) >= sizeof(uint64_t))
	{
		crc64 = _mm_crc32_u64(crc64, *std::bit_cast<const uint64_t*>(p));
		p += sizeof(uint64_t);
	}

	crc = static_cast<uint32_t>(crc64);
#endif

	while (static_cast<size_t>(end - p) >= sizeof(uint32_t))
	{
		crc = _mm_crc32_u32(crc, *std::bit_cast<const uint32_t*>(p));
		p += sizeof(uint32_t);
	}

	while (p < end)
	{
		crc = _mm_crc32_u8(crc, *p++);
	}

	return crc;
#else
	// Fallback to software implementation when SIMD not available
	// Mark parameters as used to avoid warnings
	(void)crc;
	(void)data;
	(void)len;
	return calc_crc32c_c(crc, data, len);
#endif
}

inline uint32_t calc_crc32c_arm(uint32_t crc, const void* data, const size_t len)
{
#if defined(COMPILE_ARM_INTRINSIC)
	const auto* p = static_cast<const uint8_t*>(data);
	const auto* const end = p + len;

	// Align to an 8-byte boundary so the wide loop below reads aligned words.
	while (p < end && (std::bit_cast<uintptr_t>(p) & 0x07))
	{
		crc = __crc32cb(crc, *p++);
	}

	// __crc32cd consumes 8 bytes per instruction, roughly doubling throughput
	// versus the 32-bit path on large buffers.
	while (static_cast<size_t>(end - p) >= sizeof(uint64_t))
	{
		crc = __crc32cd(crc, *std::bit_cast<const uint64_t*>(p));
		p += sizeof(uint64_t);
	}

	while (static_cast<size_t>(end - p) >= sizeof(uint32_t))
	{
		crc = __crc32cw(crc, *std::bit_cast<const uint32_t*>(p));
		p += sizeof(uint32_t);
	}

	while (p < end)
	{
		crc = __crc32cb(crc, *p++);
	}

	return crc;
#else
	// Fallback to software implementation when ARM intrinsics not available
	// Mark parameters as used to avoid warnings
	(void)crc;
	(void)data;
	(void)len;
	return calc_crc32c_c(crc, data, len);
#endif
}

///////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////

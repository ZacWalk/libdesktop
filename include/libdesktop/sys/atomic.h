// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: atomic operations on 32-bit and pointer-sized words, and the fence and spin hint around them. This is the one
// fence in sys's public API: it names the compilers' intrinsics (MSVC's _Interlocked*, GCC and Clang's __atomic) so no other
// file does. Every operation is sequentially consistent. A pointer is stored in a uintptr_t word. MSVC builds for x64,
// where its volatile reads and writes already have acquire and release order; its stores are exchanges, which are full
// barriers.

#ifndef LIBDESKTOP_SYS_ATOMIC_H
#define LIBDESKTOP_SYS_ATOMIC_H

#include <stdbool.h>
#include <stdint.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

#ifdef __cplusplus
extern "C"
{
#endif

static inline uint32_t sys_atomic_load_u32(const uint32_t* p)
{
#if defined(_MSC_VER)
#if defined(_M_X64) || defined(_M_IX86)
	_ReadWriteBarrier();
	const uint32_t value = *(const volatile uint32_t*)p;
	_ReadWriteBarrier();
	return value;
#else
	__dmb(0xB);
	const uint32_t value = (uint32_t)__iso_volatile_load32((const volatile int*)p);
	__dmb(0xB);
	return value;
#endif
#else
	return __atomic_load_n(p, __ATOMIC_SEQ_CST);
#endif
}

static inline void sys_atomic_store_u32(uint32_t* p, const uint32_t value)
{
#if defined(_MSC_VER)
	(void)_InterlockedExchange((volatile long*)p, (long)value);
#else
	__atomic_store_n(p, value, __ATOMIC_SEQ_CST);
#endif
}

// Adds to the word and answers the value it had before.
static inline uint32_t sys_atomic_add_u32(uint32_t* p, const uint32_t value)
{
#if defined(_MSC_VER)
	return (uint32_t)_InterlockedExchangeAdd((volatile long*)p, (long)value);
#else
	return __atomic_fetch_add(p, value, __ATOMIC_SEQ_CST);
#endif
}

// Stores the value and answers the value it replaced.
static inline uint32_t sys_atomic_exchange_u32(uint32_t* p, const uint32_t value)
{
#if defined(_MSC_VER)
	return (uint32_t)_InterlockedExchange((volatile long*)p, (long)value);
#else
	return __atomic_exchange_n(p, value, __ATOMIC_SEQ_CST);
#endif
}

// Stores desired if the word holds *expected, and answers whether it did. Otherwise *expected receives the word's value.
static inline bool sys_atomic_compare_exchange_u32(uint32_t* p, uint32_t* expected, const uint32_t desired)
{
#if defined(_MSC_VER)
	const uint32_t seen = (uint32_t)_InterlockedCompareExchange((volatile long*)p, (long)desired, (long)*expected);
	if (seen == *expected)
	{
		return true;
	}
	*expected = seen;
	return false;
#else
	return __atomic_compare_exchange_n(p, expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#endif
}

static inline uintptr_t sys_atomic_load_uptr(const uintptr_t* p)
{
#if defined(_MSC_VER)
#if defined(_M_X64) || defined(_M_IX86)
	_ReadWriteBarrier();
	const uintptr_t value = *(const volatile uintptr_t*)p;
	_ReadWriteBarrier();
	return value;
#else
	__dmb(0xB);
#if UINTPTR_MAX == UINT64_MAX
	const uintptr_t value = (uintptr_t)__iso_volatile_load64((const volatile __int64*)p);
#else
	const uintptr_t value = (uintptr_t)__iso_volatile_load32((const volatile int*)p);
#endif
	__dmb(0xB);
	return value;
#endif
#else
	return __atomic_load_n(p, __ATOMIC_SEQ_CST);
#endif
}

static inline void sys_atomic_store_uptr(uintptr_t* p, const uintptr_t value)
{
#if defined(_MSC_VER)
#if UINTPTR_MAX == UINT64_MAX
	(void)_InterlockedExchange64((volatile int64_t*)p, (int64_t)value);
#else
	(void)_InterlockedExchange((volatile long*)p, (long)value);
#endif
#else
	__atomic_store_n(p, value, __ATOMIC_SEQ_CST);
#endif
}

static inline uintptr_t sys_atomic_add_uptr(uintptr_t* p, const uintptr_t value)
{
#if defined(_MSC_VER)
#if UINTPTR_MAX == UINT64_MAX
	return (uintptr_t)_InterlockedExchangeAdd64((volatile int64_t*)p, (int64_t)value);
#else
	return (uintptr_t)_InterlockedExchangeAdd((volatile long*)p, (long)value);
#endif
#else
	return __atomic_fetch_add(p, value, __ATOMIC_SEQ_CST);
#endif
}

static inline uintptr_t sys_atomic_exchange_uptr(uintptr_t* p, const uintptr_t value)
{
#if defined(_MSC_VER)
#if UINTPTR_MAX == UINT64_MAX
	return (uintptr_t)_InterlockedExchange64((volatile int64_t*)p, (int64_t)value);
#else
	return (uintptr_t)_InterlockedExchange((volatile long*)p, (long)value);
#endif
#else
	return __atomic_exchange_n(p, value, __ATOMIC_SEQ_CST);
#endif
}

static inline bool sys_atomic_compare_exchange_uptr(uintptr_t* p, uintptr_t* expected, const uintptr_t desired)
{
#if defined(_MSC_VER)
#if UINTPTR_MAX == UINT64_MAX
	const uintptr_t seen = (uintptr_t)_InterlockedCompareExchange64((volatile int64_t*)p, (int64_t)desired,
	                                                                (int64_t)*expected);
#else
	const uintptr_t seen = (uintptr_t)_InterlockedCompareExchange((volatile long*)p, (long)desired, (long)*expected);
#endif
	if (seen == *expected)
	{
		return true;
	}
	*expected = seen;
	return false;
#else
	return __atomic_compare_exchange_n(p, expected, desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
#endif
}

// A full barrier: operations before it are visible to every thread before operations after it.
static inline void sys_atomic_fence(void)
{
#if defined(_MSC_VER)
#if defined(_M_X64) || defined(_M_IX86)
	_mm_mfence();
#else
	__dmb(0xB); // ARM64 inner-shareable full system barrier
#endif
#else
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// A hint to the processor that the caller is spinning, so a sibling hyperthread gets the core.
static inline void sys_cpu_pause(void)
{
#if defined(_MSC_VER)
#if defined(_M_X64) || defined(_M_IX86)
	_mm_pause();
#else
	__yield();
#endif
#elif defined(__x86_64__) || defined(__i386__)
	__asm__ __volatile__("pause");
#elif defined(__aarch64__) || defined(__arm__)
	__asm__ __volatile__("yield");
#else
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
#endif
}

#ifdef __cplusplus
}
#endif

#endif

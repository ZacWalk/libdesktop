// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: base's trap: what a broken invariant reports before the program stops, and the hook that is told of it first.

#include "libdesktop/base/check.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

// The hook is read and written atomically, so a hook set while other threads may trap is not a data race. Base sits below
// sys and its atomics, so it names the compilers' intrinsics itself, for this one word.
// The word holds the function's address.
static volatile uintptr_t trap_hook;

void ld_trap_set_hook(ld_trap_hook hook)
{
	const uintptr_t word = (uintptr_t)hook;
#if defined(_MSC_VER) && UINTPTR_MAX == UINT64_MAX
	(void)_InterlockedExchange64((volatile __int64*)&trap_hook, (__int64)word);
#elif defined(_MSC_VER)
	(void)_InterlockedExchange((volatile long*)&trap_hook, (long)word);
#else
	__atomic_store_n(&trap_hook, word, __ATOMIC_SEQ_CST);
#endif
}

static ld_trap_hook trap_hook_load(void)
{
#if defined(_MSC_VER) && UINTPTR_MAX == UINT64_MAX
	const uintptr_t word = (uintptr_t)_InterlockedCompareExchange64((volatile __int64*)&trap_hook, 0, 0);
#elif defined(_MSC_VER)
	const uintptr_t word = (uintptr_t)_InterlockedCompareExchange((volatile long*)&trap_hook, 0, 0);
#else
	const uintptr_t word = __atomic_load_n(&trap_hook, __ATOMIC_SEQ_CST);
#endif
	return (ld_trap_hook)word;
}

_Noreturn void ld_trap(const char* what, const char* file, int line)
{
	const ld_trap_hook hook = trap_hook_load();
	if (hook != NULL)
	{
		hook(what, file, line);
	}
	(void)fprintf(stderr, "ld: check failed: %s at %s:%d\n", what, file, line);
	(void)fflush(stderr);
	abort();
}

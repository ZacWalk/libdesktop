// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the system's heap as an allocator - the one an application may pass to every library and layer as its own
// (dd's docs/memory.md, "The allocator"). It is the C runtime's malloc and free, counted, so an application
// can say at its end what it still holds; it is the one place sys calls them.

#ifndef LIBDESKTOP_SYS_HEAP_H
#define LIBDESKTOP_SYS_HEAP_H

#include "libdesktop/base.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// What the heap has given out and not taken back.
typedef struct sys_heap_usage
{
	uint64_t live_bytes; // allocated and not yet freed
	uint64_t live_count;
	uint64_t peak_bytes; // the most live_bytes has been
	uint64_t refused;    // allocations the system could not make
} sys_heap_usage;

// The heap, for the whole process and any thread: alloc answers memory aligned to at least 8 - 16 on 64-bit systems -
// and not zeroed, or null when the system refuses; free gives it back with the size it was asked for. The allocator is
// static and lives as long as the process.
const dd_allocator* sys_heap_allocator(void);

// The heap's counts now. Frees are counted by the size they are given, so a free of the wrong size shows here.
sys_heap_usage sys_heap_usage_now(void);

#ifdef __cplusplus
}
#endif

#endif

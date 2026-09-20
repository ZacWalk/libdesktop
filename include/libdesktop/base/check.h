// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: stopping on a broken invariant; dd.h has the checked arithmetic. A broken invariant is a bug and stops the
// program; malformed input is an error, returned as a dd_status. C17 that also compiles as C++.

#ifndef LIBDESKTOP_BASE_CHECK_H
#define LIBDESKTOP_BASE_CHECK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Stopping ----------------------------------------------------------------------------------------------- */

/* A broken invariant: a bug, never malformed input. Reports what failed and where, then aborts. */
#ifdef __cplusplus
[[noreturn]] void ld_trap(const char* what, const char* file, int line);
#else
_Noreturn void ld_trap(const char* what, const char* file, int line);
#endif

/* Told of a trap before the program stops, on the thread that trapped: the crash reporter keeps what failed and where for
   its report. It must not trap, allocate or take a lock. */
typedef void (*ld_trap_hook)(const char* what, const char* file, int line);

/* Sets the one hook, or clears it with null. It is read and written atomically, so it may be set while other threads
   run; one that traps at the same moment sees the old hook or the new. */
void ld_trap_set_hook(ld_trap_hook hook);

/* Stops the program with a report when condition is false. */
#define LD_CHECK(condition) ((condition) ? (void)0 : ld_trap(#condition, __FILE__, __LINE__))

#ifdef __cplusplus
}
#endif

#endif

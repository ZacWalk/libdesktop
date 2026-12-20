// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: time. Two clocks, and the conversions between UTC and local time. Instants are int64 counts of 100-nanosecond
// intervals since 1601-01-01T00:00:00 UTC - Windows' FILETIME - on every system, so a stored time means the same
// everywhere. Durations are integers in the unit named in the function. Nothing here allocates.

#ifndef LIBDESKTOP_SYS_TIME_H
#define LIBDESKTOP_SYS_TIME_H

#include "libdesktop/base.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// The absent instant: a time the file system does not keep, or an unchanged time in sys_path_set_times.
static const int64_t SYS_TIME_UNSET = INT64_MIN;

// Nanoseconds on a clock that never runs backwards and never jumps, counted from a point fixed for the process. Use it
// to measure intervals; it says nothing about the calendar.
uint64_t sys_monotonic_ns(void);

// The current UTC instant, in the unit described above.
int64_t sys_utc_now(void);

// Converts a UTC instant to the local time the system's time zone shows at that instant (daylight saving included), and
// back. An instant out of the range the system can convert answers DD_INVALID_ARGUMENT.
dd_status sys_utc_to_local(int64_t utc, int64_t* local);
dd_status sys_local_to_utc(int64_t local, int64_t* utc);

#ifdef __cplusplus
}
#endif

#endif

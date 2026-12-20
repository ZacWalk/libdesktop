// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: POSIX clocks, and the conversions between UTC and local time that the zone decides. The years the conversion
// accepts are those Windows accepts, 1601 to 30827, so a time means the same on every system.

#include "sys_posix.h"

#include "libdesktop/sys/time.h"

// The last year sys converts, as Windows' calendar has it.
enum
{
	SYS_POSIX_LAST_YEAR = 30827
};

// The offset of local time from UTC at an instant, in seconds east of UTC, for an instant given as Unix seconds.
static bool sys_posix_offset(const int64_t unix_seconds, int64_t* offset)
{
	const time_t when = (time_t)unix_seconds;
	struct tm local;
	if (localtime_r(&when, &local) == NULL)
	{
		return false;
	}
	const int64_t year = local.tm_year + INT64_C(1900);
	if (year < 1601 || year > SYS_POSIX_LAST_YEAR)
	{
		return false;
	}
	*offset = (int64_t)local.tm_gmtoff;
	return true;
}

uint64_t sys_monotonic_ns(void)
{
	struct timespec now;
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

int64_t sys_utc_now(void)
{
	struct timespec now;
	(void)clock_gettime(CLOCK_REALTIME, &now);
	return sys_posix_ticks(now);
}

dd_status sys_utc_to_local(const int64_t utc, int64_t* local)
{
	if (utc < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	int64_t offset = 0;
	if (!sys_posix_offset(utc / SYS_POSIX_TICKS_PER_SECOND - SYS_POSIX_EPOCH_SECONDS, &offset))
	{
		return DD_INVALID_ARGUMENT;
	}
	*local = utc + offset * SYS_POSIX_TICKS_PER_SECOND;
	return DD_OK;
}

dd_status sys_local_to_utc(const int64_t local, int64_t* utc)
{
	if (local < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const int64_t guess = local / SYS_POSIX_TICKS_PER_SECOND - SYS_POSIX_EPOCH_SECONDS;
	const int64_t rest = local % SYS_POSIX_TICKS_PER_SECOND;

	// The local time read as UTC gives the offset in force near it; the instant that offset leads back to may lie across a
	// change of offset, so the offset is read again there and used if it differs.
	int64_t offset = 0;
	if (!sys_posix_offset(guess, &offset))
	{
		return DD_INVALID_ARGUMENT;
	}
	int64_t seconds = guess - offset;
	int64_t again = 0;
	if (!sys_posix_offset(seconds, &again))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (again != offset)
	{
		seconds = guess - again;
	}

	*utc = (seconds + SYS_POSIX_EPOCH_SECONDS) * SYS_POSIX_TICKS_PER_SECOND + rest;
	return DD_OK;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows' clocks, and the conversions between UTC and local time that the time zone decides.

#include "sys_win.h"

#include "libdesktop/sys/time.h"

// An instant as sys's time unit, and back. The calendar stops at the last year sys converts, which is the limit the POSIX
// backend applies too, so an instant means a date on every system or none.
static int64_t sys_win_instant(const FILETIME ft)
{
	return (int64_t)(((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
}

// The last year sys converts times in, as the POSIX backend's calendar has it.
enum
{
	SYS_WIN_LAST_YEAR = 30827
};

static bool sys_win_in_calendar(const FILETIME ft)
{
	SYSTEMTIME when;
	return FileTimeToSystemTime(&ft, &when) != 0 && when.wYear <= SYS_WIN_LAST_YEAR;
}

uint64_t sys_monotonic_ns(void)
{
	LARGE_INTEGER frequency;
	LARGE_INTEGER counter;
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&counter);
	const uint64_t hz = (uint64_t)frequency.QuadPart;
	const uint64_t ticks = (uint64_t)counter.QuadPart;
	// Whole seconds and the remainder are scaled apart, so the product never overflows.
	return (ticks / hz) * 1000000000u + (ticks % hz) * 1000000000u / hz;
}

int64_t sys_utc_now(void)
{
	FILETIME now;
	GetSystemTimePreciseAsFileTime(&now);
	return sys_win_instant(now);
}

// The instant shifted by the zone's offset at it - to local time, or from it to UTC - by the rules the zone had that year,
// daylight saving included: FileTimeToLocalFileTime applies today's offset to every date. The offset is whole minutes,
// taken between the times to the millisecond SYSTEMTIME keeps, and added to the instant, which keeps its 100 ns.
static dd_status sys_win_shift_zone(const int64_t in, const bool to_local, int64_t* out)
{
	if (in < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const FILETIME ft = sys_win_filetime(in);
	SYSTEMTIME from;
	SYSTEMTIME to;
	if (!FileTimeToSystemTime(&ft, &from) || from.wYear > SYS_WIN_LAST_YEAR)
	{
		return DD_INVALID_ARGUMENT;
	}
	DYNAMIC_TIME_ZONE_INFORMATION zone;
	if (GetDynamicTimeZoneInformation(&zone) == TIME_ZONE_ID_INVALID)
	{
		return DD_INVALID_ARGUMENT;
	}
	const BOOL shifted = to_local ? SystemTimeToTzSpecificLocalTimeEx(&zone, &from, &to)
	                              : TzSpecificLocalTimeToSystemTimeEx(&zone, &from, &to);
	FILETIME from_ft;
	FILETIME to_ft;
	if (!shifted || !SystemTimeToFileTime(&from, &from_ft) || !SystemTimeToFileTime(&to, &to_ft))
	{
		return DD_INVALID_ARGUMENT;
	}
	const int64_t result = in + (sys_win_instant(to_ft) - sys_win_instant(from_ft));
	if (result < 0 || !sys_win_in_calendar(sys_win_filetime(result)))
	{
		return DD_INVALID_ARGUMENT;
	}
	*out = result;
	return DD_OK;
}

dd_status sys_utc_to_local(const int64_t utc, int64_t* local)
{
	return sys_win_shift_zone(utc, true, local);
}

dd_status sys_local_to_utc(const int64_t local, int64_t* utc)
{
	return sys_win_shift_zone(local, false, utc);
}

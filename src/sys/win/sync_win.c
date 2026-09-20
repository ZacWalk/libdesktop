// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows' locks and events - SRWLOCKs, which are zero when unlocked, and event objects.

#include "sys_win.h"

#include "libdesktop/sys/sync.h"

_Static_assert(sizeof(SRWLOCK) <= sizeof(uintptr_t), "an SRWLOCK must fit the word of a sys_mutex");

void sys_mutex_lock_exclusive(sys_mutex* mutex)
{
	AcquireSRWLockExclusive((PSRWLOCK)(void*)&mutex->word);
}

bool sys_mutex_try_lock_exclusive(sys_mutex* mutex)
{
	return TryAcquireSRWLockExclusive((PSRWLOCK)(void*)&mutex->word) != 0;
}

void sys_mutex_unlock_exclusive(sys_mutex* mutex)
{
	ReleaseSRWLockExclusive((PSRWLOCK)(void*)&mutex->word);
}

void sys_mutex_lock_shared(sys_mutex* mutex)
{
	AcquireSRWLockShared((PSRWLOCK)(void*)&mutex->word);
}

void sys_mutex_unlock_shared(sys_mutex* mutex)
{
	ReleaseSRWLockShared((PSRWLOCK)(void*)&mutex->word);
}

dd_status sys_event_init(sys_event* event, const bool manual_reset, const bool initial_state, dd_error* error)
{
	const HANDLE handle = CreateEventW(NULL, manual_reset ? TRUE : FALSE, initial_state ? TRUE : FALSE, NULL);
	if (handle == NULL)
	{
		return sys_win_fail(error, GetLastError());
	}
	event->native = (uintptr_t)handle;
	return DD_OK;
}

void sys_event_destroy(sys_event* event)
{
	if (event->native != 0)
	{
		CloseHandle((HANDLE)event->native);
	}
	event->native = 0;
}

void sys_event_set(sys_event* event)
{
	if (event->native != 0)
	{
		(void)SetEvent((HANDLE)event->native);
	}
}

void sys_event_reset(sys_event* event)
{
	if (event->native != 0)
	{
		(void)ResetEvent((HANDLE)event->native);
	}
}

dd_status sys_event_wait(sys_event* event, const uint32_t timeout_ms)
{
	if (event->native == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	const uint32_t result = WaitForSingleObject((HANDLE)event->native, (uint32_t)timeout_ms);
	if (result == WAIT_OBJECT_0)
	{
		return DD_OK;
	}
	if (result == WAIT_TIMEOUT)
	{
		return DD_TIMEOUT;
	}
	return sys_win_fail(NULL, GetLastError());
}

// The most handles one wait takes: the system's MAXIMUM_WAIT_OBJECTS.
enum
{
	SYS_WIN_MAX_WAIT = 64
};

dd_status sys_event_wait_any(const sys_event_list events, const uint32_t timeout_ms, size_t* index)
{
	if (events.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (events.len > SYS_WIN_MAX_WAIT)
	{
		return DD_LIMIT;
	}

	HANDLE handles[SYS_WIN_MAX_WAIT];
	for (size_t i = 0; i < events.len; ++i)
	{
		if (events.p[i] == NULL || events.p[i]->native == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		handles[i] = (HANDLE)events.p[i]->native;
	}

	const uint32_t result = WaitForMultipleObjects((uint32_t)events.len, handles, FALSE, (uint32_t)timeout_ms);
	if (result < WAIT_OBJECT_0 + events.len)
	{
		*index = (size_t)(result - WAIT_OBJECT_0);
		return DD_OK;
	}
	if (result == WAIT_TIMEOUT)
	{
		return DD_TIMEOUT;
	}
	return sys_win_fail(NULL, GetLastError());
}

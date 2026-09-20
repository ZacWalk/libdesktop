// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: locks and events. A sys_mutex is a reader-writer lock that is unlocked when zeroed, so it needs no setup and
// no teardown: on Windows an SRWLOCK, on POSIX a writer-fair word of its own. A sys_event is a manual or automatic reset
// event, with timed and multiple waits.

#ifndef LIBDESKTOP_SYS_SYNC_H
#define LIBDESKTOP_SYS_SYNC_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// A reader-writer lock. Zeroed means unlocked. Not recursive: a thread that locks it again waits for itself. It must be
// at a fixed address while it is in use, since waiters refer to it there.
typedef struct sys_mutex
{
	uintptr_t word;
} sys_mutex;

void sys_mutex_lock_exclusive(sys_mutex* mutex);
bool sys_mutex_try_lock_exclusive(sys_mutex* mutex);
void sys_mutex_unlock_exclusive(sys_mutex* mutex);
void sys_mutex_lock_shared(sys_mutex* mutex);
void sys_mutex_unlock_shared(sys_mutex* mutex);

// A wait that ends after timeout_ms. SYS_WAIT_INFINITE waits for as long as it takes.
static const uint32_t SYS_WAIT_INFINITE = UINT32_MAX;

// An event. Zeroed means none: sys_event_init makes one, sys_event_destroy releases it. A manual reset event stays set
// until reset, releasing every waiter; an automatic one is reset by the wait that it releases, and releases one waiter.
// On Windows native is the event's HANDLE, for a wait that must also pump messages (MsgWaitForMultipleObjectsEx).
typedef struct sys_event
{
	uintptr_t native;
} sys_event;

dd_status sys_event_init(sys_event* event, bool manual_reset, bool initial_state, dd_error* error);
void sys_event_destroy(sys_event* event);
void sys_event_set(sys_event* event);
void sys_event_reset(sys_event* event);
// Waits until the event is set (DD_OK) or the timeout passes (DD_TIMEOUT). An automatic event is reset by the wait.
dd_status sys_event_wait(sys_event* event, uint32_t timeout_ms);

// A read-only list of events, as a view of pointers to them.
typedef struct sys_event_list
{
	sys_event* const* p;
	size_t len;
} sys_event_list;

// Waits until any event in the list is set, and answers its index in *index (the first set one, when several are). An
// automatic event among them is reset by the wait. A list of more than 64 events answers DD_LIMIT.
dd_status sys_event_wait_any(sys_event_list events, uint32_t timeout_ms, size_t* index);

#ifdef __cplusplus
}
#endif

#endif

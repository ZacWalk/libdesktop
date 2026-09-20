// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Windows threads - starting one that runs a function with its context, joining it, naming the calling thread,
// and sleeping or yielding.

#include "sys_win.h"

#include "libdesktop/sys/thread.h"

static DWORD WINAPI sys_win_thread_main(LPVOID context)
{
	const sys_thread* thread = context;
	sys_win_keep_crash_stack();
	thread->fn(thread->ctx);
	return 0;
}

void sys_win_keep_crash_stack(void)
{
	ULONG size = 32 * 1024;
	(void)SetThreadStackGuarantee(&size);
}

dd_status sys_thread_start(sys_thread* thread, const sys_thread_fn fn, void* ctx, dd_error* error)
{
	if (fn == NULL)
	{
		(void)dd_fail(error, DD_INVALID_ARGUMENT, dd_string_make(NULL, 0));
		return DD_INVALID_ARGUMENT;
	}
	// The thread reads its function and context from the struct the caller keeps until it is joined.
	thread->fn = fn;
	thread->ctx = ctx;
	const HANDLE handle = CreateThread(NULL, 0, sys_win_thread_main, thread, 0, NULL);
	if (handle == NULL)
	{
		const uint32_t code = GetLastError();
		thread->fn = NULL;
		thread->ctx = NULL;
		return sys_win_fail(error, code);
	}
	thread->native = (uintptr_t)handle;
	return DD_OK;
}

void sys_thread_join(sys_thread* thread)
{
	if (thread->native == 0)
	{
		return;
	}
	WaitForSingleObject((HANDLE)thread->native, INFINITE);
	CloseHandle((HANDLE)thread->native);
	memset(thread, 0, sizeof *thread);
}

uint64_t sys_thread_id(void)
{
	return GetCurrentThreadId();
}

void sys_thread_set_name(const dd_string name)
{
	// The name is cut to 255 bytes at a character boundary, which is the most a thread's description may hold in UTF-8.
	size_t keep = name.len < 255 ? name.len : 255;
	while (keep > 0 && keep < name.len && (name.p[keep] & 0xC0) == 0x80)
	{
		--keep;
	}

	wchar_t wide[256];
	int units = 0;
	if (keep > 0)
	{
		units = MultiByteToWideChar(CP_UTF8, 0, (LPCCH)name.p, (int)keep, wide, 255);
	}
	if (units < 0)
	{
		units = 0;
	}
	wide[units] = L'\0';

	// SetThreadDescription is Windows 10 1607 and later, so it is resolved at run time, once, and a system without it keeps
	// the name only in the copy crash reports read.
	static uintptr_t set_description;
	uintptr_t resolved = sys_atomic_load_uptr(&set_description);
	if (resolved == 0)
	{
		const HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
		resolved = kernel32 != NULL ? (uintptr_t)(void*)GetProcAddress(kernel32, "SetThreadDescription") : 1;
		sys_atomic_store_uptr(&set_description, resolved);
	}
	if (resolved != 1)
	{
		typedef HRESULT(WINAPI * set_description_fn)(HANDLE, PCWSTR);
		(void)((set_description_fn)(void*)resolved)(GetCurrentThread(), wide);
	}
}

void sys_thread_yield(void)
{
	(void)SwitchToThread();
}

void sys_sleep_ms(const uint32_t ms)
{
	Sleep((uint32_t)ms);
}

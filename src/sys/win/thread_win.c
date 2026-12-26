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

enum
{
	SYS_WIN_THREAD_NAME_SLOTS = 128,
	SYS_WIN_THREAD_NAME_CAP = 64,
	SYS_WIN_THREAD_NAME_WORDS = SYS_WIN_THREAD_NAME_CAP / 4
};

// Fixed-size lock-free table of thread names set via sys_thread_set_name, read by crash_win.c without heap calls.
// seq bit 0 is set while a writer updates the slot; readers check that tid and even seq match before and after reading.
// The name is held in atomic words, so a reader that overlaps a writer copies a torn name it then discards, never races.
typedef struct sys_win_thread_name_slot
{
	uint32_t tid;
	uint32_t seq;
	uint32_t name[SYS_WIN_THREAD_NAME_WORDS];
} sys_win_thread_name_slot;

static sys_win_thread_name_slot sys_win_thread_names[SYS_WIN_THREAD_NAME_SLOTS];
static uint32_t sys_win_thread_name_cursor;

static void sys_win_thread_name_write(sys_win_thread_name_slot* slot, const uint32_t tid, const dd_string name)
{
	size_t keep = name.len < (SYS_WIN_THREAD_NAME_CAP - 1) ? name.len : (SYS_WIN_THREAD_NAME_CAP - 1);
	while (keep > 0 && keep < name.len && (name.p[keep] & 0xC0) == 0x80)
	{
		--keep;
	}
	char text[SYS_WIN_THREAD_NAME_CAP];
	memset(text, 0, sizeof text);
	if (keep != 0)
	{
		memcpy(text, name.p, keep);
	}
	for (uint32_t i = 0; i < SYS_WIN_THREAD_NAME_WORDS; ++i)
	{
		uint32_t word;
		memcpy(&word, text + i * 4, 4);
		sys_atomic_store_u32(&slot->name[i], word);
	}
	sys_atomic_store_u32(&slot->tid, tid);
}

static void sys_win_thread_name_record(const uint32_t tid, const dd_string name)
{
	if (tid == 0)
	{
		return;
	}
	// First try updating an existing entry for this thread ID.
	for (uint32_t i = 0; i < SYS_WIN_THREAD_NAME_SLOTS; ++i)
	{
		sys_win_thread_name_slot* slot = &sys_win_thread_names[i];
		if (sys_atomic_load_u32(&slot->tid) != tid)
		{
			continue;
		}
		uint32_t seq = sys_atomic_load_u32(&slot->seq);
		if ((seq & 1u) != 0)
		{
			continue;
		}
		if (!sys_atomic_compare_exchange_u32(&slot->seq, &seq, seq + 1))
		{
			continue;
		}
		if (sys_atomic_load_u32(&slot->tid) == tid)
		{
			sys_win_thread_name_write(slot, tid, name);
			sys_atomic_store_u32(&slot->seq, seq + 2);
			return;
		}
		sys_atomic_store_u32(&slot->seq, seq + 2);
	}
	// Otherwise claim an unused slot.
	for (uint32_t i = 0; i < SYS_WIN_THREAD_NAME_SLOTS; ++i)
	{
		sys_win_thread_name_slot* slot = &sys_win_thread_names[i];
		if (sys_atomic_load_u32(&slot->tid) != 0)
		{
			continue;
		}
		uint32_t seq = sys_atomic_load_u32(&slot->seq);
		if ((seq & 1u) != 0)
		{
			continue;
		}
		if (!sys_atomic_compare_exchange_u32(&slot->seq, &seq, seq + 1))
		{
			continue;
		}
		if (sys_atomic_load_u32(&slot->tid) == 0)
		{
			sys_win_thread_name_write(slot, tid, name);
			sys_atomic_store_u32(&slot->seq, seq + 2);
			return;
		}
		sys_atomic_store_u32(&slot->seq, seq + 2);
	}
	// All slots occupied: evict round-robin.
	for (uint32_t tries = 0; tries < SYS_WIN_THREAD_NAME_SLOTS; ++tries)
	{
		const uint32_t idx = sys_atomic_add_u32(&sys_win_thread_name_cursor, 1) % SYS_WIN_THREAD_NAME_SLOTS;
		sys_win_thread_name_slot* slot = &sys_win_thread_names[idx];
		uint32_t seq = sys_atomic_load_u32(&slot->seq);
		if ((seq & 1u) != 0)
		{
			continue;
		}
		if (!sys_atomic_compare_exchange_u32(&slot->seq, &seq, seq + 1))
		{
			continue;
		}
		sys_win_thread_name_write(slot, tid, name);
		sys_atomic_store_u32(&slot->seq, seq + 2);
		return;
	}
}

static void sys_win_thread_name_clear(const uint32_t tid)
{
	if (tid == 0)
	{
		return;
	}
	for (uint32_t i = 0; i < SYS_WIN_THREAD_NAME_SLOTS; ++i)
	{
		sys_win_thread_name_slot* slot = &sys_win_thread_names[i];
		if (sys_atomic_load_u32(&slot->tid) != tid)
		{
			continue;
		}
		uint32_t seq = sys_atomic_load_u32(&slot->seq);
		if ((seq & 1u) != 0)
		{
			continue;
		}
		if (!sys_atomic_compare_exchange_u32(&slot->seq, &seq, seq + 1))
		{
			continue;
		}
		if (sys_atomic_load_u32(&slot->tid) == tid)
		{
			sys_atomic_store_u32(&slot->tid, 0);
			sys_atomic_store_u32(&slot->name[0], 0);
		}
		sys_atomic_store_u32(&slot->seq, seq + 2);
	}
}

size_t sys_win_thread_name(const uint32_t thread_id, char* out, const size_t cap)
{
	if (out == NULL || cap == 0)
	{
		return 0;
	}
	out[0] = '\0';
	if (thread_id == 0)
	{
		return 0;
	}
	for (uint32_t i = 0; i < SYS_WIN_THREAD_NAME_SLOTS; ++i)
	{
		const sys_win_thread_name_slot* slot = &sys_win_thread_names[i];
		if (sys_atomic_load_u32(&slot->tid) != thread_id)
		{
			continue;
		}
		for (uint32_t attempt = 0; attempt < 4; ++attempt)
		{
			const uint32_t seq1 = sys_atomic_load_u32(&slot->seq);
			if ((seq1 & 1u) != 0)
			{
				sys_cpu_pause();
				continue;
			}
			char copy[SYS_WIN_THREAD_NAME_CAP];
			for (uint32_t w = 0; w < SYS_WIN_THREAD_NAME_WORDS; ++w)
			{
				const uint32_t word = sys_atomic_load_u32(&slot->name[w]);
				memcpy(copy + w * 4, &word, 4);
			}
			if (sys_atomic_load_u32(&slot->tid) == thread_id && sys_atomic_load_u32(&slot->seq) == seq1)
			{
				size_t len = 0;
				const size_t limit = (sizeof copy - 1) < (cap - 1) ? (sizeof copy - 1) : (cap - 1);
				while (len < limit && copy[len] != '\0')
				{
					++len;
				}
				if (len != 0)
				{
					memcpy(out, copy, len);
				}
				out[len] = '\0';
				return len;
			}
		}
	}
	return 0;
}

static DWORD WINAPI sys_win_thread_main(LPVOID context)
{
	const sys_thread* thread = context;
	sys_win_keep_crash_stack();
	thread->fn(thread->ctx);
	sys_win_thread_name_clear((uint32_t)GetCurrentThreadId());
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
	sys_win_thread_name_record((uint32_t)GetCurrentThreadId(), name);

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
		const FARPROC proc = kernel32 != NULL ? GetProcAddress(kernel32, "SetThreadDescription") : NULL;
		resolved = proc != NULL ? (uintptr_t)(void*)proc : 1;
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

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS's answers to what core's POSIX primitives ask of the system, the seams src/core/posix/system.h
// declares.

#define __STDC_WANT_LIB_EXT1__ 1

#include "../posix/system.h"

#include <algorithm>
#include <cstring>
#include <pthread.h>
#include <sys/random.h>
#include <unistd.h>

namespace
{
	// Kept in thread-local storage so crash_thread_name can read it from a signal handler without calling
	// pthread_getname_np, which is not async-signal-safe on Darwin.
	thread_local char g_thread_name[32] = {};
}

uint32_t core::sys::thread_id()
{
	uint64_t tid = 0;
	::pthread_threadid_np(nullptr, &tid);
	return static_cast<uint32_t>(tid);
}

bool core::sys::random_bytes(uint8_t* const buffer, const size_t size)
{
	size_t filled = 0;

	while (filled < size)
	{
		// getentropy is capped at 256 bytes per call on Darwin.
		const auto chunk = std::min<size_t>(size - filled, 256);
		if (::getentropy(buffer + filled, chunk) != 0) return false;
		filled += chunk;
	}

	return true;
}

void core::sys::name_thread(const std::string_view name)
{
	// Store the async-signal-safe copy first.
	const auto crash_len = std::min(name.size(), sizeof(g_thread_name) - 1);
	std::memcpy(g_thread_name, name.data(), crash_len);
	g_thread_name[crash_len] = '\0';

	// Darwin's one-argument pthread_setname_np names the calling thread and keeps up to 63 bytes.
	char buffer[64] = {};
	const auto len = std::min(name.size(), sizeof(buffer) - 1);
	std::memcpy(buffer, name.data(), len);
	::pthread_setname_np(buffer);
}

void core::sys::copy_thread_name(char (&name)[32]) noexcept
{
	std::memcpy(name, g_thread_name, sizeof(name));
	name[sizeof(name) - 1] = '\0';
}

void core::sys::zero_memory(void* const data, const size_t size)
{
	if (!data || size == 0) return;
	(void)::memset_s(data, size, 0, size);
}

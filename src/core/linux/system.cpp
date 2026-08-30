// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Linux's answers to what core's POSIX primitives ask of the system, the seams src/core/posix/system.h
// declares.

#include "../posix/system.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <pthread.h>
#include <sys/random.h>
#include <unistd.h>

uint32_t core::sys::thread_id()
{
	return static_cast<uint32_t>(::gettid());
}

bool core::sys::random_bytes(uint8_t* const buffer, const size_t size)
{
	size_t filled = 0;

	while (filled < size)
	{
		const auto n = ::getrandom(buffer + filled, size - filled, 0);

		if (n < 0)
		{
			if (errno == EINTR) continue;
			return false;
		}

		filled += static_cast<size_t>(n);
	}

	return true;
}

void core::sys::name_thread(const std::string_view name)
{
	// pthread_setname_np refuses a name of 16 bytes or more, the terminator included.
	char buffer[16] = {};
	const auto len = std::min(name.size(), sizeof(buffer) - 1);
	std::memcpy(buffer, name.data(), len);
	::pthread_setname_np(::pthread_self(), buffer);
}

void core::sys::zero_memory(void* const data, const size_t size)
{
	::explicit_bzero(data, size);
}

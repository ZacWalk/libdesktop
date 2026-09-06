// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What core's POSIX primitives ask of the system that each Unix answers its own way. Each seam is declared
// here and implemented once for each system - src/core/linux/system.cpp on Linux - and says what a macOS implementation
// would use.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace core::sys
{
	// The calling thread's id, as the system's own tools show it. Linux's gettid; macOS: pthread_threadid_np.
	uint32_t thread_id();

	// Fills the buffer from the kernel's random source; false where it cannot be read. Linux's getrandom, asked again
	// where a signal interrupts it; macOS: getentropy, 256 bytes at a time.
	bool random_bytes(uint8_t* buffer, size_t size);

	// Names the calling thread, with as much of the name as the system keeps. Linux keeps 15 bytes and names a thread
	// with the two-argument pthread_setname_np; macOS's one-argument form names the calling thread alone, and keeps 63.
	void name_thread(std::string_view name);

	// Zeroes memory with writes the compiler cannot take away. Linux's explicit_bzero; macOS: memset_s.
	void zero_memory(void* data, size_t size);

#ifdef __APPLE__
	// Copies the thread_local name last set by name_thread into name, NUL-terminated. Async-signal-safe for
	// platform::sys::crash_thread_name on macOS, where pthread_getname_np is not.
	void copy_thread_name(char (&name)[32]) noexcept;
#endif
}

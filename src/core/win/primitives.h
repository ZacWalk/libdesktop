// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <windows.h>

// FILETIME conversion is shared by the core timestamp primitives and the Windows platform
// services. The implementation lives with core so the two libraries do not carry copies.
FILETIME ts_to_ft(uint64_t timestamp);
uint64_t ft_to_ts(const FILETIME& file_time);

namespace core::sys
{
	// Copies the name the calling thread last gave set_thread_description, NUL-terminated and cut to fit, from a copy
	// kept for it: the crash reporter's exception filter reads it on a thread that crashed, where asking Windows for the
	// name would allocate.
	void copy_thread_name(char (&name)[32]) noexcept;
}

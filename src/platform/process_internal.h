// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the process code both backends share (child_process.cpp) asks of each backend's processes beyond
// process.h: Windows answers in win/child_process.cpp, POSIX in posix/child_process.cpp.

#pragma once

#include "libdesktop/platform.h"

namespace platform::detail
{
	// Reads what the command left in a stream, without waiting for a descendant to close an inherited pipe.
	size_t read_child_output(const process_ptr& process, bool error_stream, char* buffer, size_t bytes);
	// What a process that has ended returned: 1 where it did not exit of itself, or the system cannot say.
	int process_exit_code(const process_ptr& process);
}

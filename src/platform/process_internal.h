// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the process code both backends share (child_process.cpp, terminal.cpp) asks of each backend's processes
// beyond process.h and shell.h: Windows answers in win/child_process.cpp and win/files.cpp, POSIX in
// posix/child_process.cpp and posix/launch.cpp.

#pragma once

#include "libdesktop/platform.h"

namespace platform::detail
{
	// Multiplexes both stdout and stderr of a child process until both streams finish (or the child exits, without
	// waiting for a descendant holding an inherited pipe) or cancel fires.
	void pump_child_output(const process_ptr& process,
	                       core::function_ref<void(bool error_stream, std::string_view chunk)> on_chunk,
	                       const std::atomic_bool& cancelled);
	// What a process that has ended returned: 1 where it did not exit of itself, or the system cannot say.
	int process_exit_code(const process_ptr& process);
	// Starts the console open_terminal planned, detached, in its working folder: on Windows in a console of its own,
	// not one this process may have been given. False, logged, where it could not be started.
	bool start_terminal(const terminal_launch& launch);
}

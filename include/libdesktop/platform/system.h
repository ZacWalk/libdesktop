// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The system the application runs on and what it says of the process: its name and identity, memory, display
// refresh, the user, the environment, the session's lock, the arguments the process was started with, and the caret's
// blink.

#pragma once

#include "libdesktop/core.h"
#include "libdesktop/platform/environment.h"

namespace platform
{
	std::string OS();

	// The platform identity, packed by platform::pack_environment. Every value is read fresh: a system fact
	// means "right now", unlike a feature bit, which means "at least once since the last report".
	// platform/environment.h owns each value's meaning and packed layout.
	platform::environment_facts environment();

	// The arguments this process was started with, the program's own name first, in UTF-8: as Windows' parser splits
	// its command line, or as Linux was given them.
	std::vector<std::string> command_line_arguments();

	// Total working set counts clean file-backed pages that are shared with every other process
	// mapping the same file, so a memory-mapped data file inflates it while costing the process no
	// private memory at all. Task Manager's Memory column reports the private working set, so that
	// is the figure to show a user who is comparing the two.
	struct memory_usage_t
	{
		int64_t private_working_set = 0;
		int64_t shared_working_set = 0;
		int64_t working_set = 0;
		int64_t peak_working_set = 0;
		int64_t commit = 0;
	};

	bool memory_usage(memory_usage_t& result);
	int display_frequency();

	std::string user_name();
	std::string last_os_error();
	// An environment variable's value, in UTF-8; none where it is not set.
	std::optional<std::string> environment_variable(std::string_view name);
	// Whether nothing the application shows is seen because the session is locked: the lock screen, or a secure prompt
	// over the desktop, on Windows; the screen saver of an X11 session on Linux. False where the system cannot say.
	bool is_screen_locked();

	// How long the caret shows, and then hides, as it blinks; zero where the user has turned blinking off.
	std::chrono::milliseconds caret_blink_time();
	uint32_t process_id();
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the event loops tell the workers of tasks.h (workers.cpp): that the process is closing, so their
// threads take no more work.

#pragma once

#include "libdesktop/core/util.h"

#include <chrono>

namespace platform::detail
{
	// The process is closing: every worker, serial executor and worker thread stops taking work. Called where
	// is_closing() is set.
	void process_closing();

	// Schedules a lightweight wakeup on the shared idle-shrinking timer thread (used by pooled strands for
	// replace_after delays without holding a dedicated thread per queue).
	void schedule_delayed(std::chrono::steady_clock::time_point due, core::move_only_function<void()> callback);
}

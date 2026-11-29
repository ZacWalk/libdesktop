// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What platform::wait_for (tasks.cpp) asks of each backend's events, the event set as the process closes,
// which every wait ends on, and the milliseconds the backends' waits take. Windows answers in win/platform.cpp, POSIX in
// posix/platform.cpp.

#pragma once

#include "libdesktop/platform.h"

namespace platform::detail
{
	// Set, and left set, once is_closing() is.
	extern core::thread_event event_exit;

	// What is_closing() answers: set as the application begins to close, and cleared as run starts.
	void set_closing(bool closing);

	// What wait_events answers when its timeout passed first.
	extern const uint32_t wait_timed_out;

	// Waits until one of events is set, or timeout_ms passes - zero waits as long as it takes - on the UI thread running
	// its tasks and messages meanwhile. The index of the event set, or wait_timed_out.
	uint32_t wait_events(const std::vector<std::reference_wrapper<const core::thread_event>>& events,
	                     uint32_t timeout_ms);

	// A timeout in the whole milliseconds the backends' modal loops, timers and audio waits take: max() becomes
	// UINT32_MAX, which they wait on as long as it takes, and anything else is held below it.
	constexpr uint32_t backend_ms(const std::chrono::milliseconds timeout)
	{
		if (timeout == std::chrono::milliseconds::max()) return UINT32_MAX;
		return static_cast<uint32_t>(std::clamp<int64_t>(timeout.count(), 0, int64_t{UINT32_MAX} - 1));
	}
}

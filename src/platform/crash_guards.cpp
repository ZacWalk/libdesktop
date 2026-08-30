// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The crash guards: that a graphics subsystem was running, kept in the process's one settings store so the
// launch after a crash reads what the run before it left, and this run's failed and set-aside guards.

#include "libdesktop/platform.h"

namespace
{
	const char* crash_guard_name(const platform::crash_guard g)
	{
		switch (g)
		{
		case platform::crash_guard::gpu_render: return "gpu_render_active";
		case platform::crash_guard::hw_video_decode: return "hw_decode_active";
		}
		return "";
	}

	// This run's, and never saved: the failed flags a run set, and the guards a recovery run set aside.
	std::array<std::atomic_bool, 2> crash_guard_failures{};
	std::array<std::atomic_bool, 2> crash_guard_suppressions{};

	size_t crash_guard_index(const platform::crash_guard g)
	{
		return static_cast<size_t>(g);
	}
}

// The flags are in a section of their own of the store the application reads at startup, whichever backend holds it.
// Writes happen at safe times, never from a crashing thread.
void platform::set_crash_guard(const crash_guard g, const bool active)
{
	const auto store = settings();
	if (!store) return;

	// A failed clear is the dangerous direction: the guard stays set, so the next start believes the last run crashed
	// and drops to software rendering or decoding for good, and the cause should be in the log.
	if (!store->write("crash", crash_guard_name(g), active) && !active)
	{
		core::log(__FUNCTION__, "Failed to clear crash guard");
	}
}

bool platform::read_crash_guard(const crash_guard g)
{
	const auto store = settings();
	return store && store->get("crash", crash_guard_name(g), false);
}

void platform::fail_crash_guard(const crash_guard g)
{
	crash_guard_failures[crash_guard_index(g)] = true;
	set_crash_guard(g, true);
}

bool platform::crash_guard_failed(const crash_guard g)
{
	return crash_guard_failures[crash_guard_index(g)];
}

void platform::suppress_crash_guard(const crash_guard g, const bool suppress)
{
	crash_guard_suppressions[crash_guard_index(g)] = suppress;
}

bool platform::crash_guard_suppressed(const crash_guard g)
{
	return crash_guard_suppressions[crash_guard_index(g)];
}

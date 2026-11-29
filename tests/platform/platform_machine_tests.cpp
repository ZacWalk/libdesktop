// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What a process asks of the machine it runs on: its own memory use, the refresh rate of the display, and the
// monitors the desktop spans - their identities, and which of them is another screen to a window.

#include "libdesktop/platform.h"
#include "test.h"

#include <set>

namespace
{
	void should_report_the_memory_the_process_uses()
	{
		constexpr int64_t megabyte = 1024 * 1024;

		platform::memory_usage_t before;
		assert_equal(true, platform::memory_usage(before), "the memory in use is read");
		assert_equal(true, before.working_set > 0, "a process has a working set");
		assert_equal(true, before.peak_working_set >= before.working_set, "which has peaked at least at its size");
		assert_equal(true, before.commit > 0, "and committed memory");

		// Where the system splits the working set, the parts are the whole.
		const auto parts = before.private_working_set + before.shared_working_set;
		assert_equal(true,
		             parts == 0 ||
		                 (parts <= before.working_set + 16 * megabyte && parts + 16 * megabyte >= before.working_set),
		             "the private and shared parts are the working set");

		// What the process touches is what it is reported to use, so the figures are the process's and not a constant.
		constexpr size_t size = 64 * 1024 * 1024;
		const auto memory = std::make_unique<volatile char[]>(size);
		for (size_t i = 0; i < size; i += 4096) memory[i] = static_cast<char>(1 + i / 4096 % 100);

		platform::memory_usage_t after;
		assert_equal(true, platform::memory_usage(after), "the memory in use is read again");
		assert_equal(true, after.working_set >= before.working_set + 32 * megabyte,
		             "memory the process has touched is in its working set");
		assert_equal(true,
		             before.private_working_set == 0 ||
		                 after.private_working_set >= before.private_working_set + 32 * megabyte,
		             "and in its private part, where there is one");
		assert_equal(true, after.peak_working_set >= after.working_set, "which has peaked at least at its size");
		assert_equal(true, memory[4096] == 2, "while it is held");
	}

	void should_report_a_plausible_refresh_rate()
	{
		const auto hertz = platform::display_frequency();
		assert_equal(true, hertz >= 24 && hertz <= 1000, "a display refreshes at a rate that a display has");
	}

	// Where the system can say, every monitor is a screen with somewhere to put windows on it, the primary first, and
	// each has an identity of its own to be remembered by.
	void should_list_the_monitors_the_desktop_spans()
	{
		const auto all = platform::monitors();
		std::set<std::string> ids;
		for (const auto& m : all)
		{
			assert_equal(false, m.bounds.is_empty(), "a monitor has a size");
			assert_equal(true, m.bounds.intersection(m.work_area) == m.work_area, "and its work area is on it");
			assert_equal(false, m.id.empty(), "and an identity");
			assert_equal(true, ids.insert(m.id).second, "which no other monitor shares");
		}
		assert_equal(true, all.empty() || all.front().primary, "the primary comes first");
		assert_equal(true, std::ranges::count_if(all, &platform::monitor::primary) <= 1, "and there is one");
	}

	// What the application shows on another screen goes to the first monitor the window is not on.
	void should_choose_a_monitor_the_window_is_not_on()
	{
		const platform::monitor left{{0, 0, 1920, 1080}, {0, 0, 1920, 1040}, true, "left", "Left"};
		const platform::monitor right{{1920, 0, 4480, 1440}, {1920, 0, 4480, 1400}, false, "right", "Right"};
		const platform::monitor above{{0, -1080, 1920, 0}, {0, -1080, 1920, 0}, false, "above", "Above"};
		const std::vector both{left, right};

		assert_equal(false, platform::other_monitor({100, 100, 900, 700}, std::span(&left, 1)).has_value(),
		             "a single screen has no other");
		assert_equal(true, platform::other_monitor({100, 100, 900, 700}, both)->bounds == right.bounds,
		             "a window on the primary shows on the other");
		assert_equal(true, platform::other_monitor({2000, 100, 2800, 700}, both)->bounds == left.bounds,
		             "and one on the other on the primary");
		assert_equal(true, platform::other_monitor({1500, 100, 3000, 700}, both)->bounds == left.bounds,
		             "a window across both is on the one it covers most");
		assert_equal(true, platform::other_monitor({-5000, 0, -4000, 600}, both)->bounds == right.bounds,
		             "a window on no screen is taken to be on the primary");
		const std::vector three{left, right, above};
		assert_equal(true, platform::other_monitor({2000, 100, 2800, 700}, three)->bounds == left.bounds,
		             "with several others the first is chosen");
	}

	// A monitor the user chose is preferred wherever it is another screen; where it is gone, or holds the window,
	// the first other is chosen as it would be without one.
	void should_prefer_the_monitor_chosen_where_it_is_another()
	{
		const platform::monitor left{{0, 0, 1920, 1080}, {0, 0, 1920, 1040}, true, "left", "Left"};
		const platform::monitor right{{1920, 0, 4480, 1440}, {1920, 0, 4480, 1400}, false, "right", "Right"};
		const platform::monitor above{{0, -1080, 1920, 0}, {0, -1080, 1920, 0}, false, "above", "Above"};
		const std::vector three{left, right, above};
		const core::recti on_left{100, 100, 900, 700};

		assert_equal(true, platform::other_monitor(on_left, three, "above")->bounds == above.bounds,
		             "the chosen monitor, though another comes first");
		assert_equal(true, platform::other_monitor(on_left, three, "gone")->bounds == right.bounds,
		             "one that is gone gives way to the first other");
		assert_equal(true, platform::other_monitor(on_left, three, "left")->bounds == right.bounds,
		             "and so does one the window is on");
		assert_equal(false, platform::other_monitor(on_left, std::span(&left, 1), "left").has_value(),
		             "a single screen has no other, chosen or not");
	}
}

void register_platform_machine_tests(test_registry& tests)
{
	tests.add("Should report the memory the process uses", should_report_the_memory_the_process_uses);
	tests.add("Should report a plausible refresh rate", should_report_a_plausible_refresh_rate);
	tests.add("Should list the monitors the desktop spans", should_list_the_monitors_the_desktop_spans);
	tests.add("Should choose a monitor the window is not on", should_choose_a_monitor_the_window_is_not_on);
	tests.add("Should prefer the monitor chosen where it is another",
	          should_prefer_the_monitor_chosen_where_it_is_another);
}

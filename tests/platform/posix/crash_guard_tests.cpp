// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The crash guards a launch leaves for the next one in the settings store, and the store's use from several
// threads.

#include "platform/test_support.h"
#include "test.h"

#include <atomic>

namespace
{
	uint32_t stored_flag(const std::string_view name)
	{
		// A store opened on the file is what the next launch reads.
		const auto next_launch = platform::create_ini_file_settings(
			platform::known_path(platform::known_folder::app_data));
		return next_launch->get("crash", name, uint32_t{99});
	}

	void should_keep_the_crash_guards_for_the_next_launch()
	{
		using platform::crash_guard;
		const auto gpu_before = platform::read_crash_guard(crash_guard::gpu_render);
		const auto decode_before = platform::read_crash_guard(crash_guard::hw_video_decode);

		// The store is the process's, so what the test found is put back whatever it does.
		const core::scope_exit restore([&]
		{
			platform::set_crash_guard(crash_guard::gpu_render, gpu_before);
			platform::set_crash_guard(crash_guard::hw_video_decode, decode_before);
			platform::suppress_crash_guard(crash_guard::gpu_render, false);
		});

		platform::set_crash_guard(crash_guard::gpu_render, false);
		platform::set_crash_guard(crash_guard::hw_video_decode, false);
		assert_equal(false, platform::read_crash_guard(crash_guard::gpu_render), "a cleared guard reads clear");
		assert_equal(0u, stored_flag("gpu_render_active"), "and is stored clear");

		platform::set_crash_guard(crash_guard::gpu_render, true);
		assert_equal(true, platform::read_crash_guard(crash_guard::gpu_render), "a set guard reads set");
		assert_equal(false, platform::read_crash_guard(crash_guard::hw_video_decode), "without setting the other");
		assert_equal(1u, stored_flag("gpu_render_active"), "and is stored for the next launch");
		assert_equal(0u, stored_flag("hw_decode_active"), "the other as it was");

		platform::set_crash_guard(crash_guard::gpu_render, false);
		assert_equal(false, platform::read_crash_guard(crash_guard::gpu_render), "a clean shutdown clears it");
		assert_equal(0u, stored_flag("gpu_render_active"), "for the next launch too");

		// A failure is remembered by this run, which never clears it, and leaves the guard for the next. No other test
		// reads the decode guard, so it is the one failed: a failure lasts the process.
		assert_equal(false, platform::crash_guard_failed(crash_guard::hw_video_decode), "no guard has failed yet");
		platform::fail_crash_guard(crash_guard::hw_video_decode);
		assert_equal(true, platform::crash_guard_failed(crash_guard::hw_video_decode), "a failed guard is remembered");
		assert_equal(false, platform::crash_guard_failed(crash_guard::gpu_render), "and is its own");
		assert_equal(true, platform::read_crash_guard(crash_guard::hw_video_decode), "it is set");
		assert_equal(1u, stored_flag("hw_decode_active"), "and stays set for the next launch");

		// A recovery run sets a guard aside for itself alone.
		assert_equal(false, platform::crash_guard_suppressed(crash_guard::gpu_render), "no guard is set aside");
		platform::suppress_crash_guard(crash_guard::gpu_render, true);
		assert_equal(true, platform::crash_guard_suppressed(crash_guard::gpu_render), "a guard is set aside");
		assert_equal(false, platform::crash_guard_suppressed(crash_guard::hw_video_decode), "and is its own");
		assert_equal(false, platform::read_crash_guard(crash_guard::gpu_render),
		             "which does not change what is stored");
		platform::suppress_crash_guard(crash_guard::gpu_render, false);
		assert_equal(false, platform::crash_guard_suppressed(crash_guard::gpu_render), "and is put back");
	}

	void should_take_settings_from_several_threads_at_once()
	{
		const auto folder = temps.next_folder("settings-threads");
		const auto store = platform::create_ini_file_settings(folder);
		constexpr auto threads = 4;
		constexpr auto rounds = 25;

		std::atomic_bool readable = true;
		{
			std::vector<std::jthread> writers;
			writers.reserve(threads);
			for (auto t = 0; t < threads; ++t)
			{
				writers.emplace_back([&, t]
				{
					const auto key = std::format("thread{}", t);
					for (uint32_t round = 0; round < rounds; ++round)
					{
						if (!store->write("threads", key, round)) readable = false;
						uint32_t value = 0;
						if (!store->read("threads", key, value) || value != round) readable = false;
					}
				});
			}
		}
		assert_equal(true, readable.load(), "each thread reads back what it wrote");

		const auto reopened = platform::create_ini_file_settings(folder);
		auto all = true;
		for (auto t = 0; t < threads; ++t)
		{
			uint32_t value = 0;
			all = all && reopened->read("threads", std::format("thread{}", t), value) && value == rounds - 1;
		}
		assert_equal(true, all, "and none of the writes is lost from the file");
	}
}

void register_crash_guard_tests(test_registry& tests)
{
	tests.add("Should keep the crash guards for the next launch", should_keep_the_crash_guards_for_the_next_launch);
	tests.add("Should take settings from several threads at once", should_take_settings_from_several_threads_at_once);
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#pragma once

#include <condition_variable>

namespace core::detail
{
	inline constexpr uint64_t ft_ticks_per_second = core::date_t::intervals_per_second;
	inline constexpr uint64_t ft_epoch_to_unix_seconds = core::date_t::offset_1970 / ft_ticks_per_second;

	// Shared by the core event primitive and platform's multi-event wait.
	struct event_state
	{
		std::mutex mutex;
		std::condition_variable cv;
		bool signalled = false;
		bool manual_reset = false;
	};

	// Shared notification channel for multi-event waits (wait_events) so any thread_event::set() wakes
	// waiting threads immediately without a polling sleep loop.
	struct event_wait_hub
	{
		std::mutex mutex;
		std::condition_variable cv;
		std::atomic<uint32_t> waiters{0};
		uint64_t generation = 0;

		static event_wait_hub& get() noexcept
		{
			static auto* const instance = new event_wait_hub;
			return *instance;
		}

		void notify() noexcept
		{
			if (waiters.load(std::memory_order_acquire) == 0) return;
			{
				const std::lock_guard lock(mutex);
				++generation;
			}
			cv.notify_all();
		}
	};
}

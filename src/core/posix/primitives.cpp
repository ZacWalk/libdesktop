// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: core's process-local primitives over POSIX: locks, events, tick counts, UTC time and its calendar, the
// interning arena, debug output and the CPU feature flags. What each Unix answers its own way is asked through the
// seams system.h declares.

#include "libdesktop/core.h"
#include "libdesktop/core/cpu_features.h"
#include "primitives.h"
#include "system.h"

#include <condition_variable>
#include <cstdio>
#include <sys/mman.h>

namespace
{
	// Bit 0: exclusive writer held.
	// Bit 1: at least one thread waiting in atomic::wait.
	// Bits 2..15: queued writers waiting for exclusive ownership (prevents continuous readers starving writers).
	// Bits 16+: active shared reader count.
	constexpr uintptr_t lock_writer_bit = 1u;
	constexpr uintptr_t lock_waiter_bit = 2u;
	constexpr uintptr_t lock_writer_wait_step = 4u;
	constexpr uintptr_t lock_writer_wait_mask = uintptr_t{0x3FFFu} << 2;
	constexpr uintptr_t lock_reader_step = uintptr_t{1u} << 16;
	constexpr uintptr_t lock_reader_mask = ~(lock_reader_step - 1u);

	constexpr int mmap_reserve_flags =
#ifdef MAP_NORESERVE
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
#else
		MAP_PRIVATE | MAP_ANONYMOUS;
#endif
}

std::atomic<size_t> core::static_memory_usage = 0;

uint32_t core::current_thread_id()
{
	return sys::thread_id();
}

core::thread_event::thread_event(const bool manual_reset, const bool initial_state)
{
	create(manual_reset, initial_state);
}

core::thread_event::~thread_event()
{
	delete static_cast<core::detail::event_state*>(_h);
	_h = nullptr;
}

void core::thread_event::create(const bool manual_reset, const bool initial_state)
{
	auto* const state = new core::detail::event_state();
	state->manual_reset = manual_reset;
	state->signalled = initial_state;
	_h = state;
}

void core::thread_event::set() const noexcept
{
	auto* const state = static_cast<core::detail::event_state*>(_h);
	if (state == nullptr) return;

	{
		std::lock_guard lock(state->mutex);
		state->signalled = true;
	}

	if (state->manual_reset) state->cv.notify_all();
	else state->cv.notify_one();
	core::detail::event_wait_hub::get().notify();
}

void core::thread_event::reset() const noexcept
{
	auto* const state = static_cast<core::detail::event_state*>(_h);
	if (state == nullptr) return;

	std::lock_guard lock(state->mutex);
	state->signalled = false;
}

void* core::memory_pool::alloc(const size_t size)
{
	const core::exclusive_lock lock(cs);

	if (base == nullptr)
	{
		auto want = reserve_size;

		while (want >= block_size)
		{
			auto* const p = ::mmap(nullptr, want, PROT_NONE, mmap_reserve_flags, -1, 0);

			if (p != MAP_FAILED)
			{
				base = static_cast<uint8_t*>(p);
				reserved = want;
				break;
			}

			want /= 2;
		}

		if (base == nullptr) return nullptr;
	}

	const auto aligned = (size + alignment - 1) & ~(alignment - 1);
	if (used + aligned > reserved) return nullptr;

	while (used + aligned > committed)
	{
		const auto next = committed + block_size;
		if (next > reserved) return nullptr;
		if (::mprotect(base + committed, block_size, PROT_READ | PROT_WRITE) != 0) return nullptr;
		committed = next;
	}

	auto* const result = base + used;
	used += aligned;
	return result;
}

void core::mutex::ex_lock() const
{
	// Uncontended fast path: no writer held, no readers, no writers already queued.
	auto current = _cs.load(std::memory_order_relaxed);
	if ((current & (lock_writer_bit | lock_reader_mask | lock_writer_wait_mask)) == 0 &&
	    _cs.compare_exchange_weak(current, current | lock_writer_bit, std::memory_order_acquire,
	                              std::memory_order_relaxed))
	{
		return;
	}

	// Register as a waiting writer so newly arriving readers yield until queued writers complete.
	current = _cs.fetch_add(lock_writer_wait_step, std::memory_order_relaxed) + lock_writer_wait_step;

	for (;;)
	{
		if ((current & (lock_writer_bit | lock_reader_mask)) == 0)
		{
			const auto next = (current - lock_writer_wait_step) | lock_writer_bit;
			if (_cs.compare_exchange_weak(current, next, std::memory_order_acquire, std::memory_order_relaxed))
			{
				return;
			}
			continue;
		}

		if ((current & lock_waiter_bit) == 0)
		{
			if (!_cs.compare_exchange_weak(current, current | lock_waiter_bit, std::memory_order_relaxed,
			                               std::memory_order_relaxed))
			{
				continue;
			}
			current |= lock_waiter_bit;
		}

		_cs.wait(current, std::memory_order_relaxed);
		current = _cs.load(std::memory_order_relaxed);
	}
}

void core::mutex::ex_unlock() const
{
	const auto prev = _cs.fetch_and(~(lock_writer_bit | lock_waiter_bit), std::memory_order_release);
	if ((prev & lock_waiter_bit) != 0) _cs.notify_all();
}

bool core::mutex::try_ex_lock() const
{
	auto current = _cs.load(std::memory_order_relaxed);

	while ((current & (lock_writer_bit | lock_reader_mask)) == 0)
	{
		if (_cs.compare_exchange_weak(current, current | lock_writer_bit, std::memory_order_acquire,
		                              std::memory_order_relaxed))
		{
			return true;
		}
	}

	return false;
}

void core::mutex::sh_lock() const
{
	auto current = _cs.load(std::memory_order_relaxed);

	for (;;)
	{
		if ((current & (lock_writer_bit | lock_writer_wait_mask)) == 0)
		{
			if (_cs.compare_exchange_weak(current, current + lock_reader_step, std::memory_order_acquire,
			                              std::memory_order_relaxed))
			{
				return;
			}
			continue;
		}

		if ((current & lock_waiter_bit) == 0)
		{
			if (!_cs.compare_exchange_weak(current, current | lock_waiter_bit, std::memory_order_relaxed,
			                               std::memory_order_relaxed))
			{
				continue;
			}
			current |= lock_waiter_bit;
		}

		_cs.wait(current, std::memory_order_relaxed);
		current = _cs.load(std::memory_order_relaxed);
	}
}

void core::mutex::sh_unlock() const
{
	const auto prev = _cs.fetch_sub(lock_reader_step, std::memory_order_release);
	if ((prev & lock_reader_mask) == lock_reader_step && (prev & lock_waiter_bit) != 0)
	{
		_cs.fetch_and(~lock_waiter_bit, std::memory_order_relaxed);
		_cs.notify_all();
	}
}

#if defined(__x86_64__) || defined(__i386__)
namespace
{
	// __builtin_cpu_init has to run before any __builtin_cpu_supports query, and these are
	// namespace-scope initialisers, so it is sequenced ahead of them here.
	const bool cpu_features_ready = (__builtin_cpu_init(), true);
}

bool core::sse2_supported = true;
bool core::ssse3_supported = cpu_features_ready && __builtin_cpu_supports("ssse3");
bool core::crc32_supported = cpu_features_ready && __builtin_cpu_supports("sse4.2");
bool core::avx2_supported = cpu_features_ready && __builtin_cpu_supports("avx2");
bool core::avx512_supported = cpu_features_ready && __builtin_cpu_supports("avx512f");
bool core::neon_supported = false;
bool core::arm_crc32_supported = false;
#elif defined(__aarch64__)
bool core::sse2_supported = false;
bool core::ssse3_supported = false;
bool core::crc32_supported = false;
bool core::avx2_supported = false;
bool core::avx512_supported = false;
bool core::neon_supported = true;
#if defined(__ARM_FEATURE_CRC32)
bool core::arm_crc32_supported = true;
#else
bool core::arm_crc32_supported = false;
#endif
#else
bool core::sse2_supported = false;
bool core::ssse3_supported = false;
bool core::crc32_supported = false;
bool core::avx2_supported = false;
bool core::avx512_supported = false;
bool core::neon_supported = false;
bool core::arm_crc32_supported = false;
#endif

bool core::has_avx2()
{
	// The build targets an SSE2 baseline, so wider paths are dispatched at
	// runtime exactly as they are on Windows.
	return core::detail::has_avx2();
}

void core::secure_zero(void* ptr, const size_t len)
{
	sys::zero_memory(ptr, len);
}

bool core::generate_random_bytes(uint8_t* buffer, const size_t len)
{
	return sys::random_bytes(buffer, len);
}

void core::debug_output(const std::string_view message)
{
	std::fwrite(message.data(), 1, message.size(), stderr);
}

void core::debug_output(const std::string& message)
{
	debug_output(std::string_view(message));
}

void core::set_thread_description(const std::string_view name)
{
	sys::name_thread(name);
}

core::date_t core::utc_now()
{
	// To the same 100ns tick the file times carry. Truncating this to whole seconds made a file
	// written during the current second later than the scan that had just read it, so every
	// freshly written file reported as needing a re-scan.
	const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
						std::chrono::system_clock::now().time_since_epoch())
	                    .count();
	return core::date_t(core::detail::ft_epoch_to_unix_seconds * core::detail::ft_ticks_per_second +
	                    static_cast<uint64_t>(ns) / 100u);
}

namespace
{
	// Howard Hinnant's proleptic Gregorian calendar conversions (days since 1970-01-01). Avoids Darwin's timegm
	// failing on pre-1900 years and guarantees identical behaviour across every POSIX platform for 1601..30827.
	constexpr int64_t days_from_civil(int64_t y, const unsigned m, const unsigned d) noexcept
	{
		y -= m <= 2;
		const int64_t era = (y >= 0 ? y : y - 399) / 400;
		const auto yoe = static_cast<unsigned>(y - era * 400);
		const unsigned doy = (153u * (m + (m > 2 ? -3u : 9u)) + 2u) / 5u + d - 1u;
		const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
		return era * 146097 + static_cast<int64_t>(doe) - 719468;
	}

	constexpr core::day_t civil_from_days(int64_t z, const int hour, const int minute, const int second) noexcept
	{
		z += 719468;
		const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
		const auto doe = static_cast<unsigned>(z - era * 146097);
		const unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
		const int64_t y = static_cast<int64_t>(yoe) + era * 400;
		const unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
		const unsigned mp = (5u * doy + 2u) / 153u;
		const unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
		const unsigned m = mp + (mp < 10u ? 3u : -9u);
		return {static_cast<int>(y + (m <= 2u)), static_cast<int>(m), static_cast<int>(d), hour, minute, second};
	}
}

core::day_t core::to_date(const uint64_t ts)
{
	const auto seconds = static_cast<int64_t>(ts / core::detail::ft_ticks_per_second) -
	                     static_cast<int64_t>(core::detail::ft_epoch_to_unix_seconds);
	constexpr int64_t seconds_per_day = 86400;
	int64_t days = seconds / seconds_per_day;
	int64_t rem = seconds % seconds_per_day;
	if (rem < 0)
	{
		rem += seconds_per_day;
		--days;
	}
	const int hour = static_cast<int>(rem / 3600);
	const int minute = static_cast<int>((rem % 3600) / 60);
	const int second = static_cast<int>(rem % 60);
	return civil_from_days(days, hour, minute, second);
}

uint64_t core::from_date(const core::day_t& day)
{
	// The fields are checked as the Windows backend's SystemTimeToFileTime checks them, so that a date
	// out of range - a thirteenth month, the 31st of April, the "0000:00:00 00:00:00" a camera writes
	// for no date - is no date on either platform. As on Windows, each field is held in 16 bits and a
	// month or day of 0 reads as 1.
	const auto year = static_cast<uint16_t>(day.year);
	auto month = static_cast<uint16_t>(day.month);
	auto day_of_month = static_cast<uint16_t>(day.day);
	const auto hour = static_cast<uint16_t>(day.hour);
	const auto minute = static_cast<uint16_t>(day.minute);
	const auto second = static_cast<uint16_t>(day.second);

	if (month == 0) month = 1;
	if (day_of_month == 0) day_of_month = 1;

	if (year < 1601 || year > 30827 || month > 12 || hour > 23 || minute > 59 || second > 59) return 0;

	static constexpr uint16_t days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	const auto leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
	if (day_of_month > days_in_month[month - 1] + (month == 2 && leap ? 1 : 0)) return 0;

	const int64_t days = days_from_civil(year, month, day_of_month);
	const int64_t seconds = days * 86400 + static_cast<int64_t>(hour) * 3600 + static_cast<int64_t>(minute) * 60 +
	                        static_cast<int64_t>(second);
	return (static_cast<uint64_t>(seconds) + core::detail::ft_epoch_to_unix_seconds) *
	       core::detail::ft_ticks_per_second;
}

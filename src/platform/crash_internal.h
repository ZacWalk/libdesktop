// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the platform code shared by every backend asks of the crash reporter's: the stack a thread keeps for
// the handler; and what the handler reads without a lock or an allocation - the application's text, the work in
// flight and the end of the log - with the writer it builds a report with. Each backend's handler writes a report
// (posix/crash.cpp, win/crash.cpp), and crash_reports.cpp keeps the text and work and finds, reads, tidies and
// removes the reports a run left.

#pragma once

#include "libdesktop/platform.h"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace platform::detail
{
	// Gives the calling thread a stack of its own for the crash handler, for as long as the thread lives, so a stack
	// overflow is reported as well as any other fault: an alternate signal stack on Linux, and on Windows a guarantee
	// of what is left of the thread's own. A thread libdesktop starts calls it first thing; a thread of the
	// application's has the same from holding a thread_init. Nothing before a reporter is installed, and nothing
	// where the thread already has a stack set aside by someone else.
	void use_crash_stack();

	// Keeps the end of what the log has been given, where the handler can read it without the log's lock, since the
	// file's own buffer is lost with the process. Called with the log's lock held, so it must be quick.
	void keep_log_tail(std::string_view text);

	// The first line of every report, which is how a report is known.
	inline constexpr std::string_view crash_report_title = "libdesktop crash report 1";
	inline constexpr size_t crash_log_tail_bytes = 16 * 1024;

	// A work slot's state is its generation over two bits of phase, so an id kept past the work it named cannot end
	// the work that took the slot next, and a reader can tell that the slot changed under it.
	inline constexpr uint32_t crash_work_free = 0;
	inline constexpr uint32_t crash_work_writing = 1;
	inline constexpr uint32_t crash_work_live = 2;

	struct crash_work_slot
	{
		std::atomic<uint32_t> state;
		uint32_t thread;
		uint32_t length;
		char text[max_crash_work_text];
	};

	struct crash_text_slot
	{
		std::atomic<uint32_t> sequence;
		uint32_t length;
		char text[max_crash_report_text];
	};

	// Everything a handler reads of the application, in static storage, so it exists before the first fault and needs
	// nothing made by it.
	struct crash_shared_state
	{
		// A reporter that writes reports is installed: what crash_reporting says, and what makes work worth keeping.
		std::atomic<bool> reporting;
		crash_text_slot application_text;
		crash_work_slot work[max_crash_work_items];
		std::atomic<uint64_t> log_written;
		char log_ring[crash_log_tail_bytes];
	};

	static_assert(std::is_trivially_destructible_v<crash_shared_state>);
	static_assert(std::atomic<uint32_t>::is_always_lock_free);

	extern crash_shared_state crash_shared;

	// The calling thread as a report names threads: the kernel's thread id on Linux, the thread id on Windows.
	uint32_t crash_thread_id();

	// The application's text as it was set, or nothing where a writer was replacing it each time it was read. Writes at
	// most max_crash_report_text bytes, with no allocation and no lock, so a handler may call it.
	size_t read_crash_text(char* out);

	// Calls put(thread, text, length) for each piece of work in flight that was not replaced while it was read, as a
	// handler may.
	template <typename Put> void read_crash_work(Put&& put)
	{
		char text[max_crash_work_text];

		for (auto& slot : crash_shared.work)
		{
			const auto before = slot.state.load(std::memory_order_acquire);
			if ((before & 3) != crash_work_live) continue;

			const auto thread = slot.thread;
			const auto length = std::min<size_t>(slot.length, sizeof(text));
			std::memcpy(text, slot.text, length);
			std::atomic_thread_fence(std::memory_order_acquire);

			// Taken by other work while it was read: it is not what was in flight.
			if (slot.state.load(std::memory_order_relaxed) != before || length == 0) continue;

			put(thread, static_cast<const char*>(text), length);
		}
	}

	// Calls put(c) for each character of the end of the log, from the first whole line of it, as a handler may.
	template <typename Put> void read_crash_log_tail(Put&& put)
	{
		const auto end = crash_shared.log_written.load(std::memory_order_acquire);
		const auto begin = end > crash_log_tail_bytes ? end - crash_log_tail_bytes : 0;
		auto skipping = begin != 0;

		for (auto at = begin; at < end; ++at)
		{
			const auto c = crash_shared.log_ring[at % crash_log_tail_bytes];

			if (skipping)
			{
				skipping = c != '\n';
				continue;
			}

			put(c);
		}
	}

	// Text a handler builds in a buffer of its own and hands to sink(data, size) as the buffer fills, with no
	// allocation: what writes a report on every backend, each with a sink of its own.
	template <typename Sink> class crash_text_writer
	{
		Sink _sink;
		size_t _used = 0;
		char _last = '\n';
		char _buffer[4096];

	public:
		explicit crash_text_writer(Sink sink) : _sink(sink) {}

		void flush()
		{
			if (_used != 0) _sink(static_cast<const char*>(_buffer), _used);
			_used = 0;
		}

		void put(const char* data, size_t size)
		{
			if (size != 0) _last = data[size - 1];

			while (size != 0)
			{
				if (_used == sizeof(_buffer)) flush();
				const auto take = std::min(size, sizeof(_buffer) - _used);
				std::memcpy(_buffer + _used, data, take);
				_used += take;
				data += take;
				size -= take;
			}
		}

		void put(const std::string_view text) { put(text.data(), text.size()); }

		void decimal(uint64_t value)
		{
			char digits[20];
			size_t count = 0;

			do
			{
				digits[count++] = static_cast<char>('0' + value % 10);
				value /= 10;
			} while (value != 0);

			while (count != 0) put(&digits[--count], 1);
		}

		void signed_decimal(const int64_t value)
		{
			if (value < 0) put("-", 1);
			decimal(value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value));
		}

		void hex(uint64_t value, const size_t min_digits = 1)
		{
			char digits[16];
			size_t count = 0;

			do
			{
				digits[count++] = "0123456789abcdef"[value & 15];
				value >>= 4;
			} while (value != 0 || count < min_digits);

			while (count != 0) put(&digits[--count], 1);
		}

		// Starts what follows on a line of its own.
		void line_end()
		{
			if (_last != '\n') put("\n", 1);
		}

		// The sections every backend's report has after its header, as a handler may write them: the application's
		// text and the work in flight first, so a report cut short still has what the next start needs of it, and the
		// end of the log.
		void shared_sections()
		{
			char text[max_crash_report_text];

			if (const auto length = read_crash_text(text); length != 0)
			{
				put("-- text ");
				decimal(length);
				put("\n");
				put(text, length);
				put("\n");
			}

			read_crash_work([this](const uint32_t thread, const char* work, const size_t length)
			{
				line_end();
				put("-- work ");
				decimal(thread);
				put(" ");
				decimal(length);
				put("\n");
				put(work, length);
				put("\n");
			});

			line_end();
			put("-- log\n");
			read_crash_log_tail([this](const char c) { put(&c, 1); });
			line_end();
		}
	};

	// Makes a report of each `.part` file whose writer died more than a minute ago, removes the oldest beyond the
	// sixteen newest with the minidumps beside them, and the minidumps whose reports are gone.
	void tidy_crash_reports(core::folder_path folder, std::string_view stem);
}

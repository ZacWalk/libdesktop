// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the instance tests of the POSIX backend and of the folder each system keeps instance sockets in share:
// the files a request names, a name no other test uses, and a sender on a thread of its own.

#pragma once

#include "libdesktop/platform.h"

#include <unistd.h>

namespace instance_support
{
	using namespace std::chrono_literals;
	using steady_clock = std::chrono::steady_clock;

	inline std::vector<core::file_path> requested_files()
	{
		return {core::file_path("/home/test user/Pictures/one.jpg"),
		        core::file_path("/mnt/d/caf\xc3\xa9/\xe6\x97\xa5\xe6\x9c\xac.mp4")};
	}

	inline std::string receiver_name()
	{
		static unsigned sequence = 0;
		return std::format("instance-tests-{}-{}", ::getpid(), ++sequence);
	}

	// What the UI thread does between its events, until the other thread has what it waited for.
	template <typename Done> void pump_until(Done done)
	{
		const auto deadline = steady_clock::now() + 10s;
		while (!done() && steady_clock::now() < deadline) platform::pump_ui_tasks(5ms);
	}

	// Sends from a thread of its own, since the answer needs this one to pump.
	struct sender
	{
		std::atomic_bool answered = false;
		platform::instance_request_result result;
		std::jthread thread;

		sender(const std::string& name, std::vector<core::file_path> files,
		       const std::chrono::milliseconds timeout = 3s)
		{
			thread = std::jthread([this, name, files = std::move(files), timeout]
			{
				result = platform::send_instance_request(name, files, timeout);
				answered = true;
			});
		}

		const platform::instance_request_result& wait()
		{
			pump_until([this] { return answered.load(); });
			thread.join();
			return result;
		}
	};
}

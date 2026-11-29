// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the launch tests of the POSIX backend and of each system's share: a shell script to start, and the file
// a program started with no wait leaves for a test to read.

#pragma once

#include "libdesktop/platform.h"
#include "platform/test_support.h"

namespace launch_support
{
	inline core::file_path make_script(const core::folder_path folder, const std::string_view name,
	                                   const std::string_view body)
	{
		const auto path = folder.combine_file(name);
		write_test_file(path, std::format("#!/bin/sh\n{}\n", body));
		std::filesystem::permissions(platform::to_stream_path(path), std::filesystem::perms::owner_exec,
		                             std::filesystem::perm_options::add);
		return path;
	}

	// What a program started with no wait leaves for a test to read: once it is there, and has something in it.
	inline std::optional<std::string> wait_for_file(const core::file_path path)
	{
		for (auto waited = 0; waited < 200; ++waited)
		{
			if (platform::exists(path) && platform::file_attributes(path).size > 0)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
				return read_test_file(path);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(25));
		}
		return std::nullopt;
	}
}

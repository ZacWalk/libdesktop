// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the POSIX backend's desktop services share between translation units and with their tests: the
// folder that holds instance locks and sockets, and the parsers behind run and open.

#pragma once

#include "libdesktop/platform.h"

namespace platform::posix_detail
{
	// FNV-1a, which names a lock or socket file from the text it stands for.
	inline uint64_t name_hash(const std::string_view name)
	{
		uint64_t result = 1469598103934665603ull;
		for (const auto byte : name)
		{
			result ^= static_cast<unsigned char>(byte);
			result *= 1099511628211ull;
		}
		return result;
	}

	// Whether a path is a folder this user owns - a link to one only where follow_link - and, where require_private,
	// one no other user may use.
	bool owned_folder(const std::string& path, bool follow_link, bool require_private);

	// Where this user's instance locks and sockets go (instance.cpp): the login session's folder where the system has
	// one, and else a private folder in /tmp. Empty when no folder only this user can use can be had.
	std::string runtime_folder();

	// The socket a receiver of `name` listens on, or empty where there is no runtime folder or the path is too long
	// for a socket (instance.cpp).
	std::string instance_socket_path(std::string_view name);

	// The words of a command line by POSIX shell quoting, none of the expansions; nothing where a quote is left open
	// (launch.cpp).
	std::optional<std::vector<std::string>> split_command_line(std::string_view text);

	// The file:// URL naming a path, percent-encoded as a desktop's handler reads it (launch.cpp).
	std::string file_url(std::string_view path);
}

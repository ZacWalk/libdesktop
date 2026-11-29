// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The seams of the libcurl web client that the suite reaches without a network: what counts as a
// connection, a download from a host the test names, and the client's timeouts.

#pragma once

#include "libdesktop/platform.h"

struct ifaddrs;

namespace platform::posix_detail
{
	// True when an interface is up and running, is not the loopback, and carries an address a packet can
	// leave by: not the link-local one every interface gets, and not the unspecified one.
	bool has_online_interface(const ifaddrs* interfaces);

	// What download_and_verify does once it has a host, into a folder of the caller's choosing.
	void download_and_verify_to(const web_host_ptr& host, std::string_view file_name, const core::folder_path& folder,
	                            const std::function<void(core::file_path)>& complete);

	// A transfer that does not connect within `connect_seconds`, or moves no data for `stall_seconds`, ends.
	// Zero restores the defaults.
	void test_set_web_timeouts(long connect_seconds, long stall_seconds);
}

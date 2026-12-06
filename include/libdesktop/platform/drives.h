// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drives a machine has, and ejecting them.

#pragma once

#include "libdesktop/platform/file.h"

namespace platform
{
	enum class drive_type
	{
		unknown,
		removable,
		fixed,
		remote,
		cdrom,
		device
	};

	struct drive_t
	{
		drive_type type = drive_type::unknown;
		std::string name;
		std::string vol_name;
		std::string file_system;

		core::file_size used;
		core::file_size free;
		core::file_size capacity;
	};

	using drives = std::vector<drive_t>;
	drives scan_drives();

	// Whether eject can work on this platform: true on Windows, false on Linux, where eject is a stand-in that always
	// fails. scan_drives lists removable drives on both, so an application offers its Eject command only while this is
	// true. It answers for the platform and not for a drive, which only eject answers for.
	bool can_eject();
	bool eject(core::folder_path path);
}

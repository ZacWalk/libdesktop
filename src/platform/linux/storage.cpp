// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Whether the storage behind a folder seeks for free, as the kernel's block layer says of its device in /sys.

#include "libdesktop/platform.h"
#include <fstream>
#include "libdesktop/platform/storage.h"
#include <fstream>

#include <sys/stat.h>
#include <sys/sysmacros.h>

bool platform::storage_probe::seek_free(const core::folder_path folder)
{
	if (!folder.is_qualified()) return false;
	struct stat st{};
	if (::stat(to_file_system_path(folder).c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;

	const auto [at, added] = _volumes.try_emplace(std::format("{}:{}", major(st.st_dev), minor(st.st_dev)), false);
	if (added)
	{
		std::error_code ec;
		auto device = std::filesystem::canonical(std::filesystem::path("/sys/dev/block") / at->first, ec);
		if (ec) return false;
		if (std::filesystem::exists(device / "partition", ec)) device = device.parent_path();
		if (ec) return false;
		std::ifstream rotational(device / "queue" / "rotational");
		int flag = 1;
		at->second = static_cast<bool>(rotational >> flag) && flag == 0;
	}
	return at->second;
}

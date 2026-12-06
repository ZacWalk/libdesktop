// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS drives and network-location detection via getmntinfo / statfs.

#include "libdesktop/platform.h"

#include <sys/mount.h>
#include <sys/param.h>

#include <algorithm>
#include <set>
#include <string>
#include <string_view>

namespace
{
	constexpr std::string_view excluded_types[] = {
		"autofs", "devfs", "nullfs", "synthfs", "volfs", "fdesc", "vmhgfs",
	};

	bool is_excluded(const std::string_view fs_type)
	{
		return std::ranges::find(excluded_types, fs_type) != std::end(excluded_types);
	}

	bool is_user_volume(const std::string_view mount_point, const uint32_t flags)
	{
		if (mount_point == "/") return true;
		if ((flags & MNT_DONTBROWSE) != 0) return false;
		if (!mount_point.starts_with("/Volumes/")) return false;
		const auto rest = mount_point.substr(9);
		return !rest.empty() && !rest.contains('/');
	}

	platform::drive_type classify(const struct statfs& fs)
	{
		const std::string_view type(fs.f_fstypename);
		if ((fs.f_flags & MNT_LOCAL) == 0) return platform::drive_type::remote;
		if (type == "cd9660" || type == "udf") return platform::drive_type::cdrom;
		if ((fs.f_flags & MNT_REMOVABLE) != 0) return platform::drive_type::removable;
		return platform::drive_type::fixed;
	}
}

platform::drives platform::scan_drives()
{
	struct statfs* mounts = nullptr;
	const int count = ::getmntinfo(&mounts, MNT_NOWAIT);
	if (count <= 0 || !mounts) return {};

	platform::drives result;
	std::set<std::string> seen;

	for (int i = 0; i < count; ++i)
	{
		const auto& fs = mounts[i];
		const std::string_view mount_point(fs.f_mntonname);
		const std::string_view fs_type(fs.f_fstypename);

		if (is_excluded(fs_type) || !is_user_volume(mount_point, fs.f_flags)) continue;
		if (!seen.emplace(mount_point).second) continue;

		platform::drive_t drive;
		drive.name = std::string(mount_point);
		drive.file_system = std::string(fs_type);
		drive.type = classify(fs);

		if (mount_point == "/") drive.vol_name = "Macintosh HD";
		else if (mount_point.starts_with("/Volumes/")) drive.vol_name = std::string(mount_point.substr(9));

		if (drive.type != platform::drive_type::remote && fs.f_blocks > 0)
		{
			const auto unit = static_cast<uint64_t>(fs.f_bsize);
			const auto blocks = static_cast<uint64_t>(fs.f_blocks);
			const auto unused = std::min(static_cast<uint64_t>(fs.f_bfree), blocks);
			drive.capacity = core::file_size(blocks * unit);
			drive.free = core::file_size(static_cast<uint64_t>(fs.f_bavail) * unit);
			drive.used = core::file_size((blocks - unused) * unit);
		}

		result.push_back(std::move(drive));
	}

	std::ranges::sort(result, [](const platform::drive_t& left, const platform::drive_t& right)
	{
		if (left.name == "/") return right.name != "/";
		if (right.name == "/") return false;
		return left.name < right.name;
	});

	return result;
}

bool platform::is_network_location(const core::folder_path folder)
{
	if (!folder.is_qualified()) return false;
	struct statfs fs{};
	if (::statfs(to_file_system_path(folder).c_str(), &fs) != 0) return false;
	return (fs.f_flags & MNT_LOCAL) == 0;
}

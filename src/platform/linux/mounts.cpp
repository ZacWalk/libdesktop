// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drives of a Linux machine - the root, a separate home, and the media the user has mounted - chosen from
// the shared mount table, with the size of each local one; and whether a folder is on a network, from the same table.

#include "libdesktop/platform.h"
#include "mount_table.h"

#include <cstdlib>
#include <pwd.h>
#include <sys/statvfs.h>
#include <unistd.h>

namespace
{
	using platform::linux_detail::mount_entry;
	using platform::linux_detail::mount_table;

	enum class place
	{
		none,
		root,
		home,
		media,
		mounted
	};

	// Storage that is still the system's own or holds no user files, wherever it is mounted, beside what
	// is_virtual_mount names: automounts, stacked and image-backed roots, and a desktop session's FUSE services.
	constexpr std::string_view excluded_types[] = {
		"autofs", "overlay",     "overlayfs",       "aufs",          "squashfs",
		"erofs",  "fuse.portal", "fuse.gvfsd-fuse", "fuse.snapfuse", "fuse.lxcfs",
	};

	// What is a local disk or a host's share of one: the file systems whose size is asked for. A FUSE file system is
	// served by a program that may have hung, so none is asked but the block-backed one.
	constexpr std::string_view local_types[] = {
		"ext2",    "ext3",  "ext4",     "xfs",    "btrfs",    "f2fs",     "vfat",  "msdos",    "exfat",
		"ntfs",    "ntfs3", "fuseblk",  "zfs",    "jfs",      "reiserfs", "hfs",   "hfsplus",  "apfs",
		"iso9660", "udf",   "bcachefs", "nilfs2", "ecryptfs", "9p",       "drvfs", "virtiofs",
	};

	bool listed(const std::span<const std::string_view> types, const std::string_view type)
	{
		return std::ranges::find(types, type) != types.end();
	}

	bool is_excluded(const mount_entry& mount)
	{
		return platform::linux_detail::is_virtual_mount(mount) || listed(excluded_types, mount.fs_type);
	}

	// The name of what lies one level below a folder, or nothing for anything deeper or elsewhere.
	std::string_view child_of(const std::string_view path, const std::string_view folder)
	{
		if (!path.starts_with(folder) || path.size() <= folder.size() + 1 || path[folder.size()] != '/') return {};
		const auto name = path.substr(folder.size() + 1);
		return name.find('/') == std::string_view::npos ? name : std::string_view{};
	}

	// Where a mount is one a user thinks of as a drive: the root, a separate home, what the desktop mounts for the user
	// as media, and what is mounted by hand or by WSL one level below /mnt.
	place place_of(const std::string_view mount_point, const std::string_view user)
	{
		if (mount_point == "/") return place::root;
		if (mount_point == "/home" || (!user.empty() && mount_point == std::format("/home/{}", user)))
			return place::home;
		if (!child_of(mount_point, "/mnt").empty()) return place::mounted;
		if (!child_of(mount_point, "/media").empty()) return place::media;
		if (!user.empty() && (!child_of(mount_point, std::format("/media/{}", user)).empty() ||
		                      !child_of(mount_point, std::format("/run/media/{}", user)).empty()))
			return place::media;
		return place::none;
	}

	// A drive is remote by the answer is_network_location gives too, so the drive list and it cannot disagree.
	platform::drive_type type_of(const mount_entry& entry, const place where)
	{
		if (platform::linux_detail::is_network_mount(entry)) return platform::drive_type::remote;
		if (entry.fs_type == "iso9660" || entry.fs_type == "udf") return platform::drive_type::cdrom;
		return where == place::media ? platform::drive_type::removable : platform::drive_type::fixed;
	}

	std::string_view last_component(const std::string_view path)
	{
		return path.substr(path.find_last_of('/') + 1);
	}

	std::string login_name()
	{
		for (const auto* const variable : {"USER", "LOGNAME"})
		{
			const auto* const value = std::getenv(variable);
			if (value && *value) return value;
		}

		std::array<char, 1024> buffer{};
		passwd entry{};
		passwd* found = nullptr;
		if (::getpwuid_r(::geteuid(), &entry, buffer.data(), buffer.size(), &found) == 0 && found)
			return found->pw_name;
		return {};
	}

	bool reads_size(const platform::drive_t& drive)
	{
		return drive.type != platform::drive_type::remote && listed(local_types, drive.file_system);
	}

	void read_size(platform::drive_t& drive)
	{
		struct statvfs info{};
		if (::statvfs(drive.name.c_str(), &info) != 0 || info.f_blocks == 0) return;
		const auto unit = static_cast<uint64_t>(info.f_frsize ? info.f_frsize : info.f_bsize);
		const auto blocks = static_cast<uint64_t>(info.f_blocks);
		const auto unused = std::min(static_cast<uint64_t>(info.f_bfree), blocks);

		// As on Windows: what the caller may use is the free space, and the rest of the total is used.
		drive.capacity = core::file_size(blocks * unit);
		drive.free = core::file_size(static_cast<uint64_t>(info.f_bavail) * unit);
		drive.used = core::file_size((blocks - unused) * unit);
	}

	// The drives of a mount table, with no size read.
	platform::drives list_drives(const mount_table& table, const std::string_view user)
	{
		struct candidate
		{
			place where;
			platform::drive_t drive;
		};
		std::vector<candidate> found;
		std::set<std::pair<dev_t, std::string_view>> seen;

		for (const auto& entry : table.mounts)
		{
			if (is_excluded(entry)) continue;

			const auto where = place_of(entry.mount_point, user);
			if (where == place::none) continue;

			// A later mount at the same place covers an earlier one, and it is the one a path there reaches.
			if (table.find(entry.mount_point) != &entry) continue;

			// The same part of the same file system mounted twice is one drive.
			if (!seen.emplace(entry.device, entry.root).second) continue;

			platform::drive_t drive;
			drive.type = type_of(entry, where);
			drive.name = entry.mount_point;
			drive.file_system = entry.fs_type;

			// The desktop names a medium's folder after its label.
			if (where == place::media) drive.vol_name = last_component(entry.mount_point);
			found.push_back({where, std::move(drive)});
		}

		std::ranges::sort(found, [](const candidate& left, const candidate& right)
		{
			const auto rank = [](const place where)
			{
				return where == place::root ? 0 : where == place::home ? 1 : 2;
			};
			return rank(left.where) != rank(right.where) ? rank(left.where) < rank(right.where)
			                                             : left.drive.name < right.drive.name;
		});

		platform::drives result;
		result.reserve(found.size());
		for (auto& item : found) result.push_back(std::move(item.drive));
		return result;
	}
}

platform::drives platform::linux_detail::parse_mountinfo(const std::string_view mountinfo, const std::string_view user)
{
	return list_drives(parse_mount_table(mountinfo), user);
}

// Called from the UI thread at start-up and from workers, so it asks the size of local file systems only: asking one
// on a server, or served by a program, can wait for as long as the server is gone.
platform::drives platform::scan_drives()
{
	auto result = list_drives(linux_detail::read_mount_table(), login_name());
	for (auto& drive : result)
	{
		if (reads_size(drive)) read_size(drive);
	}
	return result;
}

// Asking the mount table is free of the wait this exists to avoid: statfs on a hung network mount blocks, and reading
// /proc/self/mountinfo does not.
bool platform::is_network_location(const core::folder_path folder)
{
	return linux_detail::is_network_path(*linux_detail::cached_mount_table(), folder.text());
}

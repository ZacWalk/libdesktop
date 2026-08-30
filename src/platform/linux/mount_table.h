// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The kernel's mount table, read from /proc/self/mountinfo for everything on Linux that asks what a path is
// on - the Trash, the drive list and is_network_location - with the one answer to which mounts are networks, Windows
// drives or memory, so that what those three say of a mount cannot disagree.

#pragma once

#include "libdesktop/platform.h"

#include <sys/types.h>

namespace platform::linux_detail
{
	// One line of /proc/self/mountinfo.
	struct mount_entry
	{
		dev_t device = 0;
		// Where the mount starts within its file system: a device and root mounted twice are one place seen twice.
		std::string root;
		std::string mount_point;
		std::string fs_type;
		std::string source;
		// The mount's options, then its file system's: WSL marks a Windows drive in the second.
		std::string options;
	};

	struct mount_table
	{
		std::vector<mount_entry> mounts;

		// The mount a path is on: the one whose mount point is the longest prefix of it by whole components, and of
		// two at one point the later, which covers the earlier. Null when none matches.
		const mount_entry* find(std::string_view path) const;
	};

	mount_table parse_mount_table(std::string_view text);
	mount_table read_mount_table();
	// The table as it was up to two seconds ago, for a question asked in a loop, which would otherwise read and parse
	// the file for each answer. A delete reads it afresh.
	std::shared_ptr<const mount_table> cached_mount_table();

	// Stands in for /proc/self/mountinfo while set, and the cache is bypassed.
	extern std::optional<std::string> test_mountinfo;

	// Whether a path is the directory or below it, by whole components: /mnt/cc is not within /mnt/c.
	bool path_is_within(std::string_view path, std::string_view directory);
	// The path made absolute and normal by its text alone, so a symbolic link in it is not followed: an answer for a
	// question, never for an operation. Empty for no path, or one that cannot be made absolute.
	std::string lexical_absolute(std::string_view path);

	// Whether reaching the mount may wait on a network. A WSL drive is local, whatever the Windows side holds, unless
	// it is mounted from a UNC path. A FUSE file system is one only where it is a known remote client, such as sshfs or
	// rclone, as in systemd's fstype_is_network: the local ones - gocryptfs, mergerfs, an AppImage's own mount - are
	// common, and counting them would take their Trash away and show their drives as network ones.
	bool is_network_mount(const mount_entry& mount);
	// A drive WSL shows through drvfs or 9p.
	bool is_windows_drive(const mount_entry& mount);
	// A file system of memory or of the kernel - tmpfs, ramfs, proc and the like - rather than of storage: nothing on
	// it outlasts a boot. GIO calls these mounts system internal.
	bool is_virtual_mount(const mount_entry& mount);

	// Whether a path is on a mount that may wait on a network, from its text and the table alone: nothing is asked of
	// the path.
	bool is_network_path(const mount_table& mounts, std::string_view path);

	// The drives a /proc/self/mountinfo text lists for `user`, with no sizes read (mounts.cpp).
	drives parse_mountinfo(std::string_view mountinfo, std::string_view user);
}

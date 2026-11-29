// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Linux Trash under the freedesktop.org Trash specification 1.0: where a trash can be made, the .trashinfo
// written before an item moves, and which items can be trashed, by what mount_table.h says of the mounts they are on.

#pragma once

#include "libdesktop/platform.h"
#include "mount_table.h"

namespace platform::linux_detail
{
	// The error the rename of an item into a trash fails with while it is not zero.
	extern int test_trash_rename_error;

	struct trash_environment
	{
		std::string xdg_data_home;
		std::string home;
		bool flatpak = false;
	};

	// Stands in for the process's environment while set, so a test's trash is not the user's.
	extern std::optional<trash_environment> test_trash_environment;

	trash_environment current_trash_environment();
	// $XDG_DATA_HOME/Trash. In a Flatpak sandbox that variable is the application's own, so it is the host's
	// $HOME/.local/share/Trash, where the desktop's Trash is. Empty when there is no home to put one in.
	std::string home_trash_directory(const trash_environment& environment);

	// The path as the Trash records it: bytes escaped as in a URL, but for the separators.
	std::string percent_encode_path(std::string_view path);

	// A trash directory, which holds files/ and info/. Path in each .trashinfo is relative to top_directory for a
	// trash made at a top directory, and absolute where it is empty, as in the home trash.
	struct trash_directory
	{
		std::string path;
		std::string top_directory;
	};

	struct trash_lookup
	{
		std::string path;
		int error = 0;
	};

	// The user's trash at a top directory: $topdir/.Trash/$uid where an administrator made $topdir/.Trash with the
	// sticky bit and no symbolic link, else $topdir/.Trash-$uid. Without create it answers whether one could be used
	// or made, and makes nothing.
	trash_lookup top_directory_trash(std::string_view top_directory, bool create);

	// Moves an item whose directory is canonical into the trash: its .trashinfo is created first, under a name nothing
	// in the trash has, and removed again if the rename fails.
	file_op_result move_into_trash(const trash_directory& trash, std::string_view item);

	// Whether an item can be trashed, from the path and the mount table alone: a mount may be a network's, and nothing
	// on it is asked. The exception is the .Trash of a local mount's top directory, which is looked at.
	bool can_trash(const mount_table& mounts, const trash_environment& environment, std::string_view path);
	// Moves the item to the home trash if it shares that trash's file system, else to its own top directory's. Nothing
	// is copied: where no trash can be made on its file system, the item cannot be trashed.
	file_op_result trash_item(const mount_table& mounts, const trash_environment& environment, std::string_view path);

	// What one delete_items needs of the Trash: the mounts, read once, and what the mode does with an item that cannot
	// be trashed.
	class trash_session
	{
	public:
		explicit trash_session(delete_mode mode);

		// Trashes the item as the mode asks. The result settles the item - it is in the Trash, or it must not be
		// destroyed and could not be moved - and is empty when the caller is to destroy it.
		std::optional<file_op_result> move(std::string_view path);

	private:
		delete_mode _mode;
		mount_table _mounts;
		trash_environment _environment;
		bool _logged = false;
	};
}

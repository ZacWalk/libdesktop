// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the file code both backends share (files.cpp) asks of each backend's file system: a path made
// canonical, the error a file call last reported, an atomic writer's stage, and what a token holds. Windows answers in
// win/file_io.cpp and win/platform.cpp, POSIX in posix/services.cpp and posix/files.cpp.

#pragma once

#include "libdesktop/platform.h"

namespace platform::detail
{
	// The path made absolute, its "." and ".." resolved and its links followed as far as it exists, spelled as the file
	// system spells it: what canonical_path answers and is_path_within compares.
	std::string canonical_text(std::string_view path);

	// What the last file call on this thread failed with, as a result carrying the system's error: already_exists where
	// a name was taken. A message given replaces the system's text.
	file_op_result last_file_error(std::string message = {});

	// A new file at path, held open for reading and writing as a token move_file and delete_file take - on Windows
	// shared with readers alone. It is empty, or where copy_of names a file, a copy of it with the attributes and times
	// a copy carries, positioned at its end. Null where it cannot be made, with result saying why: already_exists where
	// the name is taken, having made nothing.
	file_ptr create_stage(const core::file_path& path, const core::file_path& copy_of, file_op_result& result);

	// What a token from open_file_lock holds, read through the token rather than by name: presence unknown where it
	// cannot be read. regular is false for a folder, a link, or anything else that is not a plain file. named is
	// whether the token's name still holds its file: always on Windows, where nothing renames or deletes a file such a
	// token holds, and on POSIX only until another rename or unlink takes the name from it.
	struct held_file
	{
		file_attributes_t attributes;
		bool regular = false;
		bool named = false;
	};

	held_file describe_held(const file_ptr& token);
}

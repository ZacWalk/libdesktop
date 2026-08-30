// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the SDL clipboard and the files dropped on a window share, with each other and with their tests: the
// names SDL gives text and pictures, the paths a clipboard lists, and the data objects a paste and a drop answer with.

#pragma once

#include "libdesktop/platform.h"

namespace platform::sdl_detail
{
	// The paths as text, under the names SDL gives its own text: UTF8_STRING is what X11 clients ask for.
	inline constexpr std::string_view mime_text_utf8 = "text/plain;charset=utf-8";
	inline constexpr std::string_view mime_text = "text/plain";
	inline constexpr std::string_view mime_utf8_string = "UTF8_STRING";
	inline constexpr std::string_view mime_png = "image/png";
	inline constexpr std::string_view mime_bmp = "image/bmp";

	// A path as the lists of files keep it: absolute, with no trailing separator but a root's, and spelt as
	// core::file_path reads it back, so a name with a backslash - which core takes for a separator - is none.
	std::optional<core::file_path> file_path_from_native(std::string_view path);

	// The paths a text field takes when files are pasted into it: one to a line, ended LF but the last.
	std::string build_path_text(std::span<const std::string> paths);

	// The paths a clipboard lists for files and folders: the folders first, then the files, as the Windows clipboard
	// lists them. A path that is not absolute is left out, having no file: URI.
	std::vector<std::string> clipboard_paths(const std::vector<core::file_path>& files,
	                                         const std::vector<core::folder_path>& folders);

	// What a clipboard or a drop lists, answered as the Windows data object answers it. A paste and a drop alike work
	// from it: the folders and files it names are told apart by what they are, as the shell does, not by how they
	// were given.
	class file_list_data : public platform::clipboard_data
	{
	public:
		file_list_data(std::vector<core::file_path> paths, bool cut);

		bool has_drop_files() const override;
		bool has_bitmap() const override { return false; }
		description files_description() const override;
		core::file_path first_path() const override;
		std::vector<core::file_path> drop_paths() const override;

		// Copies or moves each path into save_path under a name that is not taken. A move is asked for, or came with a
		// cut and is not told otherwise; a link is a copy. The files made are answered in the order of the paths, a
		// folder among them as the Windows shell answers it, so a caller can set each to what it was made from.
		platform::file_op_result drop_files(core::folder_path save_path, platform::drop_effect effect) override;

		platform::clipboard_bitmap_ptr capture_bitmap() override { return nullptr; }
		platform::file_op_result save_bitmap(core::folder_path, std::string_view, bool) override { return {}; }

	protected:
		// Called when the paths have been moved, for the owner of the list to forget them.
		virtual void moved() {}

	private:
		std::vector<core::file_path> _paths;
		bool _cut = false;
	};
}

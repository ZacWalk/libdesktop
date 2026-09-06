// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The clipboard and dragged files: text, files and pictures put on it and pasted, and the data a paste or a
// drop works from.

#pragma once

#include "libdesktop/platform/file.h"
#include "libdesktop/platform/input.h"

namespace platform
{
	enum class drop_effect
	{
		none,
		copy,
		move,
		link
	};

	class clipboard_bitmap
	{
	public:
		virtual ~clipboard_bitmap() = default;
		virtual file_op_result save(core::folder_path save_path, std::string_view name, bool as_png) = 0;
		// The picture's pixels, a top-down BGRA surface of straight alpha - opaque where the picture came as a bitmap,
		// which carries none - or null where it cannot be decoded.
		virtual core::surface_ptr image() const = 0;
	};

	using clipboard_bitmap_ptr = std::shared_ptr<clipboard_bitmap>;

	class clipboard_data
	{
	public:
		virtual ~clipboard_data() = default;

		struct description
		{
			std::string first_name;
			drop_effect preferred_drop_effect = drop_effect::none;
			int count = 0;
			bool has_readonly = false;
		};

		virtual bool has_drop_files() const = 0;
		virtual bool has_bitmap() const = 0;
		virtual description files_description() const = 0;
		virtual core::file_path first_path() const = 0;
		// Every path the drop carries, in the order it carries them. first_path() answers the one a
		// target that opens a single item needs; a target that appends to a list needs all of them.
		virtual std::vector<core::file_path> drop_paths() const = 0;

		// Copies or moves every path into save_path, under a name that is not taken. An effect of none does what the
		// source preferred - a move for files that were cut, else a copy - and a link is a copy. created_files names
		// each destination, a folder's too, in the order of drop_paths, so a caller can pair them with what was given.
		virtual file_op_result drop_files(core::folder_path save_path, drop_effect effect) = 0;
		virtual clipboard_bitmap_ptr capture_bitmap() = 0;
		virtual file_op_result save_bitmap(core::folder_path save_path, std::string_view name, bool as_png) = 0;
	};

	drop_effect perform_drag(native_window_handle frame_handle, const std::vector<core::file_path>& files,
	                         const std::vector<core::folder_path>& folders);

	using clipboard_data_ptr = std::shared_ptr<clipboard_data>;

	// What the clipboard holds as a paste finds it, taken when this is called; never null, and offering nothing where
	// the clipboard cannot be read. On Linux it is read on the UI thread, with a display open.
	clipboard_data_ptr clipboard();

	// A picture the clipboard offers, made only when a target asks for it, as often as one asks.
	class clipboard_image
	{
	public:
		virtual ~clipboard_image() = default;
		virtual core::sizei dimensions() const = 0;
		// Writes the rows, top first, each dimensions().cx * 4 bytes of blue, green, red and alpha,
		// into pixels, which holds dimensions().cy such rows, zeroed. Throws when it cannot.
		virtual void write_pixels(std::span<uint8_t> pixels) const = 0;
		// The same picture as a PNG file, for a target that takes PNG: a bitmap's target may drop its alpha, and
		// browsers, Office and image editors take PNG first. offers_png says so before anything is encoded; png()
		// throws when it cannot encode one.
		virtual bool offers_png() const { return false; }
		virtual std::vector<uint8_t> png() const { return {}; }
	};

	using clipboard_image_ptr = std::shared_ptr<const clipboard_image>;

	// Puts the files and folders on the clipboard, copied or - with is_move - cut, with the picture beside them; a null
	// image offers none. False where the clipboard cannot be set: on Linux, from any thread but the UI's, with no
	// display open, or with nothing to put.
	bool set_clipboard(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders,
	                   clipboard_image_ptr image, bool is_move);
	bool set_clipboard(std::string_view text);
	std::optional<std::string> clipboard_text();
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The words the platform layer shows or reports, which the application translates and installs.

#pragma once

#include "libdesktop/core.h"

namespace platform
{
	// The messages the platform layer shows or reports, in English as declared. The application holds
	// a set, translates it with the rest of its text and installs it. The defaults name no
	// application; one that wants its name in them sets its own wording before translating.
	struct messages
	{
		core::text_t error_ole_failed = "OleInitialize Failed";
		core::text_t error_atl_direct3d = "Failed to Initialize Direct3d";
		core::text_t error_winsock_failed = "Failed to initialize Winsock";
		core::text_t error_sse2_needed = "This program requires a processor with SSE2.";
		core::text_t error_unsupported_os = "This program requires Windows 7 or newer.";
		core::text_t error_cannot_continue = "This program has a serious problem and cannot continue.";
		core::text_t title_error = "Error";

		// Accelerator labels are installed with the application text because the portable formatter
		// lives in this library and must use the consumer's translations.
		core::text_t keyboard_alt = "alt";
		core::text_t keyboard_back = "back";
		core::text_t keyboard_backspace = "backspace";
		core::text_t keyboard_browser_back = "browser-back";
		core::text_t keyboard_browser_favorites = "browser-favorites";
		core::text_t keyboard_browser_forward = "browser-forward";
		core::text_t keyboard_browser_home = "browser-home";
		core::text_t keyboard_browser_refresh = "browser-refresh";
		core::text_t keyboard_browser_search = "browser-search";
		core::text_t keyboard_browser_stop = "browser-stop";
		core::text_t keyboard_control = "ctrl";
		core::text_t keyboard_del = "del";
		core::text_t keyboard_down = "down";
		core::text_t keyboard_end = "end";
		core::text_t keyboard_enter = "enter";
		core::text_t keyboard_escape = "escape";
		core::text_t keyboard_f1 = "F1";
		core::text_t keyboard_f10 = "F10";
		core::text_t keyboard_f11 = "F11";
		core::text_t keyboard_f12 = "F12";
		core::text_t keyboard_f2 = "F2";
		core::text_t keyboard_f3 = "F3";
		core::text_t keyboard_f4 = "F4";
		core::text_t keyboard_f5 = "F5";
		core::text_t keyboard_f6 = "F6";
		core::text_t keyboard_f7 = "F7";
		core::text_t keyboard_f8 = "F8";
		core::text_t keyboard_f9 = "F9";
		core::text_t keyboard_home = "home";
		core::text_t keyboard_insert = "insert";
		core::text_t keyboard_left = "left";
		core::text_t keyboard_media_next_track = "media-next-track";
		core::text_t keyboard_media_play_pause = "media-play-pause";
		core::text_t keyboard_media_prev_track = "media-prev-track";
		core::text_t keyboard_media_stop = "media-stop";
		core::text_t keyboard_next = "page-down";
		core::text_t keyboard_oem_4 = "[";
		core::text_t keyboard_oem_6 = "]";
		core::text_t keyboard_oem_minus = "-";
		core::text_t keyboard_oem_plus = "+";
		core::text_t keyboard_or = "OR";
		core::text_t keyboard_prior = "page-up";
		core::text_t keyboard_right = "right";
		core::text_t keyboard_shift = "shift";
		core::text_t keyboard_space = "space";
		core::text_t keyboard_tab = "tab";
		core::text_t keyboard_up = "up";
		core::text_t keyboard_volume_down = "volume-down";
		core::text_t keyboard_volume_mute = "volume-mute";
		core::text_t keyboard_volume_up = "volume-up";
		core::text_t menu_add_fmt = "Add '{}'";
		core::text_t menu_undo = "Undo";
		core::text_t menu_cut = "Cut";
		core::text_t menu_copy = "Copy";
		core::text_t menu_paste = "Paste";
		core::text_t menu_delete = "Delete";
		core::text_t menu_select_all = "Select All";
		core::text_t error_same_file = "The source and destination files are the same file.";
		core::text_t error_many_src_1_dest =
			"Multiple file paths were specified in the source buffer, but only one destination file path.";
		core::text_t error_diff_dir =
			"Rename operation was specified but the destination path is a different directory. Use the move operation instead.";
		core::text_t error_src_root_dir = "The source is a root directory, which cannot be moved or renamed.";
		core::text_t error_op_cancelled = "The operation was canceled.";
		core::text_t error_dest_subtree = "The destination is a subtree of the source.";
		core::text_t error_access_denied_src = "Security options denied access to the source.";
		core::text_t error_path_too_deep = "The source or destination path exceeded or would exceed MAX_PATH.";
		core::text_t error_many_dest =
			"The operation involved multiple destination paths, which can fail in the case of a move operation.";
		core::text_t error_invalid_files = "The path in the source or destination or both was invalid.";
		core::text_t error_dest_same_tree = "The source and destination have the same parent folder.";
		core::text_t error_fld_dest_is_file = "The destination path is an existing file.";
		core::text_t error_file_dest_is_fld = "The destination path is an existing folder.";
		core::text_t error_filename_too_long = "The name of the file exceeds MAX_PATH.";
		core::text_t error_dest_is_cd_rom = "The destination is a read-only CD-ROM, possibly unformatted.";
		core::text_t error_dest_is_dvd = "The destination is a read-only DVD, possibly unformatted.";
		core::text_t error_dest_is_cd_record = "The destination is a writable CD-ROM, possibly unformatted.";
		core::text_t error_file_too_large =
			"The file involved in the operation is too large for the destination media or file system.";
		core::text_t error_src_is_cdrom = "The source is a read-only CD-ROM, possibly unformatted.";
		core::text_t error_src_is_dvd = "The source is a read-only DVD, possibly unformatted.";
		core::text_t error_src_is_cd_record = "The source is a writable CD-ROM, possibly unformatted.";
		core::text_t error_max = "MAX_PATH was exceeded during the operation.";
		core::text_t error_unknown = "An unknown error occurred.";
		core::text_t error_on_dest = "An unspecified error occurred on the destination.";
		core::text_t error_dst_root_dir = "Destination is a root directory and cannot be renamed.";
		core::text_t select_folder = "Select Folder...";
		core::text_t error_connect_scanner = "Could not connect to scanner";
		core::text_t error_scanner = "Scanner reported an error";
		core::text_t error_save_image = "Failed to save image.";

		// What the drawn file picker shows. A button's & marks its mnemonic, as every label of a dialog's does; a
		// name ending _fmt is a format string, each {} filled with the text its name says.
		core::text_t picker_open_file = "Open File";
		core::text_t picker_open_files = "Open Files";
		core::text_t picker_save_file = "Save As";
		core::text_t picker_button_open = "&Open";
		core::text_t picker_button_save = "&Save";
		core::text_t picker_button_select = "Select &Folder";
		core::text_t picker_button_cancel = "&Cancel";
		core::text_t picker_button_up = "&Up";
		core::text_t picker_button_replace = "&Replace";
		core::text_t picker_filter_cue = "Filter";
		core::text_t picker_name_label = "Name:";
		core::text_t picker_column_name = "Name";
		core::text_t picker_column_size = "Size";
		core::text_t picker_column_modified = "Modified";
		core::text_t picker_all_files = "All files";
		core::text_t picker_place_home = "Home";
		core::text_t picker_place_desktop = "Desktop";
		core::text_t picker_place_documents = "Documents";
		core::text_t picker_place_downloads = "Downloads";
		core::text_t picker_place_pictures = "Pictures";
		core::text_t picker_place_videos = "Videos";
		core::text_t picker_place_music = "Music";
		core::text_t picker_loading = "Loading...";
		core::text_t picker_empty = "This folder is empty";
		core::text_t picker_no_match = "Nothing matches";
		// A folder picker's folder that holds files and no folders.
		core::text_t picker_no_folders = "No folders in here";
		// The number of folders and then of files a folder holds.
		core::text_t picker_count_fmt = "{} folders, {} files";
		// A path that could not be read, and one that is not there.
		core::text_t picker_cannot_read_fmt = "Cannot read '{}'";
		core::text_t picker_not_found_fmt = "'{}' was not found";
		core::text_t picker_invalid_name = "That is not a name a file can have";
		core::text_t picker_choose_file = "Choose a file to open";
		core::text_t picker_type_name = "Type a name to save as";
		core::text_t picker_replace_title = "Replace File";
		// The name of the file that is already there.
		core::text_t picker_replace_fmt = "'{}' already exists. Do you want to replace it?";

		// The buttons of the drawn message box, named as the system's own are.
		core::text_t message_box_ok = "OK";
		core::text_t message_box_cancel = "Cancel";
		core::text_t message_box_yes = "&Yes";
		core::text_t message_box_no = "&No";
		core::text_t message_box_retry = "&Retry";
	};

	inline std::atomic<const messages*> installed_messages{nullptr};

	// The installed set, or English until the application installs one.
	inline const messages& text()
	{
		static const messages english;
		const auto* const installed = installed_messages.load(std::memory_order_acquire);
		return installed ? *installed : english;
	}

	inline void install_text(const messages* m)
	{
		installed_messages.store(m, std::memory_order_release);
	}
}

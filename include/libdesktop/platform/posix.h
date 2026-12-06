// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the SDL and POSIX backends (Linux and future macOS) offer an application's own tests: the seams that
// stage file, settings and crash failures on purpose, hooks before a copy, claim or replace, and the hook the event
// loop gives the text clipboard. It includes no system header.

#pragma once

#include "libdesktop/core.h"

namespace platform
{
	struct posix_copy_file_test_failures
	{
		size_t max_write_bytes = 0;
		bool interrupt_first_write = false;
		int fail_write_after_calls = -1;
		bool fail_destination_close = false;
	};

	struct posix_move_file_test_failures
	{
		bool rename_no_replace_unsupported = false;
		bool link_unsupported = false;
	};

	enum class posix_settings_test_failure
	{
		none,
		after_open,
		after_write,
		before_replace,
	};

	void test_posix_copy_file_failures(posix_copy_file_test_failures failures);
	void test_posix_clear_copy_file_failures();
	void test_posix_move_file_failures(posix_move_file_test_failures failures);
	void test_posix_clear_move_file_failures();
	void test_posix_settings_failure(posix_settings_test_failure failure);
	int test_posix_settings_save_count();
	void test_posix_reset_settings_save_count();

	extern std::function<void(core::file_path)> test_posix_before_claim_file_path;
	extern std::function<void(core::folder_path)> test_posix_before_claim_folder_path;
	extern std::function<void(core::file_path)> test_posix_before_copy_folder_file_path;
	extern std::function<void()> test_posix_before_settings_replace;

	// Runs `in_handler` in the crash handler once it has claimed the report, before it writes one, and gives the
	// report `watchdog_seconds` instead of ten where that is not 0.
	struct posix_crash_test_options
	{
		void (*in_handler)() = nullptr;
		unsigned watchdog_seconds = 0;
	};
	void test_posix_crash_handler(posix_crash_test_options options);

	// Where clipboard text goes while the event loop holds the display connection: platform::run installs SDL's
	// when it starts and removes it when it ends. Until then there is none.
	void install_text_clipboard(std::function<std::optional<std::string>()> read,
	                            std::function<bool(std::string_view)> write);
}

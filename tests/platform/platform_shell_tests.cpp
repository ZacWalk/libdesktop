// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shell locks, tray publication, whether a drive can be ejected, and unavailable-platform shell contracts.

#include "libdesktop/platform.h"
#include "test.h"

#include <array>
#include <chrono>
#include <format>
#include <thread>

using namespace std::literals;

namespace
{
	void should_report_tray_publication_failure()
	{
		const std::array<uint32_t, 1> pixel = {0xff336699};
#ifdef _WIN32
		platform::test_set_tray_publication_failure(true);
		const auto tray = platform::create_tray_service({pixel, {1, 1}}, "libdesktop-test");
		assert_equal(true, tray != nullptr, "tray service exists");
		if (tray)
		{
			assert_equal(true, tray->available(), "tray window and icon are available");
			assert_equal(true, !tray->diagnostics().empty(), "tray publication reports its failure");
		}
		platform::test_set_tray_publication_failure(false);
#else
		const auto tray = platform::create_tray_service({pixel, {1, 1}}, "libdesktop-test");
		assert_equal(true, tray == nullptr, "Linux reports tray unavailable");
#endif
	}

	void should_hold_instance_lock_until_release()
	{
		const auto name = std::format("platform-shell-tests-{}",
		                              std::chrono::steady_clock::now().time_since_epoch().count());
		{
			auto first = platform::try_lock_instance(name);
			assert_equal(true, first.lock != nullptr, "first instance lock acquired");
			assert_equal(false, first.already_running, "first instance is not a duplicate");
			assert_equal(true, first.error.empty(), "first instance lock has no error");

			auto duplicate = platform::try_lock_instance(name);
			assert_equal(true, duplicate.lock == nullptr, "duplicate instance has no lock object");
			assert_equal(true, duplicate.already_running, "duplicate instance is reported");
			assert_equal(true, duplicate.error.empty(), "duplicate instance has no error");

			platform::instance_lock_result concurrent;
			std::thread contender([&] { concurrent = platform::try_lock_instance(name); });
			contender.join();
			assert_equal(true, concurrent.lock == nullptr, "concurrent instance has no lock object");
			assert_equal(true, concurrent.already_running, "concurrent instance is reported");

			auto different = platform::try_lock_instance(name + "-other");
			assert_equal(true, different.lock != nullptr, "different instance name is independent");
			assert_equal(false, different.already_running, "different instance is not running");
		}

		auto reacquired = platform::try_lock_instance(name);
		assert_equal(true, reacquired.lock != nullptr, "lock can be reacquired after release");
		assert_equal(false, reacquired.already_running, "released lock is no longer running");
		std::thread releaser([lock = std::move(reacquired.lock)]() mutable { lock.reset(); });
		releaser.join();

		for (const std::string invalid : {"", "a b", "a\\b", "a/b", "\xc3\xa9"})
		{
			const auto result = platform::try_lock_instance(invalid);
			assert_equal(true, result.lock == nullptr, "invalid instance has no lock");
			assert_equal(false, result.already_running, "invalid instance is not a duplicate");
			assert_equal(true, !result.error.empty(), "invalid instance reports an error");
		}
		for (const auto& invalid : {std::string(129, 'x'), std::string("a\0b", 3)})
		{
			const auto result = platform::try_lock_instance(invalid);
			assert_equal(true, result.lock == nullptr, "oversize instance has no lock");
			assert_equal(true, !result.error.empty(), "oversize instance reports an error");
		}
	}

	void should_distinguish_system_events()
	{
		assert_equal(true, platform::os_event_type::system_device_change != platform::os_event_type::session_ending,
		             "system event kinds remain distinct");
		assert_equal(true, platform::os_event_type::system_suspending != platform::os_event_type::system_resumed,
		             "suspend and resume remain distinct");
	}

	void should_report_unavailable_shell_services_honestly()
	{
		const auto checker = platform::create_spell_checker();
#ifdef _WIN32
		assert_equal(true, !checker || checker->available(), "Windows checker is available when returned");
#else
		assert_equal(true, checker == nullptr, "Linux checker is unavailable");
#endif
		assert_equal(false, platform::begin_file_drag(nullptr, {}), "empty file drag does not start");
		assert_equal(0, platform::show_choice(nullptr, {}), "empty choice is cancelled");
	}

	// scan_drives lists removable drives on both platforms, so only this answer keeps an application from offering
	// to eject one where eject cannot. Windows is never asked to eject a drive here: what is no drive is refused first.
	void should_answer_whether_a_drive_can_be_ejected()
	{
#ifdef _WIN32
		assert_equal(true, platform::can_eject(), "Windows ejects a removable drive");
		assert_equal(false, platform::eject(core::folder_path("not a drive")), "what is no drive is never ejected");
#else
		assert_equal(false, platform::can_eject(), "Linux has no eject to offer");
		assert_equal(false, platform::eject(core::folder_path("/media/zac/DISK")), "and its stand-in fails");
#endif
	}

	// Each of these commands does nothing where its stand-in answers, so the query alone keeps it out of an interface.
	void should_answer_which_shell_commands_can_work()
	{
#ifdef _WIN32
		constexpr auto expected = true;
#else
		constexpr auto expected = false;
#endif
		assert_equal(expected, platform::can_print(), "printing");
		assert_equal(expected, platform::can_set_desktop_wallpaper(), "the desktop background");
		assert_equal(expected, platform::can_show_file_properties(), "the properties sheet");
		assert_equal(expected, platform::can_scan(), "scanning");
		assert_equal(expected, platform::can_send_mail(), "a mail draft");
#ifndef _WIN32
		assert_equal(false, platform::scan(core::folder_path("/tmp")).success, "the scan stand-in fails");
		assert_equal(true, platform::send_mail({}, {}, {}, {}) == platform::mail_result::failed,
		             "the mail stand-in fails");
#endif
	}

	// The words a delete's question uses for where it sends what it deletes.
	void should_name_the_wastebasket()
	{
		const auto windows = platform::environment().family == platform::os_family::windows;
		assert_equal(windows ? "Recycle Bin"s : "Trash"s, std::string(platform::wastebasket_name()),
		             "the system's own name for it");
	}

	// The theme an application follows: Linux reports no high contrast, and a high-contrast theme's colours are the
	// system's own, which keep text apart from what it is drawn on.
	void should_report_the_desktop_appearance()
	{
		const auto appearance = platform::system_appearance();
		if (platform::environment().family != platform::os_family::windows)
			assert_equal(false, appearance.high_contrast, "Linux reports no high contrast");
		assert_equal(true,
		             platform::system_color_value(platform::system_color::highlight) !=
		                 platform::system_color_value(platform::system_color::highlight_text),
		             "highlighted text stands apart from its highlight");
		assert_equal(true,
		             platform::system_color_value(platform::system_color::window) !=
		                 platform::system_color_value(platform::system_color::window_text),
		             "and a window's text from the window");
		assert_equal(true,
		             platform::system_color_value(platform::system_color::button_face) !=
		                 platform::system_color_value(platform::system_color::button_text),
		             "and a button's from the button");
	}

	// An environment variable is read as UTF-8, and one that is not set, or no name at all, answers none.
	void should_read_environment_variables()
	{
		const auto path = platform::environment_variable("PATH");
		assert_equal(true, path.has_value() && !path->empty(), "the search path is set");
		assert_equal(false, platform::environment_variable("LIBDESKTOP_TEST_VARIABLE_NOBODY_SETS").has_value(),
		             "a variable nobody set is not");
		assert_equal(false, platform::environment_variable("").has_value(), "nor is a variable without a name");
		assert_equal(false, platform::environment_variable("PATH=").has_value(), "nor one whose name holds '='");
	}

	// Whether the session is locked is the system's to say, and it says the same each time it is asked while nothing
	// changes. Where no X11 session is there to ask, Linux answers that it is not.
	void should_answer_whether_the_screen_is_locked()
	{
		const auto first = platform::is_screen_locked();
		assert_equal(first, platform::is_screen_locked(), "the answer holds while nothing changes");
		const auto session = platform::environment_variable("XDG_SESSION_TYPE").value_or("");
		const auto display = platform::environment_variable("DISPLAY").value_or("");
		if (platform::environment().family != platform::os_family::windows &&
		    (session == "wayland" || (session.empty() && display.empty())))
			assert_equal(false, first, "without an X11 session to ask, the screen is not locked");
	}
}

void register_platform_shell_tests(test_registry& tests)
{
	tests.add("Should report tray publication failure"s, should_report_tray_publication_failure);
	tests.add("Should hold instance lock until release"s, should_hold_instance_lock_until_release);
	tests.add("Should distinguish system events"s, should_distinguish_system_events);
	tests.add("Should report unavailable shell services honestly"s, should_report_unavailable_shell_services_honestly);
	tests.add("Should answer whether a drive can be ejected"s, should_answer_whether_a_drive_can_be_ejected);
	tests.add("Should answer which shell commands can work"s, should_answer_which_shell_commands_can_work);
	tests.add("Should name the wastebasket"s, should_name_the_wastebasket);
	tests.add("Should report the desktop appearance"s, should_report_the_desktop_appearance);
	tests.add("Should read environment variables"s, should_read_environment_variables);
	tests.add("Should answer whether the screen is locked"s, should_answer_whether_the_screen_is_locked);
}

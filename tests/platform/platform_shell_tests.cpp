// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The console each system opens in a folder, shell locks, tray publication, whether a drive can be ejected, and
// unavailable-platform shell contracts.

#include "libdesktop/platform.h"
#include "libdesktop/core/base64.h"
#include "test.h"

#include <array>
#include <chrono>
#include <format>
#include <thread>

using namespace std::literals;

namespace
{
	using words = std::vector<std::string>;
	using finder = std::function<core::file_path(std::string_view)>;

	// A system with these programs installed, found by their names.
	finder installed(std::map<std::string, core::file_path, std::less<>> programs)
	{
		return [programs = std::move(programs)](const std::string_view name)
		{
			const auto found = programs.find(name);
			return found != programs.end() ? found->second : core::file_path();
		};
	}

	// Each word on a line of its own, so that a failure shows what a console would have been given.
	std::string lines_of(const std::span<const std::string> given)
	{
		std::string result;
		for (const auto& word : given) result += word + '\n';
		return result;
	}

	// What PowerShell runs for -EncodedCommand: the script's UTF-16LE in base64.
	std::string decoded_command(const std::string_view encoded)
	{
		const auto bytes = base64_decode(encoded);
		std::u16string units;
		for (size_t i = 0; i + 1 < bytes.size(); i += 2) units += static_cast<char16_t>(bytes[i] | (bytes[i + 1] << 8));
		return core::utf16_to_utf8(units);
	}

	// Each system's consoles are planned on every system, so the folders they open in are named without a separator,
	// which every system spells alike.
	core::file_path windows_terminal()
	{
		return core::file_path("C:\\Users\\zac\\AppData\\Local\\Microsoft\\WindowsApps\\wt.exe");
	}

	core::file_path pwsh()
	{
		return core::file_path("C:\\Program Files\\PowerShell\\7\\pwsh.exe");
	}

	core::file_path windows_powershell()
	{
		return core::file_path("C:\\Windows\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
	}

	// Windows Terminal opens the user's default profile in the folder, or PowerShell running the command, given it
	// encoded so that nothing in it is misquoted; a ';' in anything else it is given is escaped, since it would start
	// another of Windows Terminal's own commands.
	void should_plan_a_console_in_windows_terminal()
	{
		const core::folder_path folder("one;two");
		const auto find = installed(
			{{"wt.exe", windows_terminal()}, {"pwsh.exe", pwsh()}, {"powershell.exe", windows_powershell()}});

		const auto plain = platform::plan_terminal(platform::terminal_host::windows, folder, {}, {}, find);
		assert_equal(true, plain.has_value() && plain->exe == windows_terminal(), "Windows Terminal is the console");
		assert_equal_strict(lines_of(words{"-d", "one\\;two"}), lines_of(plain->arguments), "its arguments",
		                    "name the folder, its ';' escaped, and no shell");
		assert_equal(true, plain->working_dir == folder, "and it starts in the folder");

		const auto command = "cd src; Write-Host \"caf\xc3\xa9 \xf0\x9f\x8d\xb0\" 'done'"s;
		const auto run = platform::plan_terminal(platform::terminal_host::windows, folder, command, "Build; test",
		                                         find);
		assert_equal(true, run.has_value() && run->exe == windows_terminal(), "a command runs in Windows Terminal");
		const auto& given = run->arguments;
		assert_equal(9, static_cast<int>(given.size()), "its arguments", "end in the encoded command");
		assert_equal_strict(lines_of(words{"-d", "one\\;two", "--title", "Build\\; test", "--suppressApplicationTitle",
		                                   pwsh().str(), "-NoExit", "-EncodedCommand"}),
		                    lines_of(std::span(given).first(8)), "its arguments",
		                    "name the folder and the tab, and PowerShell 7 to run the command and stay");
		assert_equal_strict(command, decoded_command(given.back()), "the encoded command", "is the command, whole");

		const auto windows_only = installed({{"wt.exe", windows_terminal()}, {"powershell.exe", windows_powershell()}});
		const auto fallback = platform::plan_terminal(platform::terminal_host::windows, folder, "make", {},
		                                              windows_only);
		assert_equal(true, fallback.has_value() && fallback->arguments.size() == 6, "without PowerShell 7");
		assert_equal_strict(windows_powershell().str(), fallback->arguments[2], "the shell", "is Windows PowerShell");
		assert_equal_strict("make", decoded_command(fallback->arguments.back()), "the encoded command", "");

		const auto no_shell = installed({{"wt.exe", windows_terminal()}});
		assert_equal(true,
		             platform::plan_terminal(platform::terminal_host::windows, folder, {}, {}, no_shell).has_value(),
		             "without PowerShell the default profile still opens");
		assert_equal(false,
		             platform::plan_terminal(platform::terminal_host::windows, folder, "make", {}, no_shell)
		                 .has_value(),
		             "but there is no shell to run a command in");
	}

	// Without Windows Terminal, PowerShell is the console, in a window of its own: given a title or a command, it runs
	// them encoded, the title quoted as PowerShell quotes a string, and stays.
	void should_plan_a_console_in_powershell()
	{
		const core::folder_path folder("my project");
		const auto find = installed({{"pwsh.exe", pwsh()}, {"powershell.exe", windows_powershell()}});

		const auto plain = platform::plan_terminal(platform::terminal_host::windows, folder, {}, {}, find);
		assert_equal(true, plain.has_value() && plain->exe == pwsh(), "PowerShell 7 is the console");
		assert_equal_strict(lines_of(words{"-NoExit"}), lines_of(plain->arguments), "its arguments", "keep it open");
		assert_equal(true, plain->working_dir == folder, "and it starts in the folder");

		const auto titled = platform::plan_terminal(platform::terminal_host::windows, folder, {},
		                                            "Zac's \u2019build\u2019", find);
		assert_equal(true, titled.has_value() && titled->arguments.size() == 3, "a title alone is run encoded");
		assert_equal_strict(lines_of(words{"-NoExit", "-EncodedCommand"}),
		                    lines_of(std::span(titled->arguments).first(2)), "its arguments", "");
		assert_equal_strict("$Host.UI.RawUI.WindowTitle = 'Zac''s \u2019\u2019build\u2019\u2019'; ",
		                    decoded_command(titled->arguments.back()), "the script",
		                    "doubles every quote PowerShell ends a string at");

		const auto windows_only = installed({{"powershell.exe", windows_powershell()}});
		const auto run = platform::plan_terminal(platform::terminal_host::windows, folder, "dir; make", "Build",
		                                         windows_only);
		assert_equal(true, run.has_value() && run->exe == windows_powershell(), "Windows PowerShell stands in for 7");
		assert_equal(3, static_cast<int>(run->arguments.size()), "its arguments", "end in the encoded command");
		assert_equal_strict("$Host.UI.RawUI.WindowTitle = 'Build'; dir; make", decoded_command(run->arguments.back()),
		                    "the script", "names the window, then runs the command");

		assert_equal(false,
		             platform::plan_terminal(platform::terminal_host::windows, folder, "make", {}, installed({}))
		                 .has_value(),
		             "nothing is planned where no console is installed");
	}

	// A command runs in sh, which hands over to the user's own shell once it ends, so the console stays open: after a
	// line break, not a ';', so a command ending in '&' or a comment does the same.
	constexpr auto linux_command = "make # all";
	constexpr auto linux_script = "make # all\nexec \"${SHELL:-sh}\"";

	// Each console Linux's desktops install, by the options it reads, when it is the only one installed.
	void should_plan_each_linux_console()
	{
		const core::folder_path folder("it's here");
		const struct
		{
			std::string_view console;
			words arguments;
		} cases[] = {
			{"x-terminal-emulator", {"-T", "Build", "-e", "sh", "-c", linux_script}},
			{"gnome-terminal", {"--working-directory=it's here", "--", "sh", "-c", linux_script}},
			{"konsole", {"--workdir", "it's here", "-e", "sh", "-c", linux_script}},
			{"xfce4-terminal", {"--working-directory=it's here", "--title=Build", "-x", "sh", "-c", linux_script}},
			{"kitty", {"--directory", "it's here", "--title", "Build", "sh", "-c", linux_script}},
			{"alacritty", {"--working-directory", "it's here", "--title", "Build", "-e", "sh", "-c", linux_script}},
			{"wezterm", {"start", "--cwd", "it's here", "--", "sh", "-c", linux_script}},
			{"foot", {"--working-directory=it's here", "--title=Build", "sh", "-c", linux_script}},
			{"xterm", {"-T", "Build", "-e", "sh", "-c", linux_script}},
		};
		for (const auto& [console, arguments] : cases)
		{
			const core::file_path exe(std::format("/usr/bin/{}", console));
			const auto plan = platform::plan_terminal(platform::terminal_host::linux_, folder, linux_command, "Build",
			                                          installed({{std::string(console), exe}}));
			assert_equal(true, plan.has_value() && plan->exe == exe, console, "is the console");
			assert_equal_strict(lines_of(arguments), lines_of(plan->arguments), console, "is told what to run");
			assert_equal(true, plan->working_dir == folder, console, "and starts in the folder");
		}
	}

	// $TERMINAL comes first where it is installed, by name or path, read as the console its name says - one no list
	// holds as xterm - then the Debian alternative, then the desktops' own; without a command the shell's words are
	// left off.
	void should_plan_the_linux_console_the_user_chose()
	{
		const core::folder_path folder("my project");
		const core::file_path gnome("/usr/bin/gnome-terminal");
		const core::file_path alternative("/usr/bin/x-terminal-emulator");
		const core::file_path kitty("/usr/bin/kitty");
		const core::file_path own_kitty("/opt/consoles/kitty");
		const core::file_path chosen("/opt/consoles/my-console");
		const auto find = installed({{"gnome-terminal", gnome},
		                             {"x-terminal-emulator", alternative},
		                             {"kitty", kitty},
		                             {"/opt/consoles/kitty", own_kitty},
		                             {"/opt/consoles/my-console", chosen}});
		const auto plan =
			[&](const std::string_view command, const std::string_view title, const std::string_view preferred)
		{
			return platform::plan_terminal(platform::terminal_host::linux_, folder, command, title, find, preferred);
		};

		const auto first = plan({}, {}, {});
		assert_equal(true, first.has_value() && first->exe == alternative, "the Debian alternative comes first");
		assert_equal_strict("", lines_of(first->arguments), "its arguments", "are none without a title or command");

		const auto named = plan(linux_command, {}, "kitty");
		assert_equal(true, named.has_value() && named->exe == kitty, "$TERMINAL by name comes before it");
		assert_equal_strict(lines_of(words{"--directory", "my project", "sh", "-c", linux_script}),
		                    lines_of(named->arguments), "its arguments", "are kitty's own");

		const auto by_path = plan(linux_command, {}, "/opt/consoles/kitty");
		assert_equal(true, by_path.has_value() && by_path->exe == own_kitty, "and by path");
		assert_equal_strict(lines_of(named->arguments), lines_of(by_path->arguments), "its arguments",
		                    "are those of the console its file is named for");

		const auto unknown = plan(linux_command, "Build", "/opt/consoles/my-console");
		assert_equal(true, unknown.has_value() && unknown->exe == chosen, "a console no list holds is started too");
		assert_equal_strict(lines_of(words{"-T", "Build", "-e", "sh", "-c", linux_script}),
		                    lines_of(unknown->arguments), "its arguments", "are xterm's");

		const auto missing = plan({}, {}, "no-such-console");
		assert_equal(true, missing.has_value() && missing->exe == alternative,
		             "$TERMINAL not installed is passed over");

		const auto without = platform::plan_terminal(platform::terminal_host::linux_, folder, {}, "Build",
		                                             installed({{"gnome-terminal", gnome}}));
		assert_equal(true, without.has_value(), "gnome-terminal opens without a command");
		assert_equal_strict(lines_of(words{"--working-directory=my project"}), lines_of(without->arguments),
		                    "its arguments", "name the folder alone, gnome-terminal taking no title");

		assert_equal(false,
		             platform::plan_terminal(platform::terminal_host::linux_, folder, linux_command, {}, installed({}),
		                                     "kitty")
		                 .has_value(),
		             "nothing is planned where no console is installed");
	}

	// Terminal opens the folder through open; a command goes through AppleScript, which types it into a new window's
	// shell after changing to the folder, both quoted for the shell and then for the script's string.
	void should_plan_a_console_in_macos_terminal()
	{
		const core::folder_path folder("it's here");
		const core::file_path open("/usr/bin/open");
		const core::file_path osascript("/usr/bin/osascript");
		const auto find = installed({{"open", open}, {"osascript", osascript}});

		const auto plain = platform::plan_terminal(platform::terminal_host::macos, folder, {}, "Build", find);
		assert_equal(true, plain.has_value() && plain->exe == open, "open starts Terminal");
		assert_equal_strict(lines_of(words{"-a", "Terminal", "it's here"}), lines_of(plain->arguments), "its arguments",
		                    "name Terminal and the folder");
		assert_equal(true, plain->working_dir == folder, "and it starts in the folder");

		const auto run = platform::plan_terminal(platform::terminal_host::macos, folder, R"(echo "done" \ ok)", {},
		                                         find);
		assert_equal(true, run.has_value() && run->exe == osascript, "a command runs through AppleScript");
		assert_equal_strict(lines_of(words{"-e", R"(tell application "Terminal")", "-e", "activate", "-e",
		                                   R"(do script "cd 'it'\\''s here' && echo \"done\" \\ ok")", "-e",
		                                   "end tell"}),
		                    lines_of(run->arguments), "its script", "types the command into Terminal's shell");

		assert_equal(false,
		             platform::plan_terminal(platform::terminal_host::macos, folder, "make", {},
		                                     installed({{"open", open}}))
		                 .has_value(),
		             "nothing is planned for a command without osascript");
		assert_equal(false,
		             platform::plan_terminal(platform::terminal_host::macos, folder, {}, {}, installed({})).has_value(),
		             "nor for a folder without open");
	}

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
#if defined(_WIN32) || defined(__APPLE__)
		assert_equal(true, !checker || checker->available(), "checker is available when returned");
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
#if defined(_WIN32) || defined(__APPLE__)
		assert_equal(true, platform::can_eject(), "platform ejects a removable drive");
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
		assert_equal(expected, platform::can_show_file_properties(), "the properties sheet");
		assert_equal(expected, platform::can_send_mail(), "a mail draft");
#ifndef _WIN32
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
	tests.add("Should plan a console in Windows Terminal"s, should_plan_a_console_in_windows_terminal);
	tests.add("Should plan a console in PowerShell"s, should_plan_a_console_in_powershell);
	tests.add("Should plan each Linux console"s, should_plan_each_linux_console);
	tests.add("Should plan the Linux console the user chose"s, should_plan_the_linux_console_the_user_chose);
	tests.add("Should plan a console in macOS Terminal"s, should_plan_a_console_in_macos_terminal);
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

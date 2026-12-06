// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Starting programs as Linux shows it: what /proc says of a program started with run - that it leaves no
// zombie and leads a session of its own with nothing inherited - and what open hands xdg-open, or does where there is
// none.

#include "desktop_internal.h"
#include <fstream>
#include <sstream>
#include "platform/posix/environment_override.h"
#include <fstream>
#include <sstream>
#include "platform/posix/launch_support.h"
#include <fstream>
#include <sstream>
#include "platform/test_support.h"
#include <fstream>
#include <sstream>
#include "test.h"
#include <fstream>
#include <sstream>

#include <unistd.h>

using namespace std::chrono_literals;
using namespace launch_support;

namespace
{
	// The children of this process that have ended and not been waited for.
	size_t zombie_children()
	{
		size_t count = 0;
		std::error_code error;
		for (const auto& entry : std::filesystem::directory_iterator("/proc", error))
		{
			const auto name = entry.path().filename().string();
			if (name.empty() || !std::ranges::all_of(name, [](const char c) { return c >= '0' && c <= '9'; })) continue;

			std::ifstream stat(entry.path() / "stat");
			std::string line;
			std::getline(stat, line);

			// The state and the parent follow the command, which may hold spaces and parentheses itself.
			const auto close = line.rfind(')');
			if (close == std::string::npos || close + 2 >= line.size()) continue;
			std::istringstream rest(line.substr(close + 2));
			char state = 0;
			int parent = 0;
			rest >> state >> parent;
			if (state == 'Z' && parent == ::getpid()) ++count;
		}
		return count;
	}

	void should_start_a_program_detached()
	{
		const auto before = zombie_children();
		assert_equal(true, platform::run("/bin/true"), "a program is started by its path");
		assert_equal(true, platform::run("true"), "and by its name");
		assert_equal(true, platform::run(core::file_path("/bin/true"), "true --version"), "and by an executable");
		for (auto i = 0; i < 4; ++i) platform::run("/bin/true");

		// Each ended at once, and none is left for a wait that nothing makes.
		for (auto waited = 0; waited < 200 && zombie_children() > before; ++waited) std::this_thread::sleep_for(25ms);
		assert_equal(true, zombie_children() <= before, "no program leaves a zombie");
	}

	void should_start_a_program_in_a_session_of_its_own()
	{
		const auto folder = temps.next_folder("run-session");
		const auto record = folder.combine_file("record.txt");
		const auto script = make_script(folder, "session.sh",
		                                std::format(R"script(read -r stat < /proc/$$/stat; set -- $stat
identity="$1 $6"; in=$(readlink /proc/$$/fd/0); out=$(readlink /proc/$$/fd/1); err=$(readlink /proc/$$/fd/2)
printf '%s\n' "$identity" "$in" "$out" "$err" > '{}')script",
		                                            record.str()));

		assert_equal(true, platform::run(script, std::format("\"{}\"", script.str())), "the script is started");
		const auto text = wait_for_file(record);
		assert_equal(true, text.has_value(), "and runs");

		std::istringstream lines(text.value_or(""));
		std::string identity, input, output, error;
		std::getline(lines, identity);
		std::getline(lines, input);
		std::getline(lines, output);
		std::getline(lines, error);

		// A session whose leader is the program itself: it has no terminal to be hung up with.
		const auto space = identity.find(' ');
		assert_equal(true, space != std::string::npos && identity.substr(0, space) == identity.substr(space + 1),
		             "the program leads a session of its own");
		assert_equal_strict("/dev/null", input, "its input", "is nothing");
		assert_equal_strict("/dev/null", output, "its output", "goes nowhere");
		assert_equal_strict("/dev/null", error, "its errors", "go nowhere");
	}

	void should_hand_a_location_to_the_desktops_handler()
	{
		const auto handler_folder = temps.next_folder("open-handler");
		const auto record = handler_folder.combine_file("record.txt");
		make_script(handler_folder, "xdg-open", std::format("printf '%s\\n' \"$#\" \"$1\" > '{}'", record.str()));

		const auto folder = temps.next_folder("open-files");
		const auto picture = folder.combine("My Pictures").combine_file("caf\xc3\xa9 #1.jpg");
		platform::create_folder(folder.combine("My Pictures"));
		write_test_file(picture, "picture");
		const auto prefix = platform::posix_detail::file_url(folder.text());
		const std::string expected = prefix + "/My%20Pictures/caf%C3%A9%20%231.jpg";

		const environment_override path("PATH", std::string(handler_folder.text()).c_str());
		const auto read = [&](const std::string_view expected_text)
		{
			const auto text = wait_for_file(record);
			platform::delete_file(record);
			return text.value_or("") == expected_text;
		};

		assert_equal(true, platform::open(picture), "a file is opened");
		assert_equal(true, read(std::format("1\n{}\n", expected)), "by its URL, as one argument");
		assert_equal(true, platform::open(std::string_view(picture.str())), "a path is opened");
		assert_equal(true, read(std::format("1\n{}\n", expected)), "by its URL as well");
		assert_equal(true, platform::open("https://example.com/a b?c=d#e"), "an address is opened");
		assert_equal(true, read("1\nhttps://example.com/a b?c=d#e\n"), "as it is");
		assert_equal(true, platform::open("mailto:someone@example.com"), "so is a mail address");
		assert_equal(true, read("1\nmailto:someone@example.com\n"), "as it is too");

		assert_equal(false, platform::open(folder.combine_file("missing.jpg")), "a file that is not there");
		assert_equal(false, platform::open("--version"), "what cannot be taken for a path is not an option");
		assert_equal(false, platform::open(""), "nothing");
		assert_equal(false, platform::open(core::file_path()), "an empty path");
		std::this_thread::sleep_for(100ms);
		assert_equal(false, platform::exists(record), "none of them reached the handler");
	}

	void should_not_open_without_a_handler()
	{
		const auto folder = temps.next_folder("open-no-handler");
		const auto picture = folder.combine_file("picture.jpg");
		write_test_file(picture, "picture");

		const environment_override path("PATH", std::string(folder.text()).c_str());
		assert_equal(false, platform::open(picture), "a file is not opened where xdg-open is not installed");
		assert_equal(false, platform::open("https://example.com/"), "nor an address");
	}

	// The console open_terminal plans starts in the folder with the words planned for it: here a stand-in for xterm,
	// the only console on PATH, and then for one $TERMINAL names, each recording where it started and what it was given.
	void should_open_a_console_in_a_folder()
	{
		const auto programs = temps.next_folder("console-programs");
		const auto record = programs.combine_file("record.txt");
		const auto body = std::format(R"sh(printf '%s\n' "$(pwd -P)" "$@" > '{}')sh", record.str());
		make_script(programs, "xterm", body);
		const auto chosen = make_script(temps.next_folder("console-chosen"), "my-console", body);

		const auto folder = temps.next_folder("console's folder");
		const auto started_in = std::filesystem::canonical(platform::to_stream_path(folder)).string();
		const environment_override path("PATH", std::string(programs.text()).c_str());
		const auto read = [&]
		{
			const auto text = wait_for_file(record);
			platform::delete_file(record);
			return text.value_or("");
		};

		{
			const environment_override terminal("TERMINAL", nullptr);
			assert_equal(true, platform::open_terminal(folder, "make # all", "Build"), "xterm is started");
			assert_equal_strict(std::format("{}\n-T\nBuild\n-e\nsh\n-c\nmake # all\nexec \"${{SHELL:-sh}}\"\n",
			                                started_in),
			                    read(), "what it records", "is the folder it started in, its title and the command");

			assert_equal(false, platform::open_terminal(folder.combine("missing")),
			             "no console opens where no folder is");
			assert_equal(false, platform::open_terminal(core::folder_path()), "nor without a folder");
		}
		{
			const environment_override terminal("TERMINAL", chosen.str().c_str());
			assert_equal(true, platform::open_terminal(folder), "the console $TERMINAL names is started");
			assert_equal_strict(std::format("{}\n", started_in), read(), "what it records",
			                    "is the folder it started in alone, with no title or command to give it");
		}
		{
			const environment_override terminal("TERMINAL", nullptr);
			const environment_override nowhere("PATH", std::string(folder.text()).c_str());
			assert_equal(false, platform::open_terminal(folder, "make"), "nothing opens where no console is installed");
		}
		std::this_thread::sleep_for(100ms);
		assert_equal(false, platform::exists(record), "and none of those that failed was started");
	}
}

void register_linux_launch_tests(test_registry& tests)
{
	tests.add("Should start a program detached", should_start_a_program_detached);
	tests.add("Should start a program in a session of its own", should_start_a_program_in_a_session_of_its_own);
	tests.add("Should hand a location to the desktop's handler", should_hand_a_location_to_the_desktops_handler);
	tests.add("Should not open without a handler", should_not_open_without_a_handler);
	tests.add("Should open a console in a folder", should_open_a_console_in_a_folder);
}

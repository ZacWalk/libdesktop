// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Starting programs: how a command line splits into words, how a path is named by a file URL, and what a
// program started with run is given. What it does not inherit, and what open hands the desktop's handler, are tested
// with each system's backend.

#include "desktop_internal.h"
#include "environment_override.h"
#include "launch_support.h"
#include "platform/test_support.h"
#include "test.h"

using namespace std::chrono_literals;
using namespace launch_support;

namespace
{
	using words = std::vector<std::string>;

	void should_split_a_command_line_like_a_shell_that_expands_nothing()
	{
		const struct
		{
			std::string_view text;
			words expected;
		} cases[] = {
			{"", {}},
			{"  \t ", {}},
			{"one two   three", {"one", "two", "three"}},
			{R"("a b" 'c d' e\ f)", {"a b", "c d", "e f"}},
			{R"(say "he said \"hi\" \\ \$ \x")", {"say", R"(he said "hi" \ $ \x)"}},
			{R"('it'"'"'s')", {"it's"}},
			{R"(a"b c"d)", {"ab cd"}},
			{R"('' "")", {"", ""}},
			{R"($HOME ~ * ; | & > \#)", {"$HOME", "~", "*", ";", "|", "&", ">", "#"}},
			{R"('no \n escapes')", {R"(no \n escapes)"}},
			{"line one\nline two", {"line", "one", "line", "two"}},
			{"split\\\nword", {"splitword"}},
			{"\"in\\\nside\"", {"inside"}},
			{R"(trailing\)", {R"(trailing\)"}},
		};
		for (const auto& [text, expected] : cases)
		{
			const auto actual = platform::posix_detail::split_command_line(text);
			assert_equal(true, actual.has_value() && *actual == expected, std::format("splits {}", text));
		}

		for (const std::string_view open : {R"("open)", R"('open)", R"(a "b 'c')", R"(a 'b "c)"})
			assert_equal(false, platform::posix_detail::split_command_line(open).has_value(),
			             std::format("{} leaves a quote open", open));
	}

	void should_name_a_path_by_a_file_url()
	{
		assert_equal_strict("file:///home/zac/My%20Pictures/caf%C3%A9%20%231%3F.jpg",
		                    platform::posix_detail::file_url("/home/zac/My Pictures/caf\xc3\xa9 #1?.jpg"), "the URL",
		                    "encodes what a handler would read otherwise");
		assert_equal_strict("file:///tmp/100%25/a-b_c.d~e", platform::posix_detail::file_url("/tmp/100%/a-b_c.d~e"),
		                    "the URL", "keeps the unreserved characters and encodes a percent sign");
		assert_equal_strict("file:///", platform::posix_detail::file_url("/"), "the URL", "of the root");

		const auto relative = platform::posix_detail::file_url("docs/note.txt");
		assert_equal(true, relative.starts_with("file:///") && relative.ends_with("/docs/note.txt"),
		             "a relative path is taken from the working folder");
	}

	void should_fail_to_start_what_is_not_there()
	{
		assert_equal(false, platform::run("/nonexistent/program"), "a path to no program");
		assert_equal(false, platform::run("no-such-program-anywhere-here"), "a name no folder of PATH holds");
		assert_equal(false, platform::run(""), "an empty command line");
		assert_equal(false, platform::run("   "), "one of blanks");
		assert_equal(false, platform::run(R"("/bin/true)"), "one that leaves a quote open");
		assert_equal(false, platform::run(core::file_path("/nonexistent/program"), "program --help"),
		             "an executable that is not there");
		assert_equal(false, platform::run(core::file_path(), "program"), "no executable");

		const auto folder = temps.next_folder("run-not-a-program");
		write_test_file(folder.combine_file("plain.txt"), "no execute permission");
		assert_equal(false, platform::run(folder.combine_file("plain.txt"), "plain.txt"),
		             "a file that is not executable");

		// Only a bare name is looked for in PATH, and never in the working folder.
		{
			const environment_override path("PATH", std::string(folder.text()).c_str());
			assert_equal(false, platform::run("true"), "a name with no program in PATH");
#ifdef __APPLE__
			assert_equal(true, platform::run("/usr/bin/true"), "a path needs no PATH");
#else
			assert_equal(true, platform::run("/bin/true"), "a path needs no PATH");
#endif
		}
	}

	void should_give_a_program_its_arguments_and_nothing_else()
	{
		const auto folder = temps.next_folder("run-arguments");
		const auto record = folder.combine_file("record.txt");
		const auto arguments = make_script(folder, "arguments.sh",
		                                   std::format(R"(for a in "$@"; do printf '%s\n' "$a"; done > '{}')",
		                                               record.str()));

		// The first word is the program's own name, as CreateProcess's command line has it, and nothing is expanded.
		const auto line = std::format(R"("{}" "two words" 'it'"'"'s' $(echo pwned) ';' '|' `id` {{*}} ~)",
		                              arguments.str());
		assert_equal(true, platform::run(arguments, line), "the script is started");
		const auto text = wait_for_file(record);
		assert_equal(true, text.has_value(), "and runs");
		assert_equal_strict("two words\nit's\n$(echo\npwned)\n;\n|\n`id`\n{*}\n~\n", text.value_or(""), "the arguments",
		                    "arrive as words, none of them expanded");

		// A name is found in PATH, and an empty command line is the executable alone.
		const auto count = folder.combine_file("count.txt");
		const auto counter = make_script(folder, "counter.sh", std::format("printf '%s' \"$#\" > '{}'", count.str()));
		{
			const environment_override path("PATH", std::string(folder.text()).c_str());
			assert_equal(true, platform::run("counter.sh a b c"), "a script in PATH is started by its name");
		}
		assert_equal_strict("3", wait_for_file(count).value_or(""), "its arguments", "follow its name");
		platform::delete_file(count);
		assert_equal(true, platform::run(counter, ""), "an empty command line starts the executable");
		assert_equal_strict("0", wait_for_file(count).value_or(""), "and gives it no arguments", "");
	}
}

void register_launch_tests(test_registry& tests)
{
	tests.add("Should split a command line like a shell that expands nothing",
	          should_split_a_command_line_like_a_shell_that_expands_nothing);
	tests.add("Should name a path by a file URL", should_name_a_path_by_a_file_url);
	tests.add("Should fail to start what is not there", should_fail_to_start_what_is_not_there);
	tests.add("Should give a program its arguments and nothing else",
	          should_give_a_program_its_arguments_and_nothing_else);
}

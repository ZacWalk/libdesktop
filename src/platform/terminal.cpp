// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The system's console opened in a folder, perhaps running a command: which console each system has and the
// words it is started with, planned from what is installed without asking anything else of the system, and started
// by each backend's start_terminal.

#include "libdesktop/platform.h"
#include "libdesktop/core/base64.h"
#include "agent.h"
#include "process_internal.h"

namespace
{
	using words = std::vector<std::string>;
	using finder = std::function<core::file_path(std::string_view)>;

	void append(words& to, const std::initializer_list<std::string> more)
	{
		to.insert(to.end(), more);
	}

	// PowerShell's -EncodedCommand: the script's UTF-16LE in base64, which no command line can misquote.
	std::string encoded_command(const std::string_view script)
	{
		std::string bytes;
		for (const auto unit : core::utf8_to_utf16(script))
		{
			bytes += static_cast<char>(unit & 0xff);
			bytes += static_cast<char>((unit >> 8) & 0xff);
		}
		return base64_encode(bytes);
	}

	// A PowerShell string that expands nothing, each quote in it doubled - the typographic ones PowerShell also ends
	// such a string at among them.
	std::string powershell_quoted(const std::string_view text)
	{
		std::string result = "'";
		for (auto i = text.begin(); i != text.end();)
		{
			const auto start = static_cast<size_t>(i - text.begin());
			const auto c = core::pop_utf8_char(i, text.end());
			const auto character = text.substr(start, static_cast<size_t>(i - text.begin()) - start);
			if (c == '\'' || (c >= 0x2018 && c <= 0x201b)) result += character;
			result += character;
		}
		result += '\'';
		return result;
	}

	// Windows Terminal splits its command line into commands at each ';' that no backslash escapes.
	std::string escaped_for_windows_terminal(const std::string_view argument)
	{
		std::string result;
		for (const auto c : argument)
		{
			if (c == ';') result += '\\';
			result += c;
		}
		return result;
	}

	// Quoted for sh, which takes everything between single quotes as it is: a quote within ends the quoting, is
	// escaped, and starts it again.
	std::string sh_quoted(const std::string_view text)
	{
		std::string result = "'";
		for (const auto c : text)
		{
			if (c == '\'') result += "'\\''";
			else result += c;
		}
		result += '\'';
		return result;
	}

	std::string applescript_escaped(const std::string_view text)
	{
		std::string result;
		for (const auto c : text)
		{
			if (c == '\\' || c == '"') result += '\\';
			result += c;
		}
		return result;
	}

	std::optional<platform::terminal_launch> plan_windows(const core::folder_path& folder,
	                                                      const std::string_view command, const std::string_view title,
	                                                      const finder& find)
	{
		auto shell = find("pwsh.exe");
		if (shell.is_empty()) shell = find("powershell.exe");

		if (const auto terminal = find("wt.exe"); !terminal.is_empty())
		{
			words arguments{"-d", std::string(folder.text().sv())};
			if (!title.empty()) append(arguments, {"--title", std::string(title), "--suppressApplicationTitle"});
			// Without a command the user's default profile opens, whatever its shell.
			if (!command.empty())
			{
				if (shell.is_empty()) return std::nullopt;
				append(arguments, {shell.str(), "-NoExit", "-EncodedCommand", encoded_command(command)});
			}
			for (auto& argument : arguments) argument = escaped_for_windows_terminal(argument);
			return platform::terminal_launch{terminal, std::move(arguments), folder};
		}

		if (shell.is_empty()) return std::nullopt;
		words arguments{"-NoExit"};
		if (!command.empty() || !title.empty())
		{
			auto script = title.empty() ? std::string()
			                            : std::format("$Host.UI.RawUI.WindowTitle = {}; ", powershell_quoted(title));
			script += command;
			append(arguments, {"-EncodedCommand", encoded_command(script)});
		}
		return platform::terminal_launch{shell, std::move(arguments), folder};
	}

	std::optional<platform::terminal_launch> plan_macos(const core::folder_path& folder, const std::string_view command,
	                                                    const finder& find)
	{
		const std::string dir(folder.text().sv());
		if (command.empty())
		{
			const auto open = find("open");
			if (open.is_empty()) return std::nullopt;
			return platform::terminal_launch{open, {"-a", "Terminal", dir}, folder};
		}

		// Terminal types the script into the user's shell, which stays once the command has ended.
		const auto osascript = find("osascript");
		if (osascript.is_empty()) return std::nullopt;
		const auto script = std::format("cd {} && {}", sh_quoted(dir), command);
		return platform::terminal_launch{osascript,
		                                 {"-e", "tell application \"Terminal\"", "-e", "activate", "-e",
		                                  std::format("do script \"{}\"", applescript_escaped(script)), "-e",
		                                  "end tell"},
		                                 folder};
	}

	// In the order they are looked for, after the user's own choice: first the Debian alternative, which names the one
	// the system's administrator chose.
	constexpr std::string_view linux_consoles[] = {
		"x-terminal-emulator", "gnome-terminal", "konsole", "xfce4-terminal", "kitty",
		"alacritty",           "wezterm",        "foot",    "xterm",
	};

	// How a console, by its name, is told the folder it starts in, the title it shows and what it runs - the shell's
	// words, none without a command. One it does not know is taken to read xterm's options, as the Debian alternative
	// must.
	words linux_console_arguments(const std::string_view console, const std::string& dir, const std::string_view title,
	                              const words& shell)
	{
		words result;
		const std::string named(title);
		const auto run = [&](const std::string_view marker)
		{
			if (shell.empty()) return;
			if (!marker.empty()) result.emplace_back(marker);
			result.insert(result.end(), shell.begin(), shell.end());
		};

		if (console == "gnome-terminal")
		{
			result = {"--working-directory=" + dir};
			run("--");
		}
		else if (console == "konsole")
		{
			result = {"--workdir", dir};
			run("-e");
		}
		else if (console == "xfce4-terminal")
		{
			result = {"--working-directory=" + dir};
			if (!named.empty()) result.push_back("--title=" + named);
			run("-x");
		}
		else if (console == "kitty")
		{
			result = {"--directory", dir};
			if (!named.empty()) append(result, {"--title", named});
			run({});
		}
		else if (console == "alacritty")
		{
			result = {"--working-directory", dir};
			if (!named.empty()) append(result, {"--title", named});
			run("-e");
		}
		else if (console == "wezterm")
		{
			result = {"start", "--cwd", dir};
			run("--");
		}
		else if (console == "foot")
		{
			result = {"--working-directory=" + dir};
			if (!named.empty()) result.push_back("--title=" + named);
			run({});
		}
		else
		{
			// xterm starts in the folder it is started in, which start_terminal gives every console.
			if (!named.empty()) result = {"-T", named};
			run("-e");
		}
		return result;
	}

	std::optional<platform::terminal_launch> plan_linux(const core::folder_path& folder, const std::string_view command,
	                                                    const std::string_view title, const finder& find,
	                                                    const std::string_view preferred)
	{
		// A line break rather than ';' ends the command, so one that ends in '&' or a comment still hands over to the
		// user's shell, which keeps the console open.
		const auto shell = command.empty() ? words{}
		                                   : words{"sh", "-c", std::string(command) + "\nexec \"${SHELL:-sh}\""};
		const std::string dir(folder.text().sv());
		const auto plan = [&](const core::file_path& exe, const std::string_view console)
		{
			return platform::terminal_launch{exe, linux_console_arguments(console, dir, title, shell), folder};
		};

		if (!preferred.empty())
		{
			if (const auto exe = find(preferred); !exe.is_empty())
				return plan(exe, preferred.substr(preferred.find_last_of('/') + 1));
		}
		for (const auto console : linux_consoles)
		{
			if (const auto exe = find(console); !exe.is_empty()) return plan(exe, console);
		}
		return std::nullopt;
	}
}

std::optional<platform::terminal_launch> platform::plan_terminal(const terminal_host host,
                                                                 const core::folder_path& folder,
                                                                 const std::string_view command,
                                                                 const std::string_view title, const finder& find,
                                                                 const std::string_view preferred)
{
	switch (host)
	{
	case terminal_host::windows: return plan_windows(folder, command, title, find);
	case terminal_host::macos: return plan_macos(folder, command, find);
	case terminal_host::linux_: return plan_linux(folder, command, title, find, preferred);
	}
	return std::nullopt;
}

bool platform::open_terminal(const core::folder_path& folder, const std::string_view command,
                             const std::string_view title)
{
	if (folder.is_empty() || detail::agent_skips_opening(std::format("a console in {}", folder))) return false;

#ifdef _WIN32
	const auto plan = plan_terminal(terminal_host::windows, folder, command, title, find_executable);
#elif defined(__APPLE__)
	const auto plan = plan_terminal(terminal_host::macos, folder, command, title, find_executable);
#else
	const auto plan = plan_terminal(terminal_host::linux_, folder, command, title, find_executable,
	                                environment_variable("TERMINAL").value_or(""));
#endif
	if (!plan)
	{
		core::log(__FUNCTION__, std::format("No console was found to open in {}", folder));
		return false;
	}
	return detail::start_terminal(*plan);
}

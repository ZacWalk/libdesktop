// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Starting programs over POSIX: a command line split into words, or a program's words as they are, run with no
// shell; a file or address handed to the desktop's handler, the program system.h's desktop_opener names; and the
// console open_terminal plans, in its folder. Each starts detached, and is reaped when it ends.

#include "libdesktop/platform.h"
#include "../agent.h"
#include "../process_internal.h"
#include "desktop_internal.h"
#include "system.h"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace
{
	bool is_blank(const char c)
	{
		return c == ' ' || c == '\t' || c == '\n' || c == '\r';
	}

	bool is_ascii_alpha(const char c)
	{
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
	}

	bool is_ascii_digit(const char c)
	{
		return c >= '0' && c <= '9';
	}

	// An address opens with a scheme of two letters or more, so that a path is not taken for one.
	bool has_url_scheme(const std::string_view text)
	{
		if (text.empty() || !is_ascii_alpha(text[0])) return false;
		for (size_t i = 1; i < text.size(); ++i)
		{
			const auto c = text[i];
			if (c == ':') return i >= 2;
			if (!is_ascii_alpha(c) && !is_ascii_digit(c) && c != '+' && c != '-' && c != '.') return false;
		}
		return false;
	}

	std::string describe(const int status)
	{
		if (WIFEXITED(status)) return std::format("exited with status {}", WEXITSTATUS(status));
		if (WIFSIGNALED(status)) return std::format("was ended by signal {}", WTERMSIG(status));
		return "stopped";
	}

	// A child that nobody waits for stays a zombie until this process ends, so a thread waits for each. Starting the
	// desktop's handler is not its opening the file, so its failure is logged where it is the program that was started.
	void reap_in_background(const pid_t child, std::string handler)
	{
		try
		{
			std::thread([child, handler = std::move(handler)]
			{
				auto status = 0;
				while (::waitpid(child, &status, 0) < 0)
				{
					if (errno != EINTR) return;
				}
				if (!handler.empty() && !(WIFEXITED(status) && WEXITSTATUS(status) == 0))
					core::log("open", std::format("{} {}", handler, describe(status)));
			}).detach();
		}
		catch (const std::system_error& error)
		{
			core::log("run", std::format("Cannot wait for process {}, which stays until this one ends: {}", child,
			                             error.what()));
		}
	}

	// The folder a program starts in: glibc names one from 2.29, as macOS and musl do.
	bool start_in(posix_spawn_file_actions_t& actions, const std::string& folder)
	{
#if defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 29)
		return posix_spawn_file_actions_addchdir_np(&actions, folder.c_str()) == 0;
#else
		(void)actions;
		core::log("run", std::format("This C library cannot start a program in {}", folder));
		return false;
#endif
#else
		return posix_spawn_file_actions_addchdir_np(&actions, folder.c_str()) == 0;
#endif
	}

	// No terminal, no input and no output, so a program that outlives this process cannot hold the pipes this one's
	// output goes down; a session of its own, which closing this process's terminal does not end; none of this
	// process's other descriptors; and the default signal handling, which an agent session that ignores SIGPIPE would
	// otherwise pass on.
	bool spawn_detached(const std::string& program, const std::vector<std::string>& words, std::string handler = {},
	                    const std::string& folder = {})
	{
		std::vector<char*> argv;
		argv.reserve(words.size() + 1);
		for (const auto& word : words) argv.push_back(const_cast<char*>(word.c_str()));
		argv.push_back(nullptr);

		posix_spawn_file_actions_t actions;
		if (posix_spawn_file_actions_init(&actions) != 0) return false;
		const core::scope_exit destroy_actions([&actions] { posix_spawn_file_actions_destroy(&actions); });
		posix_spawnattr_t attributes;
		if (posix_spawnattr_init(&attributes) != 0) return false;
		const core::scope_exit destroy_attributes([&attributes] { posix_spawnattr_destroy(&attributes); });

		auto ready = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0 &&
		             posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) == 0 &&
		             posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0) == 0;
#if defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 34)
		ready = ready && posix_spawn_file_actions_addclosefrom_np(&actions, 3) == 0;
#endif
#endif
		if (!folder.empty()) ready = ready && start_in(actions, folder);

		sigset_t no_signals;
		sigset_t all_signals;
		sigemptyset(&no_signals);
		sigfillset(&all_signals);
		short flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#ifdef POSIX_SPAWN_SETSID
		flags |= POSIX_SPAWN_SETSID;
#endif
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
		// macOS has no posix_spawn_file_actions_addclosefrom_np; this flag closes every fd not named in file_actions.
		flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
		ready = ready && posix_spawnattr_setsigmask(&attributes, &no_signals) == 0 &&
		        posix_spawnattr_setsigdefault(&attributes, &all_signals) == 0 &&
		        posix_spawnattr_setflags(&attributes, flags) == 0;
		if (!ready) return false;

		pid_t child = 0;
		const auto error = posix_spawn(&child, program.c_str(), &actions, &attributes, argv.data(), environ);
		if (error != 0)
		{
			const auto where = folder.empty() ? std::string() : std::format(" in {}", folder);
			core::log("run", std::format("Cannot start {}{}: {}", program, where, std::strerror(error)));
			return false;
		}
		reap_in_background(child, std::move(handler));
		return true;
	}

	// The program's words: its own name, then each argument as it is; nothing where one holds a NUL, which no program
	// can be given.
	std::optional<std::vector<std::string>> words_of(const core::file_path& exe,
	                                                 const std::span<const std::string> arguments)
	{
		std::vector<std::string> words;
		words.reserve(arguments.size() + 1);
		words.push_back(exe.str());
		for (const auto& argument : arguments)
		{
			if (argument.contains('\0'))
			{
				core::log("run", "An argument holds a NUL, which no program can be given");
				return std::nullopt;
			}
			words.push_back(argument);
		}
		return words;
	}

	// Where the desktop's handler is not installed there is nothing to open with.
	bool open_in_desktop(const std::string& target)
	{
		const auto opener = std::string(platform::sys::desktop_opener());
		const auto handler = platform::find_executable(opener);
		if (handler.is_empty())
		{
			core::log("open", std::format("{} is not installed, so nothing can open {}", opener, target));
			return false;
		}
		return spawn_detached(handler.str(), {opener, target}, opener);
	}

	bool open_path(const std::string& path)
	{
		if (path.empty() || path.contains('\0')) return false;
		if (::access(path.c_str(), F_OK) != 0)
		{
			core::log("open", std::format("{} cannot be opened: {}", path, std::strerror(errno)));
			return false;
		}
		return open_in_desktop(platform::posix_detail::file_url(path));
	}
}

std::optional<std::vector<std::string>> platform::posix_detail::split_command_line(const std::string_view text)
{
	std::vector<std::string> words;
	std::string word;

	// A quoted empty string is a word, so a word's being open is not whether it has any text.
	auto in_word = false;
	for (size_t i = 0; i < text.size(); ++i)
	{
		const auto c = text[i];
		if (is_blank(c))
		{
			if (in_word) words.push_back(std::exchange(word, {}));
			in_word = false;
		}
		else if (c == '\'')
		{
			const auto end = text.find('\'', i + 1);
			if (end == std::string_view::npos) return std::nullopt;
			word.append(text.substr(i + 1, end - i - 1));
			i = end;
			in_word = true;
		}
		else if (c == '"')
		{
			in_word = true;
			for (++i;; ++i)
			{
				if (i >= text.size()) return std::nullopt;
				if (text[i] == '"') break;

				// Within double quotes a backslash escapes only these, and a line break it precedes.
				const auto next = i + 1 < text.size() ? text[i + 1] : '\0';
				if (text[i] == '\\' && (next == '"' || next == '\\' || next == '$' || next == '`'))
				{
					word += next;
					++i;
				}
				else if (text[i] == '\\' && next == '\n')
				{
					++i;
				}
				else
				{
					word += text[i];
				}
			}
		}
		else if (c == '\\' && i + 1 < text.size())
		{
			++i;
			if (text[i] != '\n')
			{
				word += text[i];
				in_word = true;
			}
		}
		else
		{
			word += c;
			in_word = true;
		}
	}
	if (in_word) words.push_back(std::move(word));
	return words;
}

std::string platform::posix_detail::file_url(const std::string_view path)
{
	auto absolute = std::string(path);
	if (!path.starts_with('/'))
	{
		std::error_code error;
		const auto resolved = std::filesystem::absolute(std::filesystem::path(absolute), error);
		if (!error) absolute = resolved.string();
	}

	// Every byte but an unreserved one and the separator, so that a name with a space, a hash or a percent sign
	// reaches the handler as it is.
	std::string url = "file://";
	for (const auto byte : absolute)
	{
		if (is_ascii_alpha(byte) || is_ascii_digit(byte) || byte == '-' || byte == '.' || byte == '_' || byte == '~' ||
		    byte == '/')
			url += byte;
		else url += std::format("%{:02X}", static_cast<unsigned char>(byte));
	}
	return url;
}

// A file or folder is handed to the handler as its file:// URL and an address as it is, so that a name that starts with
// a dash is not an option.
bool platform::open(const core::file_path path)
{
	const auto text = path.str();
	if (detail::agent_skips_opening(text)) return false;
	return open_path(text);
}

bool platform::open(const std::string_view path)
{
	if (detail::agent_skips_opening(path)) return false;
	if (has_url_scheme(path)) return !path.contains('\0') && open_in_desktop(std::string(path));
	return open_path(std::string(path));
}

// The first word is the program, looked for in PATH unless it names a place, and never in the working folder. The
// program is given every word, that one first as its own name, as CreateProcess's command line has it.
bool platform::run(const std::string_view cmd)
{
	if (detail::agent_skips_opening(cmd)) return false;

	const auto words = posix_detail::split_command_line(cmd);
	if (!words || words->empty())
	{
		core::log(__FUNCTION__, "The command line has no program or leaves a quote open");
		return false;
	}

	const auto& name = words->front();
	const auto program = !name.contains('/') ? find_executable(name).str() : name;
	if (program.empty())
	{
		core::log(__FUNCTION__, std::format("{} is not a program on the search path", name));
		return false;
	}
	return spawn_detached(program, *words);
}

// The executable is what starts, with the command line's words, the first of them its own name; with none, it starts
// alone.
bool platform::run(const core::file_path exe, const std::string_view cmd)
{
	if (exe.is_empty() || detail::agent_skips_opening(exe.str())) return false;

	auto words = posix_detail::split_command_line(cmd);
	if (!words)
	{
		core::log(__FUNCTION__, "The command line leaves a quote open");
		return false;
	}
	if (words->empty()) words->push_back(exe.str());
	return spawn_detached(exe.str(), *words);
}

// The arguments are the program's words as they are, after its own name: nothing splits or reads them.
bool platform::launch(const core::file_path exe, const std::span<const std::string> arguments)
{
	if (exe.is_empty() || detail::agent_skips_opening(exe.str())) return false;
	const auto words = words_of(exe, arguments);
	return words && spawn_detached(exe.str(), *words);
}

// Every console starts in its folder, which one with no option of its own for it - xterm - needs; one that ends in
// failure, as a console's client may at once, is logged by its name.
bool platform::detail::start_terminal(const terminal_launch& launch)
{
	const auto words = words_of(launch.exe, launch.arguments);
	return words && spawn_detached(launch.exe.str(), *words, std::string(launch.exe.name().sv()),
	                               std::string(launch.working_dir.text().sv()));
}

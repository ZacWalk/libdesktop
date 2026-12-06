// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The POSIX backend's paths, events and waits, local time, known folders, moves by name, the console and the
// standard streams an agent session is served on. Windows are SDL's (src/platform/sdl), and what has no counterpart
// here is in desktop.cpp; docs/platform.md describes both.

#include "libdesktop/platform.h"
#include "../threads_internal.h"
#include "libdesktop/platform/posix.h"
#include "libdesktop/core/cpu_features.h"
#include "system.h"
#include "move_internal.h"
#include "../../core/posix/primitives.h"
#include "../agent.h"
#include "../crash_internal.h"

#include <condition_variable>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <ctime>

///////////////////////////////////////////////////////////////////////////////////////////////////
// Paths and time
///////////////////////////////////////////////////////////////////////////////////////////////////

// A native path here is the UTF-8 bytes, so no conversion is needed. The Windows implementation
// hands back a UTF-16 extended path instead; neither call site knows which.
std::filesystem::path platform::to_stream_path(const core::file_path path)
{
	return {path.str()};
}

std::filesystem::path platform::to_stream_path(const core::folder_path path)
{
	return {std::string(path.text())};
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Events
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	// Claimed by whichever thread runs static initialisation - main's - until the entry point names
	// it, matching the Windows build where the UI thread is the one that runs platform::run.
	pthread_t ui_thread = ::pthread_self();
}

void platform::set_ui_thread()
{
	ui_thread = ::pthread_self();
}

bool platform::is_ui_thread()
{
	return ::pthread_equal(::pthread_self(), ui_thread) != 0;
}

std::optional<std::string> platform::environment_variable(const std::string_view name)
{
	if (name.empty() || name.find_first_of(std::string_view("=\0", 2)) != std::string_view::npos) return std::nullopt;
	const auto* const value = std::getenv(std::string(name).c_str());
	return value ? std::optional<std::string>(value) : std::nullopt;
}

const uint32_t platform::detail::wait_timed_out = 0xFFFFFFFF;

// Set only after platform::is_closing(), and manual reset, so a late waiter is still released.
core::thread_event platform::detail::event_exit(true, false);

namespace platform::detail
{
	// The event loop's work for the UI thread while it waits (app.cpp).
	void pump_ui_wait();
}

uint32_t platform::detail::wait_events(const std::vector<std::reference_wrapper<const core::thread_event>>& events,
                                       const uint32_t timeout_ms)
{
	const auto has_timeout = timeout_ms != 0 && timeout_ms != UINT32_MAX;
	const auto deadline = has_timeout ? std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms)
	                                  : std::chrono::steady_clock::time_point::max();
	const auto on_ui_thread = platform::is_ui_thread();

	const auto poll_once = [&]() -> std::optional<uint32_t>
	{
		for (size_t i = 0; i < events.size(); ++i)
		{
			auto* const state = static_cast<core::detail::event_state*>(events[i].get()._h);
			if (state == nullptr) continue;

			const std::lock_guard lock(state->mutex);
			if (!state->signalled) continue;
			if (!state->manual_reset) state->signalled = false;
			return static_cast<uint32_t>(i);
		}
		return std::nullopt;
	};

	if (const auto ready = poll_once()) return *ready;
	if (timeout_ms == 0) return wait_timed_out;

	auto& hub = core::detail::event_wait_hub::get();
	hub.waiters.fetch_add(1, std::memory_order_acq_rel);
	const core::scope_exit leave_waiter([&hub] { hub.waiters.fetch_sub(1, std::memory_order_release); });

	for (;;)
	{
		uint64_t seen = 0;
		{
			const std::lock_guard lock(hub.mutex);
			seen = hub.generation;
		}

		if (const auto ready = poll_once()) return *ready;

		// The UI thread handles what arrives while it waits, as Windows' does: what it waits for is often set by a task
		// queued for it.
		if (on_ui_thread)
		{
			platform::detail::pump_ui_wait();
			if (const auto ready = poll_once()) return *ready;
		}

		const auto now = std::chrono::steady_clock::now();
		if (has_timeout && now >= deadline) return wait_timed_out;

		std::unique_lock lock(hub.mutex);
		if (hub.generation != seen) continue;

		if (on_ui_thread)
		{
			// On the UI thread, bound each wait slice so SDL window/UI events are pumped promptly while still waking
			// immediately when any thread_event signals.
			const auto ui_slice = now + std::chrono::milliseconds(10);
			const auto until = has_timeout ? std::min(deadline, ui_slice) : ui_slice;
			hub.cv.wait_until(lock, until, [&] { return hub.generation != seen; });
		}
		else if (has_timeout)
		{
			hub.cv.wait_until(lock, deadline, [&] { return hub.generation != seen; });
		}
		else
		{
			hub.cv.wait(lock, [&] { return hub.generation != seen; });
		}
	}
}

namespace
{
	// Timestamps are Windows FILETIME units -- 100ns intervals since 1601-01-01 UTC -- because
	// core::date_t stores them that way in portable code. See docs/platform.md.
	std::optional<int64_t> local_utc_offset_seconds(const uint64_t ts)
	{
		const auto seconds = static_cast<int64_t>(ts / core::detail::ft_ticks_per_second) -
		                     static_cast<int64_t>(core::detail::ft_epoch_to_unix_seconds);
		auto when = static_cast<time_t>(seconds);
		tm local = {};
		if (static_cast<int64_t>(when) != seconds || localtime_r(&when, &local) == nullptr)
		{
			core::log_once(__FUNCTION__, "UTC timestamp is outside the supported time range");
			return {};
		}
		return local.tm_gmtoff;
	}
}

uint64_t platform::utc_to_local(const uint64_t ts)
{
	if (ts == 0) return 0;
	const auto seconds = local_utc_offset_seconds(ts);
	if (!seconds) return ts;
	const auto offset = *seconds * static_cast<int64_t>(core::detail::ft_ticks_per_second);
	const auto magnitude = static_cast<uint64_t>(offset < 0 ? -offset : offset);
	if ((offset < 0 && ts < magnitude) || (offset >= 0 && ts > UINT64_MAX - magnitude))
	{
		core::log_once(__FUNCTION__, "Local timestamp is outside the supported time range");
		return ts;
	}
	return offset < 0 ? ts - magnitude : ts + magnitude;
}

uint64_t platform::local_to_utc(const uint64_t ts)
{
	if (ts == 0) return 0;
	const auto seconds = static_cast<int64_t>(ts / core::detail::ft_ticks_per_second) -
	                     static_cast<int64_t>(core::detail::ft_epoch_to_unix_seconds);
	const auto wall_time = static_cast<time_t>(seconds);
	tm local = {};
	if (static_cast<int64_t>(wall_time) != seconds || !gmtime_r(&wall_time, &local))
	{
		core::log_once(__FUNCTION__, "Local timestamp is outside the supported time range");
		return ts;
	}

	local.tm_isdst = -1;
	errno = 0;
	const auto utc = mktime(&local);
	const auto shifted = static_cast<int64_t>(utc) + static_cast<int64_t>(core::detail::ft_epoch_to_unix_seconds);
	if (errno == EOVERFLOW || shifted < 0 ||
	    static_cast<uint64_t>(shifted) >
	        (UINT64_MAX - ts % core::detail::ft_ticks_per_second) / core::detail::ft_ticks_per_second)
	{
		core::log_once(__FUNCTION__, "Cannot convert local timestamp to UTC");
		return ts;
	}
	return static_cast<uint64_t>(shifted) * core::detail::ft_ticks_per_second + ts % core::detail::ft_ticks_per_second;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Known folders, where the system's seam puts them
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	std::string home_folder()
	{
		const auto* const value = std::getenv("HOME");
		return value != nullptr && *value != 0 ? std::string(value) : std::string("/tmp");
	}
}

core::folder_path platform::known_path(const known_folder f)
{
	const auto home = home_folder();

	switch (f)
	{
	case known_folder::running_app_folder:
	{
		const auto exe = sys::executable_path();
		if (exe.empty()) return core::folder_path(home);
		const auto slash = exe.find_last_of('/');
		return core::folder_path(slash == std::string::npos ? std::string_view(exe)
		                                                    : std::string_view(exe).substr(0, slash));
	}
	case known_folder::app_data:
	case known_folder::app_cache_data:
	{
		// The application's own folders exist once asked for, as on Windows: the log opens in app data before anything
		// has written there, and a first run would otherwise go unlogged.
		const auto folder = core::folder_path(std::format("{}/{}", sys::user_folder(f, home), core::app_file_stem()));
		(void)create_folder(folder);
		return folder;
	}
	case known_folder::roaming_app_data:
	case known_folder::downloads:
	case known_folder::pictures:
	case known_folder::video:
	case known_folder::music:
	case known_folder::documents:
	case known_folder::desktop: return core::folder_path(sys::user_folder(f, home));
	case known_folder::test_files_folder: return known_path(known_folder::running_app_folder).combine("test");
	case known_folder::home: return core::folder_path(home);

	// Cloud provider folders are Windows shell locations with no counterpart here. An empty path is
	// how the rest of the app already expresses "this location does not exist here".
	case known_folder::dropbox_photos:
	case known_folder::onedrive_pictures:
	case known_folder::onedrive_video:
	case known_folder::onedrive_music:
	case known_folder::onedrive_camera_roll: return {};
	}

	return {};
}

bool platform::is_writable(const core::folder_path path)
{
	return ::access(std::string(path.text()).c_str(), W_OK) == 0;
}

bool platform::exists(const core::file_path path)
{
	struct stat st = {};
	return ::stat(path.str().c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool platform::exists(const core::folder_path path)
{
	struct stat st = {};
	return ::stat(std::string(path.text()).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Calendar conversion. Timestamps are FILETIME ticks, so the epoch shift is applied on both sides.
///////////////////////////////////////////////////////////////////////////////////////////////////

std::string platform::format_date(const core::date_t d)
{
	const auto day = core::to_date(d._i);
	if (day.is_empty()) return {};
	return std::format("{:04}-{:02}-{:02}", day.year, day.month, day.day);
}

std::string platform::format_date_time(const core::date_t d)
{
	const auto day = core::to_date(d._i);
	if (day.is_empty()) return {};
	return std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}", day.year, day.month, day.day, day.hour, day.minute,
	                   day.second);
}

std::string platform::number_dec_sep()
{
	const auto* const conv = ::localeconv();
	return conv != nullptr && conv->decimal_point != nullptr && *conv->decimal_point != 0
	           ? std::string(conv->decimal_point)
	           : ".";
}

std::string platform::utf8_to_a(const std::string_view utf8)
{
	// There is no "ANSI code page" here; the system encoding is UTF-8, so this is the identity.
	return {utf8.begin(), utf8.end()};
}

std::string platform::user_language()
{
	// The environment holds this rather than a locale API, in the precedence the C library itself
	// uses. Values look like "en_GB.UTF-8@euro"; the caller wants just the language and territory,
	// in the same language_TERRITORY shape the Windows implementation returns.
	const char* value = nullptr;

	for (const auto* const name : {"LC_ALL", "LC_MESSAGES", "LANG"})
	{
		const auto* const candidate = std::getenv(name);

		if (candidate != nullptr && *candidate != 0)
		{
			value = candidate;
			break;
		}
	}

	if (value == nullptr) return {};

	std::string result(value);
	const auto cut = result.find_first_of(".@");
	if (cut != std::string::npos) result.erase(cut);

	// "C" and "POSIX" name the absence of a locale, not a language.
	if (result == "C" || result == "POSIX") return {};

	return result;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Moves by name
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	platform::posix_move_file_test_failures move_file_failures;
}

int platform::posix_detail::rename_no_replace(const int from_folder, const char* const from, const int to_folder,
                                              const char* const to)
{
	if (move_file_failures.rename_no_replace_unsupported)
	{
		errno = EINVAL;
		return -1;
	}

	return sys::rename_no_replace(from_folder, from, to_folder, to);
}

int platform::posix_detail::link_no_replace(const int from_folder, const char* const from, const int to_folder,
                                            const char* const to)
{
	if (move_file_failures.link_unsupported)
	{
		errno = EPERM;
		return -1;
	}

	return ::linkat(from_folder, from, to_folder, to, 0);
}

namespace
{
	int rename_no_replace(const std::string& from, const std::string& to)
	{
		return platform::posix_detail::rename_no_replace(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str());
	}

	int link_no_replace(const std::string& from, const std::string& to)
	{
		return platform::posix_detail::link_no_replace(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str());
	}
}

platform::file_op_result platform::move_file(const core::file_path existing, const core::file_path destination,
                                             const bool fail_if_exists)
{
	return move_file(existing, destination, fail_if_exists, true);
}

platform::file_op_result platform::move_file(const core::file_path existing, const core::file_path destination,
                                             const bool fail_if_exists, const bool allow_copy)
{
	const auto from = existing.str();
	const auto to = destination.str();
	const auto failure = [](const int error)
	{
		file_op_result result{error == EEXIST ? file_op_result_code::already_exists : file_op_result_code::failed,
		                      std::string(::strerror(error))};
		result.error = {error, std::generic_category()};
		return result;
	};
	const auto copy_then_unlink = [&]
	{
		auto copied = copy_file(existing, destination, true, false);
		if (copied.failed()) return copied;

		if (::unlink(from.c_str()) != 0)
		{
			return failure(errno);
		}

		return file_op_result{file_op_result_code::ok};
	};

	if (fail_if_exists)
	{
		if (rename_no_replace(from, to) == 0)
		{
			return {file_op_result_code::ok};
		}

		const auto rename_error = errno;
		if (rename_error == EEXIST) return failure(rename_error);

		if (rename_error == EXDEV && allow_copy)
		{
			return copy_then_unlink();
		}

		if (rename_error != ENOSYS && rename_error != EINVAL)
		{
			return failure(rename_error);
		}

		// rename() has no refusal mode, and a stat-then-rename would silently replace a destination
		// created in the window between them. link() refuses atomically with EEXIST, so the pair is
		// the refusal; the source is only unlinked once the new name is known to be this move's.
		if (link_no_replace(from, to) == 0)
		{
			if (::unlink(from.c_str()) == 0)
			{
				return {file_op_result_code::ok};
			}

			const auto unlink_error = errno;
			::unlink(to.c_str());
			return failure(unlink_error);
		}

		if (errno == EEXIST)
		{
			return failure(errno);
		}

		if (allow_copy &&
		    (errno == EXDEV || errno == EPERM || errno == EOPNOTSUPP || errno == EMLINK || errno == ENOSYS))
		{
			return copy_then_unlink();
		}

		return failure(errno);
	}

	if (::rename(from.c_str(), to.c_str()) != 0)
	{
		// rename() cannot cross a filesystem boundary, which the Windows move crosses by copying. A
		// move between two mounts is that copy, then the source removed once the copy is whole. A
		// source that will not go leaves both in place rather than deleting the copy: under Replace
		// the copy is all that remains of what stood at the destination.
		if (errno == EXDEV && allow_copy)
		{
			auto copied = copy_file(existing, destination, fail_if_exists, false);
			if (copied.failed()) return copied;

			if (::unlink(from.c_str()) != 0)
			{
				return failure(errno);
			}

			return {file_op_result_code::ok};
		}

		return failure(errno);
	}

	return {file_op_result_code::ok};
}

platform::file_op_result platform::move_file(const core::folder_path existing, const core::folder_path destination)
{
	if (rename_no_replace(std::string(existing.text()), std::string(destination.text())) == 0)
		return {file_op_result_code::ok};

	const auto error = errno;
	if (error == EEXIST) return {file_op_result_code::already_exists};
	return {file_op_result_code::failed, std::format("Cannot atomically rename directory: {}", ::strerror(error))};
}

void platform::test_posix_move_file_failures(posix_move_file_test_failures failures)
{
	move_file_failures = failures;
}

void platform::test_posix_clear_move_file_failures()
{
	test_posix_move_file_failures({});
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Media services this backend does not have.
///////////////////////////////////////////////////////////////////////////////////////////////////

bool platform::can_write_movies()
{
	return false;
}

platform::movie_writer_ptr platform::create_movie_writer(const platform::movie_writer_request&)
{
	return {};
}

std::string platform::last_error_message()
{
	return errno ? std::strerror(errno) : std::string{};
}

void platform::show_error(const std::string_view text)
{
	std::fprintf(stderr, "%.*s\n", static_cast<int>(text.size()), text.data());
	std::fflush(stderr);
}

void platform::attach_console()
{
	// Standard streams already belong to the invoking terminal on POSIX.
}

void platform::write_stdout(const std::string_view text)
{
	if (!text.empty()) std::fwrite(text.data(), 1, text.size(), stdout);
	std::fflush(stdout);
}

size_t platform::read_stdin(char* const buffer, const size_t capacity)
{
	return buffer && capacity ? std::fread(buffer, 1, capacity, stdin) : 0;
}

namespace
{
	int agent_input = -1;
	int agent_output = -1;

	// How long a read waits before looking again whether the session is stopping.
	constexpr int agent_poll_ms = 100;
}

bool platform::detail::claim_agent_stdio()
{
	std::fflush(stdout);
	agent_input = dup(STDIN_FILENO);
	agent_output = dup(STDOUT_FILENO);
	if (agent_input < 0 || agent_output < 0) return false;

	// Only the protocol reaches the client's end of stdout; whatever else writes there goes to stderr.
	if (dup2(STDERR_FILENO, STDOUT_FILENO) < 0)
	{
		const auto null = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
		if (null >= 0)
		{
			dup2(null, STDOUT_FILENO);
			close(null);
		}
	}

	// A client that closes its end mid-message must not end the process with SIGPIPE: the write fails instead.
	std::signal(SIGPIPE, SIG_IGN);
	return true;
}

std::optional<size_t> platform::detail::read_agent_input(char* const buffer, const size_t capacity)
{
	pollfd input{agent_input, POLLIN, 0};
	const auto ready = poll(&input, 1, agent_poll_ms);
	if (ready == 0 || (ready < 0 && errno == EINTR)) return std::nullopt;
	if (ready < 0) return 0;

	const auto read_bytes = read(agent_input, buffer, capacity);
	if (read_bytes < 0) return errno == EINTR || errno == EAGAIN ? std::nullopt : std::optional<size_t>(0);
	return static_cast<size_t>(read_bytes);
}

bool platform::detail::write_agent_output(const std::string_view bytes)
{
	size_t offset = 0;

	while (offset < bytes.size())
	{
		const auto written = write(agent_output, bytes.data() + offset, bytes.size() - offset);

		if (written < 0)
		{
			if (errno == EINTR) continue;
			return false;
		}

		offset += static_cast<size_t>(written);
	}

	return true;
}

void platform::detail::interrupt_agent_input(std::thread& /*reader*/)
{
	// The read polls, so it notices the session stopping by itself.
}

void platform::detail::write_agent_diagnostic(const std::string_view text)
{
	std::fprintf(stderr, "%.*s\n", static_cast<int>(text.size()), text.data());
	std::fflush(stderr);
}

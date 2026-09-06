// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS's answers to what the SDL and POSIX backends ask of the system - the seams posix/system.h declares -
// and what macOS alone says of the process: its name for the system, the arguments it was started with and the memory
// it uses.

#include "libdesktop/platform.h"
#include "../posix/desktop_internal.h"
#include "../posix/system.h"

#include <crt_externs.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

namespace
{
	bool set_cloexec(const int fd)
	{
		const int flags = ::fcntl(fd, F_GETFD);
		return flags >= 0 && ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
	}

	bool set_nonblocking(const int fd)
	{
		const int flags = ::fcntl(fd, F_GETFL);
		return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
	}

	bool configure_socket(const int fd, const bool non_blocking)
	{
		if (!set_cloexec(fd)) return false;
		if (non_blocking && !set_nonblocking(fd)) return false;
		const int one = 1;
		return ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) == 0;
	}

	void fill_status(const struct stat& st, platform::sys::file_status& status)
	{
		status.size = static_cast<uint64_t>(st.st_size);
		status.modified = st.st_mtimespec;
		if (st.st_birthtimespec.tv_sec > 0 || st.st_birthtimespec.tv_nsec > 0) status.created = st.st_birthtimespec;
		status.identity = {static_cast<uint64_t>(st.st_dev), static_cast<uint64_t>(st.st_ino)};
	}
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Descriptors
///////////////////////////////////////////////////////////////////////////////////////////////////

platform::sys::wake_event::wake_event()
{
	int ends[2] = {-1, -1};
	if (!make_pipe(ends)) return;
	if (!set_nonblocking(ends[0]) || !set_nonblocking(ends[1]))
	{
		::close(ends[0]);
		::close(ends[1]);
		return;
	}
	_read = ends[0];
	_write = ends[1];
}

platform::sys::wake_event::~wake_event()
{
	if (_read >= 0) ::close(_read);
	if (_write >= 0 && _write != _read) ::close(_write);
}

void platform::sys::wake_event::raise() const
{
	if (_write < 0) return;
	constexpr uint8_t byte = 1;
	while (::write(_write, &byte, sizeof(byte)) < 0 && errno == EINTR)
	{
	}
}

bool platform::sys::make_pipe(int (&ends)[2])
{
	if (::pipe(ends) != 0) return false;
	if (!set_cloexec(ends[0]) || !set_cloexec(ends[1]))
	{
		const int saved = errno;
		::close(ends[0]);
		::close(ends[1]);
		ends[0] = ends[1] = -1;
		errno = saved;
		return false;
	}
	return true;
}

int platform::sys::unix_socket(const int type, const bool non_blocking)
{
	const int fd = ::socket(AF_UNIX, type, 0);
	if (fd < 0) return -1;
	if (!configure_socket(fd, non_blocking))
	{
		const int saved = errno;
		::close(fd);
		errno = saved;
		return -1;
	}
	return fd;
}

int platform::sys::accept_connection(const int listener)
{
	const int fd = ::accept(listener, nullptr, nullptr);
	if (fd < 0) return -1;
	if (!configure_socket(fd, true))
	{
		const int saved = errno;
		::close(fd);
		errno = saved;
		return -1;
	}
	return fd;
}

std::optional<uid_t> platform::sys::peer_user(const int connection)
{
	uid_t uid = 0;
	gid_t gid = 0;
	if (::getpeereid(connection, &uid, &gid) != 0) return std::nullopt;
	return uid;
}

int platform::sys::send_flags()
{
	// Darwin sockets carry SO_NOSIGPIPE from unix_socket / accept_connection instead of MSG_NOSIGNAL.
	return 0;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Files
///////////////////////////////////////////////////////////////////////////////////////////////////

bool platform::sys::status_of(const std::string& path, file_status& status)
{
	struct stat st = {};
	if (::stat(path.c_str(), &st) != 0) return false;
	fill_status(st, status);
	return true;
}

bool platform::sys::status_of(const int fd, file_status& status)
{
	struct stat st = {};
	if (::fstat(fd, &st) != 0) return false;
	fill_status(st, status);
	return true;
}

timespec platform::sys::modified_time(const struct stat& status)
{
	return status.st_mtimespec;
}

timespec platform::sys::accessed_time(const struct stat& status)
{
	return status.st_atimespec;
}

int platform::sys::rename_no_replace(const int from_folder, const char* const from, const int to_folder,
                                     const char* const to)
{
	return ::renameatx_np(from_folder, from, to_folder, to, RENAME_EXCL);
}

int platform::sys::open_folder(const char* const path)
{
	return ::open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

void platform::sys::advise_sequential(const int fd)
{
	(void)::fcntl(fd, F_RDAHEAD, 1);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Places and programs
///////////////////////////////////////////////////////////////////////////////////////////////////

std::string platform::sys::executable_path()
{
	uint32_t size = PATH_MAX;
	std::string raw(size, '\0');
	if (::_NSGetExecutablePath(raw.data(), &size) != 0)
	{
		raw.resize(size);
		if (::_NSGetExecutablePath(raw.data(), &size) != 0) return {};
	}
	raw.resize(std::strlen(raw.c_str()));

	char resolved[PATH_MAX] = {};
	if (::realpath(raw.c_str(), resolved)) return resolved;
	return raw;
}

std::string platform::sys::user_folder(const known_folder folder, const std::string& home)
{
	switch (folder)
	{
	case known_folder::app_data: return home + "/Library/Application Support";
	case known_folder::app_cache_data: return home + "/Library/Caches";
	case known_folder::roaming_app_data: return home + "/Library/Preferences";
	case known_folder::downloads: return home + "/Downloads";
	case known_folder::pictures: return home + "/Pictures";
	case known_folder::video: return home + "/Movies";
	case known_folder::music: return home + "/Music";
	case known_folder::documents: return home + "/Documents";
	case known_folder::desktop: return home + "/Desktop";
	default: return {};
	}
}

std::optional<std::string> platform::sys::session_folder()
{
	char buffer[PATH_MAX] = {};
	const auto len = ::confstr(_CS_DARWIN_USER_TEMP_DIR, buffer, sizeof(buffer));
	if (len == 0 || len > sizeof(buffer)) return std::nullopt;

	std::string dir(buffer);
	while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
	if (posix_detail::owned_folder(dir, true, true)) return dir;
	return std::nullopt;
}

std::string_view platform::sys::desktop_opener()
{
	return "open";
}

void platform::sys::guard_display_wakeups()
{
	// Cocoa does not kill the process on wakeup messages to closed windows as Xlib's default error handler does.
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// What macOS says of the process
///////////////////////////////////////////////////////////////////////////////////////////////////

std::string platform::OS()
{
	return "macOS";
}

platform::environment_facts platform::environment()
{
	platform::environment_facts result;
	result.family = platform::os_family::mac;

#if defined(__aarch64__) || defined(__arm64__)
	result.process = platform::machine_arch::arm64;
#elif defined(__x86_64__)
	result.process = platform::machine_arch::x64;
#else
	result.process = platform::machine_arch::other;
#endif

	result.machine = result.process;

#if defined(__x86_64__)
	int translated = 0;
	size_t size = sizeof(translated);
	if (::sysctlbyname("sysctl.proc_translated", &translated, &size, nullptr, 0) == 0 && translated == 1)
		result.machine = platform::machine_arch::arm64;
#endif

	return result;
}

std::vector<std::string> platform::command_line_arguments()
{
	const auto* const argc_ptr = ::_NSGetArgc();
	const auto* const argv_ptr = ::_NSGetArgv();
	if (!argc_ptr || !argv_ptr || !*argv_ptr || *argc_ptr <= 0) return {};

	const auto count = static_cast<size_t>(*argc_ptr);
	char** const argv = *argv_ptr;
	std::vector<std::string> result;
	result.reserve(count);
	for (size_t i = 0; i < count; ++i) result.emplace_back(argv[i] ? argv[i] : "");
	return result;
}

bool platform::memory_usage(memory_usage_t& result)
{
	task_vm_info_data_t info{};
	mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
	if (::task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
		return false;

	result = {};
	result.working_set = static_cast<int64_t>(info.resident_size);
	result.peak_working_set = static_cast<int64_t>(std::max(info.resident_size, info.resident_size_peak));
	result.private_working_set = static_cast<int64_t>(info.internal);
	result.shared_working_set = static_cast<int64_t>(info.external);
	result.commit = static_cast<int64_t>(info.phys_footprint);
	return true;
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Linux's answers to what the SDL and POSIX backends ask of the system - the seams posix/system.h declares -
// and what Linux alone says of the process: its name for the system, the arguments it was started with and the memory
// it uses.

#include "libdesktop/platform.h"
#include <fstream>
#include "../posix/desktop_internal.h"
#include <fstream>
#include "../posix/system.h"
#include <fstream>

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#ifndef LIBDESKTOP_STATIC_JPEG
// jpeglib.h needs FILE and size_t declared before it.
#include <jpeglib.h>
#endif

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1 << 0)
#endif

///////////////////////////////////////////////////////////////////////////////////////////////////
// Descriptors
///////////////////////////////////////////////////////////////////////////////////////////////////

platform::sys::wake_event::wake_event() : _read(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)), _write(_read)
{
}

platform::sys::wake_event::~wake_event()
{
	if (_read >= 0) ::close(_read);
	if (_write >= 0 && _write != _read) ::close(_write);
}

void platform::sys::wake_event::raise() const
{
	if (_write < 0) return;
	while (::eventfd_write(_write, 1) < 0 && errno == EINTR)
	{
	}
}

bool platform::sys::make_pipe(int (&ends)[2])
{
	return ::pipe2(ends, O_CLOEXEC) == 0;
}

int platform::sys::unix_socket(const int type, const bool non_blocking)
{
	return ::socket(AF_UNIX, type | SOCK_CLOEXEC | (non_blocking ? SOCK_NONBLOCK : 0), 0);
}

int platform::sys::accept_connection(const int listener)
{
	return ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
}

std::optional<uid_t> platform::sys::peer_user(const int connection)
{
	ucred credentials{};
	socklen_t size = sizeof(credentials);
	if (::getsockopt(connection, SOL_SOCKET, SO_PEERCRED, &credentials, &size) != 0) return std::nullopt;
	return credentials.uid;
}

int platform::sys::send_flags()
{
	return MSG_NOSIGNAL;
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Files
///////////////////////////////////////////////////////////////////////////////////////////////////

namespace
{
	// statx where the kernel and the file system have it, for the birth time; false with errno where not, ENOSYS,
	// EINVAL or EOPNOTSUPP saying stat is to be asked instead.
	bool extended_status(const int folder, const char* const name, const int flags, platform::sys::file_status& status)
	{
		struct statx extended = {};
		if (::statx(folder, name, flags | AT_STATX_SYNC_AS_STAT, STATX_BASIC_STATS | STATX_BTIME, &extended) != 0)
			return false;

		status.size = extended.stx_size;
		status.modified = {extended.stx_mtime.tv_sec, extended.stx_mtime.tv_nsec};
		if ((extended.stx_mask & STATX_BTIME) != 0)
			status.created = timespec{extended.stx_btime.tv_sec, extended.stx_btime.tv_nsec};
		if ((extended.stx_mask & STATX_INO) != 0)
			status.identity = {static_cast<uint64_t>(makedev(extended.stx_dev_major, extended.stx_dev_minor)),
			                   extended.stx_ino};
		return true;
	}

	bool statx_unavailable()
	{
		return errno == ENOSYS || errno == EINVAL || errno == EOPNOTSUPP;
	}

	// stat knows no birth time.
	void basic_status(const struct stat& st, platform::sys::file_status& status)
	{
		status.size = static_cast<uint64_t>(st.st_size);
		status.modified = st.st_mtim;
		status.identity = {static_cast<uint64_t>(st.st_dev), static_cast<uint64_t>(st.st_ino)};
	}
}

bool platform::sys::status_of(const std::string& path, file_status& status)
{
	if (extended_status(AT_FDCWD, path.c_str(), 0, status)) return true;
	if (!statx_unavailable()) return false;

	struct stat st = {};
	if (::stat(path.c_str(), &st) != 0) return false;
	basic_status(st, status);
	return true;
}

bool platform::sys::status_of(const int fd, file_status& status)
{
	if (extended_status(fd, "", AT_EMPTY_PATH, status)) return true;
	if (!statx_unavailable()) return false;

	struct stat st = {};
	if (::fstat(fd, &st) != 0) return false;
	basic_status(st, status);
	return true;
}

timespec platform::sys::modified_time(const struct stat& status)
{
	return status.st_mtim;
}

timespec platform::sys::accessed_time(const struct stat& status)
{
	return status.st_atim;
}

int platform::sys::rename_no_replace(const int from_folder, const char* const from, const int to_folder,
                                     const char* const to)
{
	return static_cast<int>(::syscall(SYS_renameat2, from_folder, from, to_folder, to, RENAME_NOREPLACE));
}

int platform::sys::open_folder(const char* const path)
{
	return ::open(path, O_PATH | O_DIRECTORY | O_CLOEXEC);
}

void platform::sys::advise_sequential(const int fd)
{
	::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// Places and programs
///////////////////////////////////////////////////////////////////////////////////////////////////

std::string platform::sys::executable_path()
{
	char buffer[PATH_MAX] = {};
	const auto len = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
	return len > 0 ? std::string(buffer, static_cast<size_t>(len)) : std::string{};
}

namespace
{
	std::string env_or(const char* name, const std::string& fallback)
	{
		const auto* const value = std::getenv(name);
		return value != nullptr && *value != 0 ? std::string(value) : fallback;
	}
}

// The XDG base directory specification, and the user directories xdg-user-dirs names, read from the environment.
std::string platform::sys::user_folder(const known_folder folder, const std::string& home)
{
	switch (folder)
	{
	case known_folder::app_data: return env_or("XDG_DATA_HOME", home + "/.local/share");
	case known_folder::app_cache_data: return env_or("XDG_CACHE_HOME", home + "/.cache");
	case known_folder::roaming_app_data: return env_or("XDG_CONFIG_HOME", home + "/.config");
	case known_folder::downloads: return env_or("XDG_DOWNLOAD_DIR", home + "/Downloads");
	case known_folder::pictures: return env_or("XDG_PICTURES_DIR", home + "/Pictures");
	case known_folder::video: return env_or("XDG_VIDEOS_DIR", home + "/Videos");
	case known_folder::music: return env_or("XDG_MUSIC_DIR", home + "/Music");
	case known_folder::documents: return env_or("XDG_DOCUMENTS_DIR", home + "/Documents");
	case known_folder::desktop: return env_or("XDG_DESKTOP_DIR", home + "/Desktop");
	default: return {};
	}
}

std::optional<std::string> platform::sys::session_folder()
{
	const auto* const runtime = std::getenv("XDG_RUNTIME_DIR");
	if (!runtime || runtime[0] != '/') return std::nullopt;

	std::string base(runtime);

	// Flatpak makes the rest of the runtime folder each instance's own, and shares this one among the instances of an
	// app. The runtime folder above it on the host is private, so the folder itself need not be.
	const auto* const app = std::getenv("FLATPAK_ID");
	const std::string_view id = app ? app : "";
	if (!id.empty() && id != "." && id != ".." && !id.contains('/'))
	{
		auto shared = std::format("{}/app/{}", base, id);
		if (posix_detail::owned_folder(shared, true, false)) return shared;
	}
	if (posix_detail::owned_folder(base, true, true)) return base;
	return std::nullopt;
}

std::string_view platform::sys::desktop_opener()
{
	return "xdg-open";
}

#ifndef LIBDESKTOP_STATIC_JPEG
// The soname of the ABI jpeglib.h describes.
const char* platform::sys::libjpeg_library()
{
	return JPEG_LIB_VERSION >= 80 ? "libjpeg.so.8" : JPEG_LIB_VERSION >= 70 ? "libjpeg.so.7" : "libjpeg.so.62";
}
#endif

///////////////////////////////////////////////////////////////////////////////////////////////////
// What Linux says of the process
///////////////////////////////////////////////////////////////////////////////////////////////////

std::string platform::OS()
{
	return "Linux";
}

// There is no Linux packaging yet, so the only honest answers are the family and the architecture this binary was
// built for. A field with nothing behind it reports unknown rather than a plausible value: with daily aggregates a
// wrong reading cannot be revisited.
platform::environment_facts platform::environment()
{
	platform::environment_facts result;
	result.family = platform::os_family::linux_;

#if defined(__aarch64__)
	result.process = platform::machine_arch::arm64;
#elif defined(__arm__)
	result.process = platform::machine_arch::arm32;
#elif defined(__x86_64__)
	result.process = platform::machine_arch::x64;
#elif defined(__i386__)
	result.process = platform::machine_arch::x86;
#elif defined(__riscv) && __riscv_xlen == 64
	result.process = platform::machine_arch::riscv64;
#else
	result.process = platform::machine_arch::other;
#endif

	// Nothing here emulates, so the native machine is the one the process runs on. When a Linux
	// build ships this needs the same treatment IsWow64Process2 gives it on Windows.
	result.machine = result.process;
	return result;
}

// /proc keeps what the process was started with, each argument ended by a NUL.
std::vector<std::string> platform::command_line_arguments()
{
	std::ifstream file("/proc/self/cmdline", std::ios::binary);
	std::vector<std::string> result;
	std::string argument;
	while (std::getline(file, argument, '\0')) result.push_back(argument);
	return result;
}

namespace
{
	// The bytes in a line of /proc/self/status that counts kilobytes, such as "VmRSS:   12345 kB".
	std::optional<int64_t> status_bytes(const std::string_view status, const std::string_view name)
	{
		for (size_t start = 0; start < status.size();)
		{
			const auto end = std::min(status.find('\n', start), status.size());
			auto line = status.substr(start, end - start);
			start = end + 1;
			if (!line.starts_with(name) || line.size() == name.size() || line[name.size()] != ':') continue;

			line.remove_prefix(name.size() + 1);
			while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
			uint64_t kilobytes = 0;
			const auto [last, error] = std::from_chars(line.data(), line.data() + line.size(), kilobytes);
			if (error != std::errc{}) return std::nullopt;
			return static_cast<int64_t>(kilobytes) * 1024;
		}
		return std::nullopt;
	}
}

// The kernel's counts for the process, as the working set is on Windows: the resident set is the working set, with its
// peak; the part of it that is anonymous memory is private, and the part that is files and shared memory, which other
// processes may map, is shared; and the commit is the writable private address space the kernel may have to back with
// memory or swap. Where the kernel does not split the resident set the parts are left at nothing, as on Windows when
// the pages cannot be queried.
bool platform::memory_usage(memory_usage_t& result)
{
	std::ifstream file("/proc/self/status");
	const std::string status{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};

	const auto resident = status_bytes(status, "VmRSS");
	if (!resident) return false;

	result = {};
	result.working_set = *resident;
	result.peak_working_set = status_bytes(status, "VmHWM").value_or(*resident);
	result.private_working_set = status_bytes(status, "RssAnon").value_or(0);
	result.shared_working_set = status_bytes(status, "RssFile").value_or(0) +
	                            status_bytes(status, "RssShmem").value_or(0);
	result.commit = status_bytes(status, "VmData").value_or(0) + status_bytes(status, "VmStk").value_or(0);
	return true;
}

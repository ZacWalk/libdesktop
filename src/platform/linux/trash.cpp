// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Linux Trash under the freedesktop.org Trash specification 1.0: the mounts that decide where a trash
// can be made, the .trashinfo written before an item moves, and which mounts keep none - networks, Windows drives and
// memory. An item is moved by one rename, so a trash is only ever made on the item's own file system; a folder is
// trashed whole. The directorysizes cache is not kept: a folder's disk size means walking it, which would make trashing
// a large folder cost what a copy does, and a reader that finds no entry works the size out itself, as the
// specification says.

#include "libdesktop/platform.h"
#include "trash.h"
#include "../posix/system.h"

#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1 << 0)
#endif

std::optional<platform::linux_detail::trash_environment> platform::linux_detail::test_trash_environment;
int platform::linux_detail::test_trash_rename_error = 0;

namespace platform::linux_detail
{
	namespace
	{
		// NAME_MAX less ".trashinfo" and a counter, so a name in files/ and its info file's both fit.
		constexpr size_t max_stored_name = 235;
		constexpr int max_name_attempts = 100'000;

		std::string failure_text(const int error)
		{
			return std::generic_category().message(error);
		}

		file_op_result refused(const std::string_view path, const int error, const std::string_view why = {})
		{
			file_op_result result{file_op_result_code::failed,
			                      std::format("Cannot move {} to the Trash: {}", path,
			                                  why.empty() ? failure_text(error) : std::string(why))};
			result.error = {error, std::generic_category()};
			return result;
		}

		// Of an absolute path with no trailing separator; the root is its own.
		std::string_view parent_of(const std::string_view path)
		{
			const auto slash = path.find_last_of('/');
			return slash == std::string_view::npos || slash == 0 ? std::string_view("/") : path.substr(0, slash);
		}

		std::string_view file_name_of(const std::string_view path)
		{
			return path.substr(path.find_last_of('/') + 1);
		}

		std::string child_path(const std::string_view directory, const std::string_view name)
		{
			return directory.ends_with('/') ? std::format("{}{}", directory, name)
			                                : std::format("{}/{}", directory, name);
		}

		std::string deletion_date()
		{
			const auto now = std::time(nullptr);
			std::tm local{};
			if (::localtime_r(&now, &local) == nullptr) ::gmtime_r(&now, &local);

			return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}", local.tm_year + 1900, local.tm_mon + 1,
			                   local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
		}

		// mkdir -p with the mode a trash has: only its owner may look in it.
		int make_directories(const std::string& path)
		{
			std::string partial;

			for (size_t i = 1; i <= path.size(); ++i)
			{
				if (i < path.size() && path[i] != '/') continue;

				partial.assign(path, 0, i);
				if (::mkdir(partial.c_str(), 0700) != 0 && errno != EEXIST) return errno;
			}

			struct stat info = {};
			if (::stat(path.c_str(), &info) != 0) return errno;
			return S_ISDIR(info.st_mode) ? 0 : ENOTDIR;
		}

		int make_trash_layout(const std::string& trash)
		{
			if (const auto error = make_directories(child_path(trash, "files")); error != 0) return error;
			return make_directories(child_path(trash, "info"));
		}

		// A directory of the user's, made if it is missing: someone else's, or a link to one, is not a place to put
		// what the user deleted. Without create it says whether the directory could be used or made.
		trash_lookup own_directory(const std::string& path, const bool create)
		{
			struct stat info = {};

			if (::lstat(path.c_str(), &info) != 0)
			{
				if (errno != ENOENT) return {{}, errno};

				if (!create)
				{
					const std::string parent(parent_of(path));
					return ::access(parent.c_str(), W_OK | X_OK) == 0 ? trash_lookup{path, 0} : trash_lookup{{}, errno};
				}

				if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) return {{}, errno};
				if (::lstat(path.c_str(), &info) != 0) return {{}, errno};
			}

			if (!S_ISDIR(info.st_mode)) return {{}, ENOTDIR};
			if (info.st_uid != ::getuid()) return {{}, EACCES};
			if (!create && ::access(path.c_str(), W_OK | X_OK) != 0) return {{}, errno};
			return {path, 0};
		}

		// The top directory of a directory that exists: its mount point, or inside that mount the boundary of a file
		// system the table does not list, as a Btrfs subvolume has.
		std::string top_directory_of(const mount_table& mounts, const std::string& directory)
		{
			const auto* const mount = mounts.find(directory);
			std::string mount_point = mount != nullptr ? mount->mount_point : "/";

			struct stat info = {};
			if (::stat(directory.c_str(), &info) != 0) return mount_point;

			auto current = directory;

			while (current != mount_point && current != "/")
			{
				const std::string above(parent_of(current));
				struct stat above_info = {};
				if (::stat(above.c_str(), &above_info) != 0 || above_info.st_dev != info.st_dev) break;
				current = above;
			}

			return current;
		}

		// An item already in a trash is deleted, not trashed again into a trash that would then hold its own contents.
		bool is_in_trash(const std::string_view item, const std::string_view home, const std::string_view top)
		{
			if (!home.empty() && path_is_within(item, home)) return true;

			const auto prefix = top == "/" ? std::string_view() : top;
			const auto uid = ::getuid();
			return path_is_within(item, std::format("{}/.Trash-{}", prefix, uid)) ||
			       path_is_within(item, std::format("{}/.Trash/{}", prefix, uid));
		}

		// The counter goes before the extension, as GLib's does, so a trashed photo is still a .jpg to the desktop's
		// Trash view. A name is truncated on a character boundary to leave its info file's name room, and then takes
		// the counter at its end: the counter also parts names that truncate alike.
		std::string stored_name(std::string_view name, const int attempt)
		{
			if (name.size() > max_stored_name)
			{
				auto cut = max_stored_name;
				while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) --cut;
				name = name.substr(0, cut);
				return attempt == 1 ? std::string(name) : std::format("{}.{}", name, attempt);
			}

			if (attempt == 1) return std::string(name);

			// A leading dot is a hidden file's, not an extension's.
			const auto dot = name.find_last_of('.');
			const auto split = dot == std::string_view::npos || dot == 0 ? name.size() : dot;
			return std::format("{}.{}{}", name.substr(0, split), attempt, name.substr(split));
		}

		bool write_all(const int fd, const std::string_view text)
		{
			for (size_t done = 0; done < text.size();)
			{
				const auto written = ::write(fd, text.data() + done, text.size() - done);

				if (written < 0)
				{
					if (errno == EINTR) continue;
					return false;
				}

				if (written == 0)
				{
					errno = EIO;
					return false;
				}

				done += static_cast<size_t>(written);
			}

			return true;
		}

		// Fails with EEXIST when the name is taken, which is what lets two processes trashing one name get two names.
		int create_info_file(const std::string& path, const std::string_view text)
		{
			const auto fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
			if (fd < 0) return errno;

			auto error = 0;
			if (!write_all(fd, text)) error = errno;
			// A file system with no fsync has nothing to wait for.
			else if (::fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) error = errno;
			if (::close(fd) != 0 && error == 0) error = errno;
			if (error != 0) ::unlink(path.c_str());
			return error;
		}

		int rename_into_trash(const std::string& from, const std::string& to)
		{
			if (test_trash_rename_error != 0)
			{
				errno = test_trash_rename_error;
				return -1;
			}

			// Where the file system has it, RENAME_NOREPLACE keeps even a race from replacing an entry in files/.
			if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0) return 0;
			if (errno != EINVAL && errno != ENOSYS) return -1;
			return ::rename(from.c_str(), to.c_str());
		}

		// Why a mount keeps no Trash, in words the user can read; empty where it can have one.
		std::string no_trash_reason(const mount_entry& mount)
		{
			if (is_network_mount(mount)) return "it is on a network file system";

			// A trash at its top directory would litter the root of a Windows drive.
			if (is_windows_drive(mount)) return "it is on a Windows drive";

			// Nothing on it outlasts a boot, and the desktop's Trash view lists no trash made there, so a trash made
			// there would promise a recovery the user cannot find.
			if (is_virtual_mount(mount))
			{
				return std::format("it is on a {} file system, which keeps no Trash", mount.fs_type);
			}

			return {};
		}

		struct trash_choice
		{
			trash_directory directory;
			int error = 0;
			std::string why{};
		};

		trash_choice choose_trash(const mount_table& mounts, const trash_environment& environment,
		                          const std::string& folder)
		{
			const auto top = top_directory_of(mounts, folder);

			// The home trash serves the file system it is on, and so is made even when this item is elsewhere: that
			// is how its file system is known.
			if (const auto home = home_trash_directory(environment); !home.empty())
			{
				char resolved[PATH_MAX];

				if (const auto error = make_trash_layout(home); error != 0)
				{
					core::log_once(__FUNCTION__,
					               std::format("The home Trash {} cannot be made: {}", home, failure_text(error)));
				}
				else if (::realpath(home.c_str(), resolved) != nullptr && top_directory_of(mounts, resolved) == top)
				{
					return {{resolved, {}}};
				}
			}

			if (const auto* const mount = mounts.find(top); mount != nullptr)
			{
				if (auto why = no_trash_reason(*mount); !why.empty()) return {{}, ENOTSUP, std::move(why)};
			}

			const auto lookup = top_directory_trash(top, true);

			if (lookup.error != 0)
			{
				return {{},
				        lookup.error,
				        std::format("no Trash can be made at {}: {}", top, failure_text(lookup.error))};
			}

			return {{lookup.path, top}};
		}
	}

	trash_environment current_trash_environment()
	{
		if (test_trash_environment) return *test_trash_environment;

		trash_environment result;

		if (const auto* const value = std::getenv("XDG_DATA_HOME")) result.xdg_data_home = value;

		// A service or a cleared environment may have no HOME, and the account database knows where the user's is.
		if (const auto* const value = std::getenv("HOME"); value != nullptr && value[0] == '/')
		{
			result.home = value;
		}
		else
		{
			std::vector<char> buffer(4096);
			passwd account = {};
			passwd* found = nullptr;

			if (::getpwuid_r(::getuid(), &account, buffer.data(), buffer.size(), &found) == 0 && found != nullptr &&
			    found->pw_dir != nullptr && found->pw_dir[0] == '/')
			{
				result.home = found->pw_dir;
			}
		}

		static const bool flatpak = ::access("/.flatpak-info", F_OK) == 0;
		result.flatpak = flatpak;
		return result;
	}

	std::string home_trash_directory(const trash_environment& environment)
	{
		// The base directory specification ignores a relative $XDG_DATA_HOME.
		if (!environment.flatpak && environment.xdg_data_home.starts_with('/'))
		{
			return child_path(environment.xdg_data_home, "Trash");
		}

		return environment.home.empty() ? std::string() : child_path(environment.home, ".local/share/Trash");
	}

	std::string percent_encode_path(const std::string_view path)
	{
		constexpr std::string_view digits = "0123456789ABCDEF";
		constexpr std::string_view unreserved_marks = "-_.!~*'()/";
		std::string result;
		result.reserve(path.size());

		for (const auto c : path)
		{
			const auto is_plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
			                      unreserved_marks.find(c) != std::string_view::npos;

			if (is_plain)
			{
				result += c;
			}
			else
			{
				result += '%';
				result += digits[static_cast<unsigned char>(c) >> 4];
				result += digits[static_cast<unsigned char>(c) & 0x0F];
			}
		}

		return result;
	}

	trash_lookup top_directory_trash(const std::string_view top_directory, const bool create)
	{
		const auto uid = ::getuid();
		const std::string prefix(top_directory == "/" ? std::string_view() : top_directory);
		const auto shared = prefix + "/.Trash";
		struct stat info = {};

		if (::lstat(shared.c_str(), &info) == 0)
		{
			if (S_ISDIR(info.st_mode) && (info.st_mode & S_ISVTX) != 0)
			{
				if (auto own = own_directory(std::format("{}/{}", shared, uid), create); own.error == 0) return own;
			}
			else if (create)
			{
				core::log_once(__FUNCTION__,
				               std::format("{} is not a sticky directory or is a symbolic link, so it is not used",
				                           shared));
			}
		}

		return own_directory(std::format("{}/.Trash-{}", prefix, uid), create);
	}

	file_op_result move_into_trash(const trash_directory& trash, const std::string_view item)
	{
		if (const auto error = make_trash_layout(trash.path); error != 0)
		{
			return refused(item, error, std::format("{}: {}", trash.path, failure_text(error)));
		}

		const auto name = file_name_of(item);
		const auto top = std::string_view(trash.top_directory);
		const auto relative = !top.empty() && item.size() > top.size() && path_is_within(item, top);
		const auto recorded = relative ? item.substr(top == "/" ? 1 : top.size() + 1) : item;
		const auto text = std::format("[Trash Info]\nPath={}\nDeletionDate={}\n", percent_encode_path(recorded),
		                              deletion_date());
		const std::string item_text(item);

		for (auto attempt = 1; attempt <= max_name_attempts; ++attempt)
		{
			const auto stored = stored_name(name, attempt);
			const auto moved_to = child_path(child_path(trash.path, "files"), stored);
			const auto info = child_path(child_path(trash.path, "info"), stored + ".trashinfo");

			// An entry in files/ that no info file names is not ours to replace.
			struct stat existing = {};
			if (::lstat(moved_to.c_str(), &existing) == 0) continue;
			if (errno != ENOENT) return refused(item, errno);

			const auto created = create_info_file(info, text);
			if (created == EEXIST) continue;
			if (created != 0) return refused(item, created);

			if (rename_into_trash(item_text, moved_to) == 0) return {file_op_result_code::ok};

			const auto error = errno;
			::unlink(info.c_str());
			if (error == EEXIST || error == ENOTEMPTY) continue;
			return refused(item, error);
		}

		return refused(item, EEXIST, "no free name was found in the Trash");
	}

	bool can_trash(const mount_table& mounts, const trash_environment& environment, const std::string_view path)
	{
		const auto item = lexical_absolute(path);
		if (item.empty() || item == "/") return false;

		const auto* const mount = mounts.find(parent_of(item));
		if (mount == nullptr) return false;

		const auto home = home_trash_directory(environment);
		if (is_in_trash(item, home, mount->mount_point)) return false;

		// The home trash serves its own mount, whatever kind that is: a home on NFS or on tmpfs trashes within itself.
		if (!home.empty())
		{
			const auto* const home_mount = mounts.find(home);
			if (home_mount != nullptr && home_mount->mount_point == mount->mount_point) return true;
		}

		if (!no_trash_reason(*mount).empty()) return false;
		return top_directory_trash(mount->mount_point, false).error == 0;
	}

	file_op_result trash_item(const mount_table& mounts, const trash_environment& environment, std::string_view path)
	{
		while (path.size() > 1 && path.back() == '/') path.remove_suffix(1);

		// The entry is moved, never what a symbolic link points to, so only its directory is resolved.
		const auto slash = path.find_last_of('/');
		const auto name = slash == std::string_view::npos ? path : path.substr(slash + 1);
		const std::string directory(slash == std::string_view::npos ? "." : slash == 0 ? "/" : path.substr(0, slash));
		if (name.empty() || name == "." || name == "..") return refused(path, EINVAL);

		struct stat entry = {};
		if (::lstat(std::string(path).c_str(), &entry) != 0) return refused(path, errno);

		char resolved[PATH_MAX];
		if (::realpath(directory.c_str(), resolved) == nullptr) return refused(path, errno);

		// Checked before anything is made, since a rename that is bound to fail would only leave a trash behind.
		const std::string folder(resolved);
		if (::access(folder.c_str(), W_OK | X_OK) != 0) return refused(path, errno);

		const auto choice = choose_trash(mounts, environment, folder);
		if (choice.error != 0) return refused(path, choice.error, choice.why);

		const auto item = child_path(folder, name);
		if (path_is_within(item, choice.directory.path)) return refused(path, EPERM, "it is in a Trash already");

		return move_into_trash(choice.directory, item);
	}

	trash_session::trash_session(const delete_mode mode) : _mode(mode)
	{
		if (mode == delete_mode::permanent) return;

		_mounts = read_mount_table();
		_environment = current_trash_environment();
	}

	std::optional<file_op_result> trash_session::move(const std::string_view path)
	{
		if (_mode == delete_mode::permanent) return std::nullopt;

		auto result = trash_item(_mounts, _environment, path);
		// Recycling alone, what cannot be trashed is left where it is; Linux has no one to ask before destroying it.
		if (result.success() || _mode == delete_mode::recycle || _mode == delete_mode::recycle_only) return result;

		// Its caller has agreed to a permanent delete of what cannot be trashed, so this one goes ahead. The first says
		// why; a delete of thousands of items on a share would otherwise log each.
		if (!_logged) core::log("delete_items", result.error_message);
		_logged = true;
		return std::nullopt;
	}
}

// A network mount, a WSL drive or a tmpfs has no Trash, so a delete there is permanent and the interface says so.
bool platform::can_recycle(const std::vector<core::file_path>& files, const std::vector<core::folder_path>& folders)
{
	const auto mounts = linux_detail::cached_mount_table();
	const auto environment = linux_detail::current_trash_environment();

	for (const auto& file : files)
	{
		if (!linux_detail::can_trash(*mounts, environment, file.str())) return false;
	}

	for (const auto& folder : folders)
	{
		if (!linux_detail::can_trash(*mounts, environment, folder.text())) return false;
	}

	return true;
}

std::string_view platform::wastebasket_name()
{
	return "Trash";
}

std::function<std::optional<platform::file_op_result>(std::string_view)> platform::sys::wastebasket(
	const delete_mode mode)
{
	return [session = std::make_shared<linux_detail::trash_session>(mode)](const std::string_view path)
	{
		return session->move(path);
	};
}

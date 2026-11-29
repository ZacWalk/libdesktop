// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The kernel's mount table as /proc/self/mountinfo gives it, the mount a path is on, and what a mount is: a
// network, a Windows drive under WSL, or memory.

#include "mount_table.h"

#include <fcntl.h>
#include <sys/sysmacros.h>
#include <unistd.h>

std::optional<std::string> platform::linux_detail::test_mountinfo;

namespace platform::linux_detail
{
	namespace
	{
		constexpr auto mount_table_lifetime = std::chrono::seconds(2);

		bool listed(const std::span<const std::string_view> types, const std::string_view type)
		{
			return std::ranges::find(types, type) != types.end();
		}

		std::string read_whole_file(const char* const path)
		{
			std::string text;
			const auto fd = ::open(path, O_RDONLY | O_CLOEXEC);
			if (fd < 0) return text;

			char buffer[16384];

			for (;;)
			{
				// NOLINTNEXTLINE(clang-analyzer-unix.BlockInCriticalSection): /proc answers at once
				const auto count = ::read(fd, buffer, sizeof(buffer));
				if (count < 0 && errno == EINTR) continue;
				if (count <= 0) break;
				text.append(buffer, static_cast<size_t>(count));
			}

			::close(fd);
			return text;
		}

		// The kernel writes a space, tab, newline or backslash in a mountinfo field as an octal escape: \040. What is
		// not the three digits of a byte is no escape, and stays as written.
		std::string unescape_mount_field(const std::string_view field)
		{
			const auto is_digit = [&field](const size_t at, const char highest)
			{
				return field[at] >= '0' && field[at] <= highest;
			};
			std::string result;
			result.reserve(field.size());

			for (size_t i = 0; i < field.size(); ++i)
			{
				if (field[i] == '\\' && i + 3 < field.size() && is_digit(i + 1, '3') && is_digit(i + 2, '7') &&
				    is_digit(i + 3, '7'))
				{
					result += static_cast<char>(((field[i + 1] - '0') << 6) | ((field[i + 2] - '0') << 3) |
					                            (field[i + 3] - '0'));
					i += 3;
				}
				else
				{
					result += field[i];
				}
			}

			return result;
		}

		std::optional<mount_entry> parse_mountinfo_line(const std::string_view line)
		{
			// id parent major:minor root mount-point options [optional fields] - fs-type source super-options
			std::vector<std::string_view> fields;

			for (size_t start = 0; start <= line.size();)
			{
				const auto end = line.find(' ', start);
				fields.push_back(line.substr(start, end == std::string_view::npos ? end : end - start));
				if (end == std::string_view::npos) break;
				start = end + 1;
			}

			// The optional fields are any number, so the file system's fields are found by their separator.
			constexpr size_t first_optional_field = 6;
			auto separator = first_optional_field;
			while (separator < fields.size() && fields[separator] != "-") ++separator;
			if (separator + 2 >= fields.size()) return std::nullopt;

			const auto device = fields[2];
			const auto colon = device.find(':');
			if (colon == std::string_view::npos) return std::nullopt;

			unsigned major_number = 0;
			unsigned minor_number = 0;
			const auto* const device_end = device.data() + device.size();

			if (std::from_chars(device.data(), device.data() + colon, major_number).ec != std::errc{} ||
			    std::from_chars(device.data() + colon + 1, device_end, minor_number).ec != std::errc{})
			{
				return std::nullopt;
			}

			mount_entry result;
			result.device = makedev(major_number, minor_number);
			result.root = unescape_mount_field(fields[3]);
			result.mount_point = unescape_mount_field(fields[4]);
			if (!result.mount_point.starts_with('/')) return std::nullopt;

			result.fs_type = std::string(fields[separator + 1]);
			result.source = unescape_mount_field(fields[separator + 2]);
			result.options = std::string(fields[5]);
			if (separator + 3 < fields.size()) result.options += "," + std::string(fields[separator + 3]);
			return result;
		}
	}

	const mount_entry* mount_table::find(const std::string_view path) const
	{
		const mount_entry* result = nullptr;

		for (const auto& mount : mounts)
		{
			if (!path_is_within(path, mount.mount_point)) continue;
			if (result == nullptr || mount.mount_point.size() >= result->mount_point.size()) result = &mount;
		}

		return result;
	}

	mount_table parse_mount_table(const std::string_view text)
	{
		mount_table result;

		for (size_t start = 0; start < text.size();)
		{
			const auto end = text.find('\n', start);
			const auto line = text.substr(start, end == std::string_view::npos ? end : end - start);
			if (auto entry = parse_mountinfo_line(line)) result.mounts.push_back(std::move(*entry));
			if (end == std::string_view::npos) break;
			start = end + 1;
		}

		return result;
	}

	mount_table read_mount_table()
	{
		return parse_mount_table(test_mountinfo ? *test_mountinfo : read_whole_file("/proc/self/mountinfo"));
	}

	std::shared_ptr<const mount_table> cached_mount_table()
	{
		if (test_mountinfo) return std::make_shared<const mount_table>(read_mount_table());

		static std::mutex mutex;
		static std::shared_ptr<const mount_table> table;
		static std::chrono::steady_clock::time_point read_at;

		const std::lock_guard lock(mutex);
		const auto now = std::chrono::steady_clock::now();

		if (!table || now - read_at > mount_table_lifetime)
		{
			table = std::make_shared<const mount_table>(read_mount_table());
			read_at = now;
		}

		return table;
	}

	bool path_is_within(const std::string_view path, const std::string_view directory)
	{
		if (!path.starts_with(directory)) return false;
		return path.size() == directory.size() || directory.ends_with('/') || path[directory.size()] == '/';
	}

	std::string lexical_absolute(const std::string_view path)
	{
		if (path.empty()) return {};

		std::error_code error;
		auto result = std::filesystem::absolute(std::filesystem::path(path), error).lexically_normal().string();
		if (error) return {};

		while (result.size() > 1 && result.back() == '/') result.pop_back();
		return result;
	}

	bool is_windows_drive(const mount_entry& mount)
	{
		if (mount.fs_type == "drvfs") return true;
		if (mount.fs_type != "9p") return false;

		const auto is_letter = [](const char c)
		{
			return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
		};

		// Over 9p a drive has aname=drvfs and a drive or share as its source, and WSL mounts one at /mnt/<letter>.
		return mount.options.find("aname=drvfs") != std::string::npos ||
		       (mount.source.size() >= 2 && is_letter(mount.source[0]) && mount.source[1] == ':') ||
		       mount.source.starts_with("\\\\") ||
		       (mount.mount_point.size() == 6 && mount.mount_point.starts_with("/mnt/") &&
		        is_letter(mount.mount_point[5]));
	}

	bool is_network_mount(const mount_entry& mount)
	{
		if (is_windows_drive(mount)) return mount.source.starts_with("\\\\");

		// A FUSE file system is named for what it serves, as fuse.sshfs is, and is a network's only where that is a
		// known remote client: a name not in the list below is local.
		std::string_view type = mount.fs_type;
		if (type.starts_with("fuse.")) type.remove_prefix(5);

		// autofs is one: reaching a path under it that is not mounted yet mounts it, often over a network.
		constexpr std::string_view network_types[] = {"afs",        "autofs",    "beegfs",    "blobfuse2",
		                                              "ceph",       "ceph-fuse", "cifs",      "coda",
		                                              "curlftpfs",  "davfs",     "davfs2",    "gcsfuse",
		                                              "gfs",        "gfs2",      "glusterfs", "goofys",
		                                              "gvfsd-fuse", "juicefs",   "lustre",    "mountpoint-s3",
		                                              "ncp",        "ncpfs",     "nfs",       "nfs4",
		                                              "ocfs2",      "orangefs",  "ossfs",     "panfs",
		                                              "pvfs2",      "rclone",    "s3fs",      "smb",
		                                              "smb3",       "smbfs",     "smbnetfs",  "sshfs"};
		return listed(network_types, type);
	}

	bool is_virtual_mount(const mount_entry& mount)
	{
		constexpr std::string_view virtual_types[] = {"binfmt_misc", "bpf",       "cgroup", "cgroup2",  "configfs",
		                                              "cpuset",      "debugfs",   "devpts", "devtmpfs", "efivarfs",
		                                              "fusectl",     "hugetlbfs", "mqueue", "nfsd",     "nsfs",
		                                              "proc",        "pstore",    "ramfs",  "rootfs",   "rpc_pipefs",
		                                              "securityfs",  "selinuxfs", "sysfs",  "tmpfs",    "tracefs"};
		return listed(virtual_types, mount.fs_type);
	}

	bool is_network_path(const mount_table& mounts, const std::string_view path)
	{
		const auto absolute = lexical_absolute(path);
		const auto* const mount = absolute.empty() ? nullptr : mounts.find(absolute);
		return mount != nullptr && is_network_mount(*mount);
	}
}

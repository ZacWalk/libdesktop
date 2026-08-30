// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The folders the event loop watches, through inotify, behind the folder_watcher seam posix/system.h declares.

#include "libdesktop/platform.h"
#include "../posix/system.h"
#include "../crash_internal.h"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>

struct platform::sys::folder_watcher::state
{
	struct watched
	{
		core::folder_path path;
		bool subfolders = false;
	};

	static constexpr auto mask = IN_ATTRIB | IN_CLOSE_WRITE | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
	                             IN_DELETE_SELF | IN_MOVE_SELF;
	// inotify watches one directory at a time, and every watch counts against the user's limit, so a tree
	// as large as a whole disk is only watched as far as this.
	static constexpr size_t max_watches = 4096;

	int _fd = -1;
	int _wake = -1;
	std::thread _thread;
	std::mutex _mutex;
	std::map<int, watched> _watches;
	std::vector<core::folder_path> _roots;
	std::set<std::string> _pending_text;
	std::vector<core::folder_path> _pending;
	std::function<void()> _notify;

	// Called with _mutex held.
	bool add(const core::folder_path& folder, const bool subfolders)
	{
		if (_watches.size() >= max_watches) return false;
		const auto watch = inotify_add_watch(_fd, std::string(folder.text()).c_str(), mask);
		if (watch < 0) return false;
		_watches[watch] = {folder, subfolders};
		return true;
	}

	// Called with _mutex held. Symbolic links are not followed, so a link back up the tree cannot loop.
	void add_tree(const core::folder_path& root)
	{
		std::vector<core::folder_path> folders{root};
		while (!folders.empty() && _watches.size() < max_watches)
		{
			const auto folder = folders.back();
			folders.pop_back();
			if (!add(folder, true)) continue;

			std::error_code error;
			std::filesystem::directory_iterator entry(std::string(folder.text()),
			                                          std::filesystem::directory_options::skip_permission_denied,
			                                          error);
			for (; !error && entry != std::filesystem::directory_iterator(); entry.increment(error))
			{
				std::error_code type_error;
				if (entry->is_directory(type_error) && !entry->is_symlink(type_error))
					folders.push_back(folder.combine(entry->path().filename().string()));
			}
		}
	}

	// Called with _mutex held.
	bool queue(const core::folder_path& folder)
	{
		if (!_pending_text.insert(std::string(folder.text())).second) return false;
		const auto first = _pending.empty();
		_pending.push_back(folder);
		return first;
	}

	void run()
	{
		platform::detail::use_crash_stack();
		std::array<char, 16384> buffer{};
		for (;;)
		{
			pollfd fds[2] = {{_fd, POLLIN, 0}, {_wake, POLLIN, 0}};
			if (poll(fds, 2, -1) < 0)
			{
				if (errno == EINTR) continue;
				return;
			}

			if (fds[1].revents) return;
			if (!(fds[0].revents & POLLIN)) continue;

			const auto count = read(_fd, buffer.data(), buffer.size());
			if (count <= 0) continue;

			bool first = false;
			{
				std::lock_guard lock(_mutex);
				for (ssize_t offset = 0; offset < count;)
				{
					const auto* const event = reinterpret_cast<const inotify_event*>(buffer.data() + offset);
					offset += static_cast<ssize_t>(sizeof(inotify_event) + event->len);

					// Events were lost, so where they happened is not known: each watched folder stands for them.
					if (event->mask & IN_Q_OVERFLOW)
					{
						for (const auto& root : _roots) first = queue(root) || first;
						continue;
					}

					const auto found = _watches.find(event->wd);
					if (found == _watches.end()) continue;

					// The folder went, or was moved away: its watch has ended, and its parent reports it.
					if (event->mask & IN_IGNORED)
					{
						_watches.erase(found);
						continue;
					}

					const auto changed = found->second;
					first = queue(changed.path) || first;

					// A folder made in, or moved into, a watched tree is watched with the rest of it.
					if (changed.subfolders && (event->mask & IN_ISDIR) && (event->mask & (IN_CREATE | IN_MOVED_TO)) &&
					    event->len > 0)
					{
						add_tree(changed.path.combine(event->name));
					}
				}
			}
			if (first && _notify) _notify();
		}
	}
};

platform::sys::folder_watcher::folder_watcher() : _state(std::make_unique<state>())
{
}

platform::sys::folder_watcher::~folder_watcher() = default;

void platform::sys::folder_watcher::start(std::function<void()> notify)
{
	auto& s = *_state;
	s._notify = std::move(notify);
	s._fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	s._wake = eventfd(0, EFD_CLOEXEC);
	if (s._fd >= 0 && s._wake >= 0) s._thread = std::thread([&s] { s.run(); });
}

void platform::sys::folder_watcher::stop()
{
	auto& s = *_state;
	if (s._thread.joinable())
	{
		const uint64_t one = 1;
		[[maybe_unused]] const auto written = write(s._wake, &one, sizeof(one));
		s._thread.join();
	}
	if (s._fd >= 0) close(s._fd);
	if (s._wake >= 0) close(s._wake);
	s._fd = s._wake = -1;
	std::lock_guard lock(s._mutex);
	s._watches.clear();
	s._roots.clear();
	s._pending.clear();
	s._pending_text.clear();
}

void platform::sys::folder_watcher::watch(const std::vector<watched_folder>& folders)
{
	auto& s = *_state;
	if (s._fd < 0) return;
	std::lock_guard lock(s._mutex);
	for (const auto& entry : s._watches) inotify_rm_watch(s._fd, entry.first);
	s._watches.clear();
	s._roots.clear();

	for (const auto& folder : folders)
	{
		s._roots.push_back(folder.path);
		if (folder.subfolders) s.add_tree(folder.path);
		else s.add(folder.path, false);
	}
}

std::vector<core::folder_path> platform::sys::folder_watcher::take()
{
	auto& s = *_state;
	std::lock_guard lock(s._mutex);
	s._pending_text.clear();
	auto result = std::move(s._pending);
	s._pending.clear();
	return result;
}

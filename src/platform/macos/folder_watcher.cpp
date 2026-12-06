// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: macOS folder watcher backed by CoreServices FSEvents on a dedicated serial dispatch queue.

#include "libdesktop/platform.h"
#include "../posix/system.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>

#include <algorithm>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

struct platform::sys::folder_watcher::state
{
	struct root_entry
	{
		std::string path;
		bool subfolders = false;
	};

	std::mutex mutex;
	std::function<void()> notify;
	std::vector<root_entry> roots;
	std::set<std::string> pending;
	dispatch_queue_t queue = nullptr;
	FSEventStreamRef stream = nullptr;
	bool running = false;

	static std::string normalize_folder(std::string path)
	{
		while (path.size() > 1 && path.back() == '/') path.pop_back();
		return path;
	}

	static std::string parent_of(const std::string_view path)
	{
		const auto slash = path.find_last_of('/');
		if (slash == std::string_view::npos) return {};
		if (slash == 0) return "/";
		return std::string(path.substr(0, slash));
	}

	bool matches_root(const std::string_view folder) const
	{
		for (const auto& root : roots)
		{
			if (folder == root.path) return true;
			if (!root.subfolders) continue;
			if (root.path == "/") return true;
			if (folder.size() > root.path.size() && folder.starts_with(root.path) && folder[root.path.size()] == '/')
				return true;
		}
		return false;
	}

	void release_stream()
	{
		if (!stream) return;
		FSEventStreamRef old = std::exchange(stream, nullptr);
		::FSEventStreamStop(old);
		::FSEventStreamInvalidate(old);
		::FSEventStreamRelease(old);
	}

	static void on_events(ConstFSEventStreamRef, void* const client_info, const size_t num_events,
	                      void* const event_paths, const FSEventStreamEventFlags* const event_flags,
	                      const FSEventStreamEventId*)
	{
		auto* const self = static_cast<state*>(client_info);
		if (!self || !event_paths || num_events == 0) return;

		auto* const paths = static_cast<CFArrayRef>(event_paths);
		std::function<void()> callback;

		{
			const std::lock_guard lock(self->mutex);
			if (!self->running) return;
			const bool was_empty = self->pending.empty();

			for (size_t i = 0; i < num_events; ++i)
			{
				const auto* const item = static_cast<CFStringRef>(
					::CFArrayGetValueAtIndex(paths, static_cast<CFIndex>(i)));
				if (!item) continue;

				char buffer[PATH_MAX] = {};
				if (!::CFStringGetCString(item, buffer, sizeof(buffer), kCFStringEncodingUTF8)) continue;

				std::string changed = normalize_folder(buffer);
				const bool is_dir = event_flags && (event_flags[i] & kFSEventStreamEventFlagItemIsDir) != 0;
				std::string folder = is_dir ? changed : parent_of(changed);
				if (folder.empty()) continue;

				if (self->matches_root(folder))
				{
					self->pending.insert(std::move(folder));
				}
				else if (is_dir)
				{
					auto parent = parent_of(changed);
					if (!parent.empty() && self->matches_root(parent)) self->pending.insert(std::move(parent));
				}
			}

			if (was_empty && !self->pending.empty()) callback = self->notify;
		}

		if (callback) callback();
	}

	void rebuild_stream()
	{
		release_stream();
		if (!running || roots.empty() || !queue) return;

		CFMutableArrayRef cf_paths = ::CFArrayCreateMutable(kCFAllocatorDefault, static_cast<CFIndex>(roots.size()),
		                                                    &kCFTypeArrayCallBacks);
		if (!cf_paths) return;

		for (const auto& root : roots)
		{
			CFStringRef str = ::CFStringCreateWithCString(kCFAllocatorDefault, root.path.c_str(),
			                                              kCFStringEncodingUTF8);
			if (str)
			{
				::CFArrayAppendValue(cf_paths, str);
				::CFRelease(str);
			}
		}

		if (::CFArrayGetCount(cf_paths) > 0)
		{
			FSEventStreamContext ctx{};
			ctx.info = this;
			const FSEventStreamCreateFlags flags = kFSEventStreamCreateFlagUseCFTypes |
			                                       kFSEventStreamCreateFlagNoDefer | kFSEventStreamCreateFlagFileEvents;
			stream = ::FSEventStreamCreate(kCFAllocatorDefault, &state::on_events, &ctx, cf_paths,
			                               kFSEventStreamEventIdSinceNow, 0.05, flags);
			if (stream)
			{
				::FSEventStreamSetDispatchQueue(stream, queue);
				::FSEventStreamStart(stream);
			}
		}

		::CFRelease(cf_paths);
	}
};

platform::sys::folder_watcher::folder_watcher() : _state(std::make_unique<state>())
{
}

platform::sys::folder_watcher::~folder_watcher()
{
	stop();
}

void platform::sys::folder_watcher::start(std::function<void()> notify)
{
	const std::lock_guard lock(_state->mutex);
	_state->notify = std::move(notify);
	if (!_state->queue) _state->queue = ::dispatch_queue_create("libdesktop.folder_watcher", DISPATCH_QUEUE_SERIAL);
	_state->running = true;
	_state->rebuild_stream();
}

void platform::sys::folder_watcher::stop()
{
	if (!_state) return;
	FSEventStreamRef old_stream = nullptr;
	dispatch_queue_t old_queue = nullptr;
	{
		const std::lock_guard lock(_state->mutex);
		_state->running = false;
		_state->notify = {};
		old_stream = std::exchange(_state->stream, nullptr);
		old_queue = std::exchange(_state->queue, nullptr);
		_state->pending.clear();
	}
	if (old_stream)
	{
		::FSEventStreamStop(old_stream);
		::FSEventStreamInvalidate(old_stream);
		::FSEventStreamRelease(old_stream);
	}
	if (old_queue) ::dispatch_release(old_queue);
}

void platform::sys::folder_watcher::watch(const std::vector<watched_folder>& folders)
{
	const std::lock_guard lock(_state->mutex);
	_state->roots.clear();
	_state->roots.reserve(folders.size());
	for (const auto& entry : folders)
	{
		if (!entry.path.is_qualified()) continue;
		_state->roots.push_back({state::normalize_folder(to_file_system_path(entry.path)), entry.subfolders});
	}
	_state->rebuild_stream();
}

std::vector<core::folder_path> platform::sys::folder_watcher::take()
{
	std::set<std::string> taken;
	{
		const std::lock_guard lock(_state->mutex);
		taken.swap(_state->pending);
	}

	std::vector<core::folder_path> result;
	result.reserve(taken.size());
	for (const auto& path : taken) result.emplace_back(path);
	return result;
}

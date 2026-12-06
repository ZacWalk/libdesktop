// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Instance locks over POSIX, the form dialog a layer above supplies, and honest unavailable shell services.
// The requests and signals a second launch sends the running instance are in instance.cpp, and the message boxes are
// SDL's (src/platform/sdl/message_boxes.cpp).

#include "libdesktop/platform.h"
#include "../agent.h"
#include "desktop_internal.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <mutex>
#include <sys/file.h>
#include <unistd.h>

namespace
{
	std::mutex modal_dialog_mutex;
	std::shared_ptr<const platform::modal_dialog_function> installed_modal_dialog;

	// A dialog in progress holds the one it began with, whatever is set after.
	std::shared_ptr<const platform::modal_dialog_function> current_modal_dialog()
	{
		const std::scoped_lock lock(modal_dialog_mutex);
		return installed_modal_dialog;
	}

	// Beside the instance sockets, in the folder only this user can use; without one, where it always was.
	std::string lock_path(const std::string_view name, const bool named)
	{
		const auto folder = platform::posix_detail::runtime_folder();
		return std::format("{}/libdesktop-{}-{:016x}.lock", folder.empty() ? "/tmp" : folder,
		                   named ? "named" : "instance", platform::posix_detail::name_hash(name));
	}

	struct posix_instance_lock final
	{
		int _fd = -1;

		explicit posix_instance_lock(const int fd) : _fd(fd) {}
		~posix_instance_lock()
		{
			if (_fd >= 0)
			{
				flock(_fd, LOCK_UN);
				close(_fd);
			}
		}
	};
}

struct platform::instance_lock::impl
{
	posix_instance_lock inner;
	explicit impl(const int fd) : inner(fd) {}
};

platform::instance_lock::instance_lock(std::unique_ptr<impl> state) noexcept : _impl(std::move(state))
{
}
platform::instance_lock::~instance_lock() = default;

namespace
{
	struct take_lock_result
	{
		int fd = -1;
		bool already_running = false;
		std::string error;
	};

	take_lock_result take_lock(const std::string_view name, const bool named)
	{
		const auto path = lock_path(name, named);
		const auto fd = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
		if (fd < 0) return {-1, false, std::format("Cannot open instance lock '{}': {}", path, std::strerror(errno))};
		if (flock(fd, LOCK_EX | LOCK_NB) != 0)
		{
			const auto error = errno;
			close(fd);
			if (error == EWOULDBLOCK || error == EAGAIN) return {-1, true, {}};
			return {-1, false, std::format("Cannot lock instance '{}': {}", path, std::strerror(error))};
		}
		return {fd, false, {}};
	}
}

platform::instance_lock_result platform::try_lock_instance(const std::string_view name)
{
	if (name.empty() || name.size() > 128 ||
	    !std::all_of(name.begin(), name.end(), [](const char c)
	{
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
		       c == '-';
	}))
		return {nullptr, false, "Instance lock name validation failed"};
	auto taken = take_lock(name, false);
	if (taken.fd < 0) return {nullptr, taken.already_running, std::move(taken.error)};
	return {instance_lock_ptr(new instance_lock(std::make_unique<instance_lock::impl>(taken.fd))), false, {}};
}

platform::instance_lock_result platform::try_lock_named_instance(const std::string_view name)
{
	if (name.empty() || name.size() > 256 || name.contains('\0'))
		return {nullptr, false, "Named instance lock validation failed"};
	auto taken = take_lock(name, true);
	if (taken.fd < 0) return {nullptr, taken.already_running, std::move(taken.error)};
	return {instance_lock_ptr(new instance_lock(std::make_unique<instance_lock::impl>(taken.fd))), false, {}};
}

std::optional<std::map<uint32_t, platform::modal_value>> platform::show_modal_dialog(
	platform::window* owner, platform::modal_definition definition)
{
	if (detail::agent_skips("a dialog")) return std::nullopt;
	const auto dialog = current_modal_dialog();
	if (!dialog || !*dialog) return std::nullopt;
	return (*dialog)(owner, std::move(definition));
}

void platform::set_modal_dialog(modal_dialog_function dialog)
{
	auto value = dialog ? std::make_shared<const modal_dialog_function>(std::move(dialog)) : nullptr;
	const std::scoped_lock lock(modal_dialog_mutex);
	installed_modal_dialog = std::move(value);
}

// The message boxes are the application's own - the layer above's, or SDL's - and the system puts up no prompt of its
// own over the application's window, so there is none to read or answer.
bool platform::system_prompt_shown(uintptr_t)
{
	return false;
}

std::vector<platform::system_prompt> platform::system_prompts()
{
	return {};
}

bool platform::answer_system_prompt(uintptr_t, std::string_view)
{
	return false;
}

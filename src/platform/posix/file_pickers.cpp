// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The file and folder pickers, which the system does not supply here: each is the picker a layer above
// installed with set_file_pickers, and answers false - not available - where there is none.

#include "libdesktop/platform.h"
#include "../agent.h"
#include "system.h"

#include <mutex>

namespace
{
	std::mutex pickers_mutex;
	std::shared_ptr<const platform::file_pickers> installed_pickers;

	// A prompt in progress holds the pickers it began with, whatever is installed after.
	std::shared_ptr<const platform::file_pickers> current_pickers()
	{
		const std::scoped_lock lock(pickers_mutex);
		return installed_pickers;
	}

}

void platform::set_file_pickers(file_pickers pickers)
{
	auto value = std::make_shared<const file_pickers>(std::move(pickers));
	const std::scoped_lock lock(pickers_mutex);
	installed_pickers = std::move(value);
}

bool platform::browse_for_folder(core::folder_path& path)
{
	return browse_for_folder(nullptr, path);
}

bool platform::browse_for_folder(window* owner, core::folder_path& path, const std::string_view title)
{
	if (detail::agent_skips("a folder picker")) return false;
	const auto pickers = current_pickers();
	if (pickers && pickers->browse_for_folder)
	{
		// What the picker was given stays as it was unless the user chose.
		auto chosen = path;
		if (!pickers->browse_for_folder(owner, chosen, title)) return false;
		path = chosen;
		return true;
	}
	if (const auto native = sys::native_browse_for_folder(owner, path, title)) return *native;
	return false;
}

bool platform::prompt_for_open_paths(std::vector<core::file_path>& paths,
                                     const std::vector<file_dialog_filter>& filters, const bool allow_multiple)
{
	return prompt_for_open_paths(nullptr, paths, filters, allow_multiple);
}

bool platform::prompt_for_open_paths(window* owner, std::vector<core::file_path>& paths,
                                     const std::vector<file_dialog_filter>& filters, const bool allow_multiple,
                                     const std::string_view title)
{
	if (detail::agent_skips("an open picker")) return false;
	const auto pickers = current_pickers();
	if (pickers && pickers->open_paths)
	{
		auto chosen = paths;
		if (!pickers->open_paths(owner, chosen, filters, allow_multiple, title) || chosen.empty()) return false;
		paths = std::move(chosen);
		return true;
	}
	if (const auto native = sys::native_open_paths(owner, paths, filters, allow_multiple, title)) return *native;
	return false;
}

bool platform::prompt_for_save_path(core::file_path& path, const std::vector<file_dialog_filter>& filters)
{
	return prompt_for_save_path(nullptr, path, filters);
}

bool platform::prompt_for_save_path(window* owner, core::file_path& path,
                                    const std::vector<file_dialog_filter>& filters, const std::string_view title)
{
	if (detail::agent_skips("a save picker")) return false;
	const auto pickers = current_pickers();
	if (pickers && pickers->save_path)
	{
		auto chosen = path;
		if (!pickers->save_path(owner, chosen, filters, title)) return false;
		path = chosen;
		return true;
	}
	if (const auto native = sys::native_save_path(owner, path, filters, title)) return *native;
	return false;
}

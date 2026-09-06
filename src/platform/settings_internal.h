// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the settings both backends share (settings.cpp) asks of each backend: the store the process starts
// from. Windows answers in win/settings.cpp, POSIX in posix/settings.cpp.

#pragma once

#include "libdesktop/platform.h"

#ifdef _WIN32
namespace platform
{
	setting_file_ptr create_registry_settings(std::string_view root_key);
}
#endif

namespace platform::detail
{
	// Concrete OS backends held inside setting_file's closed std::variant (zero virtuals, zero manual ops tables).
	class ini_backend final
	{
	public:
		explicit ini_backend(core::folder_path folder);
		~ini_backend();
		ini_backend(const ini_backend&) = delete;
		ini_backend& operator=(const ini_backend&) = delete;

		bool root_created() const;
		bool store_u32(std::string_view section, std::string_view name, uint32_t v);
		bool store_u64(std::string_view section, std::string_view name, uint64_t v);
		bool store_text(std::string_view section, std::string_view name, std::string_view v);
		bool store_bytes(std::string_view section, std::string_view name, std::span<const uint8_t> v);
		bool load_u32(std::string_view section, std::string_view name, uint32_t& v) const;
		bool load_u64(std::string_view section, std::string_view name, uint64_t& v) const;
		bool load_text(std::string_view section, std::string_view name, std::string& v) const;
		bool load_bytes(std::string_view section, std::string_view name, std::vector<uint8_t>& v) const;

	private:
		struct state;
		std::unique_ptr<state> _state;
	};

#ifdef _WIN32
	class registry_backend final
	{
	public:
		explicit registry_backend(std::string_view root_key);
		~registry_backend();
		registry_backend(const registry_backend&) = delete;
		registry_backend& operator=(const registry_backend&) = delete;

		bool root_created() const;
		bool store_u32(std::string_view section, std::string_view name, uint32_t v);
		bool store_u64(std::string_view section, std::string_view name, uint64_t v);
		bool store_text(std::string_view section, std::string_view name, std::string_view v);
		bool store_bytes(std::string_view section, std::string_view name, std::span<const uint8_t> v);
		bool load_u32(std::string_view section, std::string_view name, uint32_t& v) const;
		bool load_u64(std::string_view section, std::string_view name, uint64_t& v) const;
		bool load_text(std::string_view section, std::string_view name, std::string& v) const;
		bool load_bytes(std::string_view section, std::string_view name, std::vector<uint8_t>& v) const;

	private:
		struct state;
		std::unique_ptr<state> _state;
	};
#endif

	// The store settings() starts from where use_settings_folder named none: on Windows the registry key named for the
	// application where one exists, else the INI file in app data; on POSIX the INI file in app data.
	setting_file_ptr default_settings();

	// An agent session has begun: from here settings() is an overlay of the store it was, for the rest of the process.
	void keep_settings_to_session();

	// A whole number as an INI file holds one - its backend's digits, or a minus sign and digits a person typed - into
	// the bits setting_file keeps it as: false where the text is anything else or out of range.
	bool ini_number(std::string_view text, uint32_t& v);
	bool ini_number(std::string_view text, uint64_t& v);
}

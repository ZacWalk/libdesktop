// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The process's settings store and the values it keeps - flags, numbers, enumerations, text, lists and bytes -
// as the application holds them; a store kept in a folder of the application's choosing, or in memory over another;
// and the crash guards kept in it.

#pragma once

#include "libdesktop/core.h"

#include <array>
#include <charconv>
#include <concepts>
#include <limits>
#include <optional>
#include <span>
#include <type_traits>

namespace platform
{
	// The values a setting holds: a flag, a whole number of up to 64 bits, an enumeration, a floating-point number,
	// text, a list of texts, or bytes.
	template <class T>
	concept setting_value = std::same_as<T, bool> || (std::integral<T> && sizeof(T) <= 8) || std::is_enum_v<T> ||
	                        std::floating_point<T> || std::same_as<T, std::string> ||
	                        std::same_as<T, std::vector<std::string>> || std::same_as<T, std::vector<uint8_t>>;

	// The application's settings, by section and name. Each value is kept as one of four things - a 32-bit or a
	// 64-bit whole number, text, or bytes - as the registry and an INI file keep them: a flag as 0 or 1; a whole number
	// of 32 bits or fewer, and an enumeration, as a 32-bit one and a wider one as 64-bit, a signed one as its two's
	// complement; a floating-point number as the shortest text that reads back as it; and a list as its texts on one
	// line as a versioned JSON array. Older quoted lists remain readable. Backed by a closed variant of the OS backends
	// plus the in-memory overlay (zero virtuals, zero manual ops tables).
	class setting_file final
	{
	public:
		~setting_file();
		setting_file(const setting_file&) = delete;
		setting_file& operator=(const setting_file&) = delete;

		// The store was made by this run: there was nothing to read.
		bool root_created() const;

		// Reads a value into value, which is left as it was - its default - where the store holds none, or one that
		// does not read as T: false then.
		template <setting_value T> bool read(std::string_view section, std::string_view name, T& value) const;
		// The value, or none where the store holds none that reads as T.
		template <setting_value T> std::optional<T> get(std::string_view section, std::string_view name) const
		{
			T value{};
			if (!read(section, name, value)) return std::nullopt;
			return value;
		}
		// The value, or fallback.
		template <setting_value T> T get(std::string_view section, std::string_view name, T fallback) const
		{
			read(section, name, fallback);
			return fallback;
		}

		// Keeps a value: false where the store could not.
		template <setting_value T> bool write(std::string_view section, std::string_view name, const T& value);
		bool write(const std::string_view section, const std::string_view name, const std::string_view value)
		{
			return store_text(section, name, value);
		}
		bool write(const std::string_view section, const std::string_view name, const char* value)
		{
			return store_text(section, name, value ? std::string_view(value) : std::string_view());
		}
		bool write(const std::string_view section, const std::string_view name, const std::span<const uint8_t> value)
		{
			return store_bytes(section, name, value);
		}

	private:
		struct impl;
		explicit setting_file(std::unique_ptr<impl> state) noexcept;
		std::unique_ptr<impl> _impl;

		bool store_u32(std::string_view section, std::string_view name, uint32_t v);
		bool store_u64(std::string_view section, std::string_view name, uint64_t v);
		bool store_text(std::string_view section, std::string_view name, std::string_view v);
		bool store_bytes(std::string_view section, std::string_view name, std::span<const uint8_t> v);
		bool load_u32(std::string_view section, std::string_view name, uint32_t& v) const;
		bool load_u64(std::string_view section, std::string_view name, uint64_t& v) const;
		bool load_text(std::string_view section, std::string_view name, std::string& v) const;
		bool load_bytes(std::string_view section, std::string_view name, std::vector<uint8_t>& v) const;

		friend std::shared_ptr<setting_file> overlay_settings(std::shared_ptr<setting_file>);
		friend std::shared_ptr<setting_file> create_ini_file_settings(core::folder_path);
		friend std::shared_ptr<setting_file> create_registry_settings(std::string_view);
	};

	using setting_file_ptr = std::shared_ptr<setting_file>;

	namespace detail
	{
		template <std::floating_point T> std::optional<std::string> setting_text(const T v)
		{
			std::array<char, std::numeric_limits<T>::max_digits10 + 16> text{};
			const auto [end, error] = std::to_chars(text.data(), text.data() + text.size(), v);
			if (error != std::errc{}) return std::nullopt;
			return std::string(text.data(), end);
		}

		template <std::floating_point T> bool setting_number(const std::string_view text, T& v)
		{
			return core::parse_floating_point(text, v);
		}

		std::string setting_list(const std::vector<std::string>& v);
		bool setting_list(std::string_view text, std::vector<std::string>& v);
	}

	template <setting_value T>
	bool setting_file::read(const std::string_view section, const std::string_view name, T& value) const
	{
		if constexpr (std::same_as<T, bool>)
		{
			uint32_t v = 0;
			if (!load_u32(section, name, v)) return false;
			value = v != 0;
			return true;
		}
		else if constexpr (std::is_enum_v<T>)
		{
			std::underlying_type_t<T> v{};
			if (!read(section, name, v)) return false;
			value = static_cast<T>(v);
			return true;
		}
		else if constexpr (std::integral<T> && sizeof(T) <= 4)
		{
			uint32_t v = 0;
			if (!load_u32(section, name, v)) return false;
			if constexpr (std::signed_integral<T>)
			{
				const auto n = static_cast<int32_t>(v);
				if constexpr (sizeof(T) < sizeof(n))
					if (n < (std::numeric_limits<T>::min)() || n > (std::numeric_limits<T>::max)()) return false;
				value = static_cast<T>(n);
			}
			else
			{
				if constexpr (sizeof(T) < sizeof(v))
					if (v > (std::numeric_limits<T>::max)()) return false;
				value = static_cast<T>(v);
			}
			return true;
		}
		else if constexpr (std::integral<T>)
		{
			uint64_t v = 0;
			if (!load_u64(section, name, v)) return false;
			value = static_cast<T>(v);
			return true;
		}
		else if constexpr (std::floating_point<T>)
		{
			std::string text;
			T v{};
			if (!load_text(section, name, text) || !detail::setting_number(text, v)) return false;
			value = v;
			return true;
		}
		else if constexpr (std::same_as<T, std::string>)
		{
			return load_text(section, name, value);
		}
		else if constexpr (std::same_as<T, std::vector<std::string>>)
		{
			std::string text;
			return load_text(section, name, text) && detail::setting_list(text, value);
		}
		else
		{
			return load_bytes(section, name, value);
		}
	}

	template <setting_value T>
	bool setting_file::write(const std::string_view section, const std::string_view name, const T& value)
	{
		if constexpr (std::same_as<T, bool>)
		{
			return store_u32(section, name, value ? 1u : 0u);
		}
		else if constexpr (std::is_enum_v<T>)
		{
			return write(section, name, static_cast<std::underlying_type_t<T>>(value));
		}
		else if constexpr (std::integral<T>)
		{
			if constexpr (sizeof(T) <= 4)
			{
				if constexpr (std::signed_integral<T>)
					return store_u32(section, name, static_cast<uint32_t>(static_cast<int32_t>(value)));
				else return store_u32(section, name, static_cast<uint32_t>(value));
			}
			else
			{
				return store_u64(section, name, static_cast<uint64_t>(value));
			}
		}
		else if constexpr (std::floating_point<T>)
		{
			const auto text = detail::setting_text(value);
			if (!text)
			{
				core::log("settings", "A floating-point setting could not be formatted");
				return false;
			}
			return store_text(section, name, *text);
		}
		else if constexpr (std::same_as<T, std::string>)
		{
			return store_text(section, name, value);
		}
		else if constexpr (std::same_as<T, std::vector<std::string>>)
		{
			return store_text(section, name, detail::setting_list(value));
		}
		else
		{
			return store_bytes(section, name, value);
		}
	}

	// The process's one store, which everything that keeps settings shares - the application, its window's place,
	// the crash guards - and which any thread may use, its calls taken one at a time: on Windows the registry key named
	// for the application where one exists, so existing users keep their settings, else an INI file in app data; on
	// Linux the INI file; or the folder use_settings_folder named. While run serves an agent session it is
	// overlay_settings over that store, so nothing an agent does changes what the user's next start finds.
	setting_file_ptr settings();

	// Keeps the process's settings in a folder of the application's choosing - a profile the user named, a portable
	// install - as an INI file named for the application, the folder made where it is missing: what settings() answers
	// from then on, until an empty folder returns them to the default. Called before anything keeps a pointer to
	// settings().
	void use_settings_folder(core::folder_path folder);

	// A store kept in memory over another: what is written is kept and read back, and what it does not hold is read
	// from beneath, which it never writes - an agent session's, a dry run's. A null beneath makes an empty store, as a
	// test wants. Any thread may use it.
	setting_file_ptr overlay_settings(setting_file_ptr beneath);

	// The INI backend in a folder, for a test that exercises it; settings() and use_settings_folder are what an
	// application uses. The registry's is Windows' alone, in platform/win32.h.
	setting_file_ptr create_ini_file_settings(core::folder_path folder);

	// Crash watchdog: a persisted marker recording that a graphics subsystem was active.
	// Set at safe times (subsystem start), cleared on clean shutdown; if a flag is still
	// set at the next launch the previous run crashed while that subsystem was in use, so
	// the application falls back. gpu_render disables GPU UI rendering;
	// hw_video_decode disables only hardware video decoding, leaving GPU rendering on.
	enum class crash_guard
	{
		gpu_render,
		hw_video_decode,
	};

	void set_crash_guard(crash_guard g, bool active);
	bool read_crash_guard(crash_guard g);
	void fail_crash_guard(crash_guard g);
	bool crash_guard_failed(crash_guard g);
	void suppress_crash_guard(crash_guard g, bool suppress);
	bool crash_guard_suppressed(crash_guard g);
}

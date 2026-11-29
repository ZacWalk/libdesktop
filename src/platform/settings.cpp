// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The settings both backends share: the process's store - its backend, a folder of the application's, an
// agent session's overlay - with its calls taken one at a time; a store kept in memory over another; and the text the
// typed values that are kept as text are written as.

#include "libdesktop/platform.h"
#include "settings_internal.h"
#include "libdesktop/core/json_writer.h"

#include <array>
#include <charconv>
#include <map>
#include <mutex>
#include <variant>

namespace
{
	// The process's store is used from several threads - the UI thread, a decoder's crash guard, the renderer's
	// fallbacks - and a backend caches its handles lazily, so every call is taken one at a time.
	class synchronized_settings final : public platform::setting_file
	{
		platform::setting_file_ptr _inner;
		mutable std::mutex _mutex;

	public:
		explicit synchronized_settings(platform::setting_file_ptr inner) : _inner(std::move(inner)) {}

		bool root_created() const override
		{
			std::lock_guard lock(_mutex);
			return _inner->root_created();
		}

	protected:
		bool store_u32(const std::string_view section, const std::string_view name, const uint32_t v) override
		{
			std::lock_guard lock(_mutex);
			return _inner->write(section, name, v);
		}

		bool store_u64(const std::string_view section, const std::string_view name, const uint64_t v) override
		{
			std::lock_guard lock(_mutex);
			return _inner->write(section, name, v);
		}

		bool store_text(const std::string_view section, const std::string_view name, const std::string_view v) override
		{
			std::lock_guard lock(_mutex);
			return _inner->write(section, name, v);
		}

		bool store_bytes(const std::string_view section, const std::string_view name,
		                 const std::span<const uint8_t> v) override
		{
			std::lock_guard lock(_mutex);
			return _inner->write(section, name, v);
		}

		bool load_u32(const std::string_view section, const std::string_view name, uint32_t& v) const override
		{
			std::lock_guard lock(_mutex);
			return _inner->read(section, name, v);
		}

		bool load_u64(const std::string_view section, const std::string_view name, uint64_t& v) const override
		{
			std::lock_guard lock(_mutex);
			return _inner->read(section, name, v);
		}

		bool load_text(const std::string_view section, const std::string_view name, std::string& v) const override
		{
			std::lock_guard lock(_mutex);
			return _inner->read(section, name, v);
		}

		bool load_bytes(const std::string_view section, const std::string_view name,
		                std::vector<uint8_t>& v) const override
		{
			std::lock_guard lock(_mutex);
			return _inner->read(section, name, v);
		}
	};

	// What is written is kept in memory, by section and name, and read back; what the overlay does not hold is read
	// from beneath, which it never writes.
	class overlay final : public platform::setting_file
	{
		using stored = std::variant<uint32_t, uint64_t, std::string, std::vector<uint8_t>>;
		using key = std::pair<std::string, std::string>;

		platform::setting_file_ptr _beneath;
		mutable std::mutex _mutex;
		std::map<key, stored> _changed;

		// A name the overlay holds answers from it alone, as the one value it now has: what it holds as T, or a number
		// it holds as text, as an INI file reads one; nothing else. A name it does not hold is read from beneath.
		template <typename T> bool load(const std::string_view section, const std::string_view name, T& v) const
		{
			{
				std::lock_guard lock(_mutex);
				const auto found = _changed.find(key(section, name));

				if (found != _changed.end())
				{
					if (const auto* const held = std::get_if<T>(&found->second))
					{
						v = *held;
						return true;
					}

					if constexpr (std::same_as<T, uint32_t> || std::same_as<T, uint64_t>)
					{
						const auto* const text = std::get_if<std::string>(&found->second);
						return text && platform::detail::ini_number(*text, v);
					}
					else
					{
						return false;
					}
				}
			}

			return _beneath && _beneath->read(section, name, v);
		}

		bool change(const std::string_view section, const std::string_view name, stored value)
		{
			std::lock_guard lock(_mutex);
			_changed[key(section, name)] = std::move(value);
			return true;
		}

	public:
		explicit overlay(platform::setting_file_ptr beneath) : _beneath(std::move(beneath)) {}

		bool root_created() const override { return _beneath ? _beneath->root_created() : true; }

	protected:
		bool store_u32(const std::string_view section, const std::string_view name, const uint32_t v) override
		{
			return change(section, name, v);
		}

		bool store_u64(const std::string_view section, const std::string_view name, const uint64_t v) override
		{
			return change(section, name, v);
		}

		bool store_text(const std::string_view section, const std::string_view name, const std::string_view v) override
		{
			return change(section, name, std::string(v));
		}

		bool store_bytes(const std::string_view section, const std::string_view name,
		                 const std::span<const uint8_t> v) override
		{
			return change(section, name, std::vector<uint8_t>(v.begin(), v.end()));
		}

		bool load_u32(const std::string_view section, const std::string_view name, uint32_t& v) const override
		{
			return load(section, name, v);
		}

		bool load_u64(const std::string_view section, const std::string_view name, uint64_t& v) const override
		{
			return load(section, name, v);
		}

		bool load_text(const std::string_view section, const std::string_view name, std::string& v) const override
		{
			return load(section, name, v);
		}

		bool load_bytes(const std::string_view section, const std::string_view name,
		                std::vector<uint8_t>& v) const override
		{
			return load(section, name, v);
		}
	};

	struct process_settings
	{
		std::mutex mutex;
		platform::setting_file_ptr store;
		core::folder_path folder;
		bool session = false;
	};

	process_settings& process_store()
	{
		static process_settings settings;
		return settings;
	}
}

namespace
{
	constexpr std::string_view list_prefix = "@list/1:";
}

std::string platform::detail::setting_list(const std::vector<std::string>& v)
{
	core::json::writer json;
	json.array();
	for (const auto& item : v) json.text(item);
	json.end_array();
	return std::string(list_prefix) + json.str();
}

bool platform::detail::setting_list(std::string_view text, std::vector<std::string>& v)
{
	std::vector<std::string> result;
	if (text.starts_with(list_prefix))
	{
		text.remove_prefix(list_prefix.size());
		core::json::json_doc json;
		json.Parse(text.data(), text.size());
		if (!json.IsArray()) return false;
		for (const auto& item : json.GetArray())
		{
			if (!item.IsString()) return false;
			result.emplace_back(item.GetString(), item.GetStringLength());
		}
	}
	else
	{
		for (const auto part : core::split(text, true)) result.emplace_back(part);
	}
	v = std::move(result);
	return true;
}

namespace
{
	template <class Unsigned> bool parse_ini_number(const std::string_view text, Unsigned& v)
	{
		if (text.empty()) return false;
		const auto* const last = text.data() + text.size();

		if (text.front() == '-')
		{
			std::make_signed_t<Unsigned> n = 0;
			const auto [end, error] = std::from_chars(text.data(), last, n);
			if (error != std::errc{} || end != last) return false;
			v = static_cast<Unsigned>(n);
			return true;
		}

		Unsigned n = 0;
		const auto [end, error] = std::from_chars(text.data(), last, n);
		if (error != std::errc{} || end != last) return false;
		v = n;
		return true;
	}
}

bool platform::detail::ini_number(const std::string_view text, uint32_t& v)
{
	return parse_ini_number(text, v);
}

bool platform::detail::ini_number(const std::string_view text, uint64_t& v)
{
	return parse_ini_number(text, v);
}

platform::setting_file_ptr platform::settings()
{
	auto& p = process_store();
	std::lock_guard lock(p.mutex);

	if (!p.store)
	{
		auto backend = p.folder.is_empty() ? detail::default_settings() : create_ini_file_settings(p.folder);
		p.store = std::make_shared<synchronized_settings>(std::move(backend));
		if (p.session) p.store = overlay_settings(std::move(p.store));
	}

	return p.store;
}

void platform::use_settings_folder(const core::folder_path folder)
{
	auto& p = process_store();
	std::lock_guard lock(p.mutex);
	p.folder = folder;
	p.store.reset();
}

platform::setting_file_ptr platform::overlay_settings(setting_file_ptr beneath)
{
	return std::make_shared<overlay>(std::move(beneath));
}

void platform::detail::keep_settings_to_session()
{
	auto& p = process_store();
	std::lock_guard lock(p.mutex);
	p.session = true;
	p.store.reset();
}

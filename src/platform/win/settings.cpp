// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The Windows settings backends - the registry, and an INI file - and the choice between them that
// settings() (../settings.cpp) starts from. An INI file keeps bytes as base64, and escapes a value's line breaks.

#include "libdesktop/platform.h"
#include "libdesktop/platform/win32.h"
#include "os.h"
#include "../settings_internal.h"
#include "libdesktop/core/base64.h"

// An INI file named for the application, in a folder made where it is missing.
class setting_file_ini final
{
	os::ini_store_ptr _store;
	bool _root_created = false;
	bool _initialization_failed = false;

public:
	explicit setting_file_ini(const core::folder_path folder)
	{
		const auto ini_file_path = folder.combine_file(std::format("{}.ini", core::app_file_stem()));

		if (!platform::exists(folder))
		{
			const auto created = platform::create_folder(folder);
			if (created.failed())
			{
				_initialization_failed = true;
				core::log(__FUNCTION__, created.format_error());
				return;
			}
		}

		_store = os::open_ini_store(ini_file_path.pack(), true);
		_root_created = _store && _store->root_created();
		_initialization_failed = !_store;
	}

	bool root_created() const { return _root_created; }

	bool store_u32(const std::string_view section, const std::string_view name, const uint32_t v)
	{
		return store_text(section, name, core::to_string(v));
	}

	bool store_u64(const std::string_view section, const std::string_view name, const uint64_t v)
	{
		return store_text(section, name, core::to_string(v));
	}

	bool store_text(const std::string_view section, const std::string_view name, const std::string_view v)
	{
		if (_initialization_failed || !_store) return false;
		return _store->write(section, name, std::format("\"{}\"", os::escape_ini_value(v)));
	}

	bool store_bytes(const std::string_view section, const std::string_view name, const std::span<const uint8_t> v)
	{
		return store_text(section, name, base64_encode(v.data(), v.size()));
	}

	bool load_u32(const std::string_view section, const std::string_view name, uint32_t& v) const
	{
		std::string text;
		return load_text(section, name, text) && platform::detail::ini_number(text, v);
	}

	bool load_u64(const std::string_view section, const std::string_view name, uint64_t& v) const
	{
		std::string text;
		return load_text(section, name, text) && platform::detail::ini_number(text, v);
	}

	bool load_text(const std::string_view section, const std::string_view name, std::string& v) const
	{
		if (_initialization_failed || !_store) return false;
		const auto raw = _store->read(section, name);
		if (!raw) return false;
		v = os::unescape_ini_value(*raw);
		return true;
	}

	bool load_bytes(const std::string_view section, const std::string_view name, std::vector<uint8_t>& v) const
	{
		std::string encoded;
		if (!load_text(section, name, encoded)) return false;
		v = base64_decode(encoded);
		return true;
	}
};

struct platform::detail::ini_backend::state final
{
	setting_file_ini inner;
	explicit state(const core::folder_path folder) : inner(folder) {}
};

platform::detail::ini_backend::ini_backend(const core::folder_path folder) : _state(std::make_unique<state>(folder))
{
}
platform::detail::ini_backend::~ini_backend() = default;
bool platform::detail::ini_backend::root_created() const
{
	return _state->inner.root_created();
}
bool platform::detail::ini_backend::store_u32(const std::string_view section, const std::string_view name,
                                              const uint32_t v)
{
	return _state->inner.store_u32(section, name, v);
}
bool platform::detail::ini_backend::store_u64(const std::string_view section, const std::string_view name,
                                              const uint64_t v)
{
	return _state->inner.store_u64(section, name, v);
}
bool platform::detail::ini_backend::store_text(const std::string_view section, const std::string_view name,
                                               const std::string_view v)
{
	return _state->inner.store_text(section, name, v);
}
bool platform::detail::ini_backend::store_bytes(const std::string_view section, const std::string_view name,
                                                const std::span<const uint8_t> v)
{
	return _state->inner.store_bytes(section, name, v);
}
bool platform::detail::ini_backend::load_u32(const std::string_view section, const std::string_view name,
                                             uint32_t& v) const
{
	return _state->inner.load_u32(section, name, v);
}
bool platform::detail::ini_backend::load_u64(const std::string_view section, const std::string_view name,
                                             uint64_t& v) const
{
	return _state->inner.load_u64(section, name, v);
}
bool platform::detail::ini_backend::load_text(const std::string_view section, const std::string_view name,
                                              std::string& v) const
{
	return _state->inner.load_text(section, name, v);
}
bool platform::detail::ini_backend::load_bytes(const std::string_view section, const std::string_view name,
                                               std::vector<uint8_t>& v) const
{
	return _state->inner.load_bytes(section, name, v);
}

static std::string app_registry_key()
{
	return std::format("Software\\{}", core::app_name());
}

static bool registry_key_exists()
{
	HKEY hKey = nullptr;
	const auto result = RegOpenKeyExW(HKEY_CURRENT_USER, core::utf8_to_utf16(app_registry_key()).c_str(), 0, KEY_READ,
	                                  &hKey);
	if (result == ERROR_SUCCESS)
	{
		RegCloseKey(hKey);
		return true;
	}
	return false;
}

// The INI file in app data, or the registry where the application's key is already there, so existing users keep
// their settings.
platform::setting_file_ptr platform::detail::default_settings()
{
	const auto ini = []
	{
		return create_ini_file_settings(known_path(known_folder::app_data));
	};
#ifdef WINSTORE
	// A packaged build has registry access, but writes are virtualized into the package and
	// discarded on uninstall, so settings always live in the INI under app data.
	static std::atomic_bool logged_backend{false};
	if (!logged_backend.exchange(true)) core::log(__FUNCTION__, "settings backend: ini (store)");
	return ini();
#else
	const auto use_registry = registry_key_exists();
	static std::atomic_bool logged_backend{false};
	if (!logged_backend.exchange(true))
		core::log(__FUNCTION__, use_registry ? "settings backend: registry" : "settings backend: ini");

	return use_registry ? create_registry_settings() : ini();
#endif
}

class setting_file_impl final
{
	mutable core::hash_map<std::string, HKEY__*> _keys;
	HKEY _root_key = nullptr;
	bool _root_created = false;

public:
	explicit setting_file_impl(const std::string_view root_key)
	{
		_root_key = create_key(HKEY_CURRENT_USER, root_key, _root_created);
	}

	~setting_file_impl() { close(); }

	bool root_created() const { return _root_created; }

	HKEY Key(const std::string_view section_in) const
	{
		if (core::is_empty(section_in))
		{
			return _root_key;
		}

		const auto section = std::string(section_in);
		const auto found = _keys.find(section);

		if (found != _keys.end())
		{
			return found->second;
		}

		auto was_created = false;
		auto* const new_key = create_key(_root_key, section, was_created);

		if (new_key != nullptr)
		{
			_keys[section] = new_key;
			return new_key;
		}

		return nullptr;
	}

	void close()
	{
		for (const auto& k : _keys)
		{
			RegCloseKey(k.second);
		}

		_keys.clear();
		RegCloseKey(_root_key);
		_root_key = nullptr;
	}

	static HKEY create_key(const HKEY parent_key, const std::string_view name, bool& was_created)
	{
		core::assert_true(parent_key != nullptr);

		DWORD disposition = 0;
		HKEY result_key = nullptr;
		const auto result = RegCreateKeyEx(parent_key, core::utf8_to_utf16(name).c_str(), 0, REG_NONE,
		                                   REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, nullptr, &result_key, &disposition);
		was_created = disposition == REG_CREATED_NEW_KEY;
		return result == ERROR_SUCCESS ? result_key : nullptr;
	}

	bool load_u32(const std::string_view section, const std::string_view name, uint32_t& v) const
	{
		uint32_t value = 0;
		DWORD dwType = 0;
		DWORD s = sizeof(value);
		const int32_t result = RegQueryValueEx(Key(section), core::utf8_to_utf16(name).c_str(), nullptr, &dwType,
		                                       std::bit_cast<uint8_t*>(&value), &s);
		if (result != ERROR_SUCCESS || dwType != REG_DWORD || s != sizeof(value)) return false;
		v = value;
		return true;
	}

	bool load_u64(const std::string_view section, const std::string_view name, uint64_t& v) const
	{
		uint64_t value = 0;
		DWORD dwType = 0;
		DWORD s = sizeof(value);
		const int32_t result = RegQueryValueEx(Key(section), core::utf8_to_utf16(name).c_str(), nullptr, &dwType,
		                                       std::bit_cast<uint8_t*>(&value), &s);
		if (result != ERROR_SUCCESS || dwType != REG_QWORD || s != sizeof(value)) return false;
		v = value;
		return true;
	}

	bool load_text(const std::string_view section, const std::string_view name, std::string& v) const
	{
		DWORD alloc_len = 0;
		DWORD type = 0;
		const auto nameW = core::utf8_to_utf16(name);

		int32_t result = RegQueryValueEx(Key(section), nameW.c_str(), nullptr, &type, nullptr, &alloc_len);

		if (result != ERROR_SUCCESS || type != REG_SZ || alloc_len % sizeof(wchar_t) != 0) return false;

		std::vector<wchar_t> data(alloc_len / sizeof(wchar_t) + 1, L'\0');
		result = RegQueryValueEx(Key(section), nameW.c_str(), nullptr, &type, std::bit_cast<uint8_t*>(data.data()),
		                         &alloc_len);

		if (result == ERROR_SUCCESS && type == REG_SZ && alloc_len % sizeof(wchar_t) == 0)
		{
			auto char_len = alloc_len / sizeof(wchar_t);
			if (char_len > 0 && data[char_len - 1] == L'\0') --char_len;
			v = core::utf16_to_utf8({data.data(), char_len});
			return true;
		}

		return false;
	}

	bool load_bytes(const std::string_view section, const std::string_view name, std::vector<uint8_t>& v) const
	{
		const auto key = Key(section);
		const auto nameW = core::utf8_to_utf16(name);
		DWORD type = 0;
		DWORD size = 0;

		if (RegQueryValueEx(key, nameW.c_str(), nullptr, &type, nullptr, &size) != ERROR_SUCCESS || type != REG_BINARY)
			return false;

		std::vector<uint8_t> data(size);
		if (RegQueryValueEx(key, nameW.c_str(), nullptr, &type, data.data(), &size) != ERROR_SUCCESS ||
		    type != REG_BINARY)
			return false;

		data.resize(size);
		v = std::move(data);
		return true;
	}

	bool store_u32(const std::string_view section, const std::string_view name, const uint32_t v)
	{
		return ERROR_SUCCESS == RegSetValueEx(Key(section), core::utf8_to_utf16(name).c_str(), 0, REG_DWORD,
		                                      std::bit_cast<const uint8_t*>(&v), sizeof(uint32_t));
	}

	bool store_u64(const std::string_view section, const std::string_view name, const uint64_t v)
	{
		return ERROR_SUCCESS == RegSetValueEx(Key(section), core::utf8_to_utf16(name).c_str(), 0, REG_QWORD,
		                                      std::bit_cast<const uint8_t*>(&v), sizeof(uint64_t));
	}

	bool store_text(const std::string_view section, const std::string_view name, const std::string_view v)
	{
		const auto w = core::utf8_to_utf16(v);
		return ERROR_SUCCESS == RegSetValueEx(Key(section), core::utf8_to_utf16(name).c_str(), 0, REG_SZ,
		                                      std::bit_cast<const uint8_t*>(w.c_str()),
		                                      static_cast<uint32_t>((w.size() + 1) * sizeof(wchar_t)));
	}

	bool store_bytes(const std::string_view section, const std::string_view name, const std::span<const uint8_t> v)
	{
		if (v.size() > MAXDWORD) return false;
		return ERROR_SUCCESS == RegSetValueEx(Key(section), core::utf8_to_utf16(name).c_str(), 0, REG_BINARY, v.data(),
		                                      static_cast<DWORD>(v.size()));
	}
};

struct platform::detail::registry_backend::state final
{
	setting_file_impl inner;
	explicit state(const std::string_view root_key) : inner(root_key) {}
};

platform::detail::registry_backend::registry_backend(const std::string_view root_key) :
	_state(std::make_unique<state>(root_key))
{
}
platform::detail::registry_backend::~registry_backend() = default;
bool platform::detail::registry_backend::root_created() const
{
	return _state->inner.root_created();
}
bool platform::detail::registry_backend::store_u32(const std::string_view section, const std::string_view name,
                                                   const uint32_t v)
{
	return _state->inner.store_u32(section, name, v);
}
bool platform::detail::registry_backend::store_u64(const std::string_view section, const std::string_view name,
                                                   const uint64_t v)
{
	return _state->inner.store_u64(section, name, v);
}
bool platform::detail::registry_backend::store_text(const std::string_view section, const std::string_view name,
                                                    const std::string_view v)
{
	return _state->inner.store_text(section, name, v);
}
bool platform::detail::registry_backend::store_bytes(const std::string_view section, const std::string_view name,
                                                     const std::span<const uint8_t> v)
{
	return _state->inner.store_bytes(section, name, v);
}
bool platform::detail::registry_backend::load_u32(const std::string_view section, const std::string_view name,
                                                  uint32_t& v) const
{
	return _state->inner.load_u32(section, name, v);
}
bool platform::detail::registry_backend::load_u64(const std::string_view section, const std::string_view name,
                                                  uint64_t& v) const
{
	return _state->inner.load_u64(section, name, v);
}
bool platform::detail::registry_backend::load_text(const std::string_view section, const std::string_view name,
                                                   std::string& v) const
{
	return _state->inner.load_text(section, name, v);
}
bool platform::detail::registry_backend::load_bytes(const std::string_view section, const std::string_view name,
                                                    std::vector<uint8_t>& v) const
{
	return _state->inner.load_bytes(section, name, v);
}

platform::setting_file_ptr platform::create_registry_settings()
{
	return create_registry_settings(app_registry_key());
}

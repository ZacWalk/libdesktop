// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The POSIX settings backend. There is no registry to choose between, so the INI file that win/settings.cpp
// offers as an alternative is the only one here: what settings() (../settings.cpp) starts from, in app data.

#include "libdesktop/platform.h"
#include "libdesktop/platform/posix.h"
#include "../settings_internal.h"
#include "libdesktop/core/base64.h"

#include <fcntl.h>
#include <fstream>
#include <unistd.h>

namespace
{
	platform::posix_settings_test_failure settings_test_failure = platform::posix_settings_test_failure::none;
	int settings_save_count = 0;

	// An INI line cannot hold a line break, so each is stored as DLE and a letter, and DLE itself as
	// two: the escape win/settings.cpp uses, which says why it is not a backslash.
	constexpr char ini_escape = '\x10';

	std::string escape_ini_value(const std::string_view v)
	{
		std::string result;
		result.reserve(v.size());

		for (const auto c : v)
		{
			if (c == '\r' || c == '\n' || c == ini_escape)
			{
				result += ini_escape;
				result += c == '\r' ? 'r' : c == '\n' ? 'n' : ini_escape;
			}
			else
			{
				result += c;
			}
		}

		return result;
	}

	std::string unescape_ini_value(const std::string_view v)
	{
		std::string result;
		result.reserve(v.size());

		for (size_t i = 0; i < v.size(); ++i)
		{
			const auto next = i + 1 < v.size() ? v[i + 1] : '\0';

			if (v[i] == ini_escape && (next == 'r' || next == 'n' || next == ini_escape))
			{
				result += next == 'r' ? '\r' : next == 'n' ? '\n' : ini_escape;
				++i;
			}
			else
			{
				result += v[i];
			}
		}

		return result;
	}

	std::optional<std::pair<core::file_path, int>> open_settings_stage(const core::folder_path folder)
	{
		for (auto attempt = 0; attempt < 64; ++attempt)
		{
			uint32_t r = 0;
			core::generate_random_bytes(std::bit_cast<uint8_t*>(&r), sizeof(r));

			const auto stage = folder.combine_file(std::format(".{}-ini-{:08x}.tmp", core::app_file_stem(), r));
			const auto fd = ::open(stage.str().c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
			if (fd >= 0) return std::pair{stage, fd};
			if (errno != EEXIST) return {};
		}

		return {};
	}

	bool write_all(const int fd, const std::string_view text)
	{
		size_t written = 0;
		while (written < text.size())
		{
			const auto n = ::write(fd, text.data() + written, text.size() - written);
			if (n < 0)
			{
				if (errno == EINTR) continue;
				return false;
			}
			if (n == 0) return false;
			written += static_cast<size_t>(n);
		}
		return true;
	}

	// Values are held in memory and the whole file is rewritten on change: it is a few kilobytes,
	// and a full rewrite cannot leave a half-updated section behind.
	class ini_settings final
	{
	public:
		explicit ini_settings(core::folder_path folder) :
			_path(folder.combine_file(std::format("{}.ini", core::app_file_stem())))
		{
			// Answers whether this run is starting a NEW settings root, so it is decided before the
			// file is read and never revised by a later write.
			_root_created = !platform::exists(_path);
			load();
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
			// The process's one store is written from several threads - the crash guards from a decoder's - and
			// each call here changes the whole file, so they are taken one at a time, as the Windows store does.
			std::lock_guard lock(_mutex);
			const auto key = key_of(section, name);
			const auto value = std::string(v);
			if (const auto found = _values.find(key); found != _values.end() && found->second == value) return true;

			auto candidate = _values;
			candidate[key] = value;

			if (!save(candidate)) return false;

			_values = std::move(candidate);
			return true;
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
			std::lock_guard lock(_mutex);
			const auto found = _values.find(key_of(section, name));
			if (found == _values.end()) return false;
			v = found->second;
			return true;
		}

		bool load_bytes(const std::string_view section, const std::string_view name, std::vector<uint8_t>& v) const
		{
			std::string text;
			if (!load_text(section, name, text)) return false;
			v = base64_decode(text);
			return true;
		}
	private:
		static std::string key_of(const std::string_view section, const std::string_view name)
		{
			return std::format("{}/{}", section, name);
		}

		void load()
		{
			std::ifstream file(platform::to_stream_path(_path));
			if (!file.is_open()) return;

			std::string line;
			std::string section;

			while (std::getline(file, line))
			{
				while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
				if (line.empty() || line.front() == ';' || line.front() == '#') continue;

				if (line.front() == '[' && line.back() == ']')
				{
					section = line.substr(1, line.size() - 2);
					continue;
				}

				const auto equals = line.find('=');
				if (equals == std::string::npos) continue;

				_values[key_of(section, line.substr(0, equals))] = unescape_ini_value(line.substr(equals + 1));
			}
		}

		bool save(const std::map<std::string, std::string>& values)
		{
			++settings_save_count;
			const auto folder = _path.folder();
			if (!platform::exists(folder)) platform::create_folder(folder);

			// Grouped by section so the file stays readable and diffable by hand.
			std::map<std::string, std::vector<std::pair<std::string, std::string>>> sections;

			for (const auto& [key, value] : values)
			{
				const auto slash = key.find('/');
				if (slash == std::string::npos) continue;
				sections[key.substr(0, slash)].emplace_back(key.substr(slash + 1), value);
			}

			std::string text;
			for (const auto& [section, entries] : sections)
			{
				text += std::format("[{}]\n", section);
				for (const auto& [name, value] : entries) text += std::format("{}={}\n", name, escape_ini_value(value));
				text += '\n';
			}

			const auto stage_file = open_settings_stage(folder);
			if (!stage_file.has_value()) return false;
			const auto [stage, fd] = *stage_file;

			if (settings_test_failure == platform::posix_settings_test_failure::after_open)
			{
				::close(fd);
				platform::delete_file(stage);
				return false;
			}

			const auto wrote = write_all(fd, text);

			if (!wrote || settings_test_failure == platform::posix_settings_test_failure::after_write)
			{
				::close(fd);
				platform::delete_file(stage);
				return false;
			}

			if (::close(fd) != 0)
			{
				platform::delete_file(stage);
				return false;
			}

			if (settings_test_failure == platform::posix_settings_test_failure::before_replace)
			{
				platform::delete_file(stage);
				return false;
			}

			if (platform::test_posix_before_settings_replace) platform::test_posix_before_settings_replace();

			const auto replaced = platform::replace_file(_path, stage);
			if (replaced.failed()) platform::delete_file(stage);
			return replaced.success();
		}

		core::file_path _path;
		std::map<std::string, std::string> _values;
		mutable std::mutex _mutex;
		bool _root_created = false;
	};
}

struct platform::detail::ini_backend::state final
{
	ini_settings inner;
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

platform::setting_file_ptr platform::detail::default_settings()
{
	return create_ini_file_settings(known_path(known_folder::app_data));
}

void platform::test_posix_settings_failure(const posix_settings_test_failure failure)
{
	settings_test_failure = failure;
}

int platform::test_posix_settings_save_count()
{
	return settings_save_count;
}

void platform::test_posix_reset_settings_save_count()
{
	settings_save_count = 0;
}

std::function<void()> platform::test_posix_before_settings_replace;

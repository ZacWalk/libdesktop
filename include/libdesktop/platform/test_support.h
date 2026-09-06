// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The files a test run makes, kept in a folder of the run's own that the run removes, so that no test leaves
// anything in the temp folder every other program shares.

#pragma once

#include "libdesktop/core/util.h"
#include "libdesktop/platform/file.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace platform::test
{
	// The paths a test makes, handed out in a folder of the run's own, `<app>-test-<time>-<n>`, made in the temp
	// folder - or the base a runner names - when the first is asked for. delete_temps removes it with all it holds,
	// answering what it could not remove, as a runner does after its last test and the destructor does after that; a
	// path is the test's to fill, and a file it holds open when the run ends is one delete_temps reports. A run that is
	// killed removes nothing, so making a run's folder first removes those other runs left a day ago or more.
	//
	// Made over a folder that exists, it hands out paths in that folder and removes only them.
	class temp_files
	{
		mutable core::folder_path _folder;
		core::file_paths _paths;
		mutable int _folder_seq = 0;
		mutable bool _owns_folder = false;

		static core::folder_path& base_folder()
		{
			static core::folder_path base;
			return base;
		}

		// Whether a name is one resolve_folder gives a run's folder: the prefix, then its time and attempt in digits.
		// Nothing else in the folder is a run's, however its name begins.
		static bool is_run_folder(const std::u8string_view name, const std::u8string_view prefix)
		{
			const auto digits = [](const std::u8string_view text)
			{
				return !text.empty() &&
				       std::ranges::all_of(text, [](const char8_t c) { return c >= u8'0' && c <= u8'9'; });
			};
			if (prefix.empty() || !name.starts_with(prefix)) return false;
			const auto rest = name.substr(prefix.size());
			const auto dash = rest.find(u8'-');
			return dash != std::u8string_view::npos && digits(rest.substr(0, dash)) && digits(rest.substr(dash + 1));
		}

		// A folder as remove_all is given it. On Windows that is the \\?\ form, which every path remove_all makes from it
		// keeps, so a tree deeper than MAX_PATH - as a test of long paths makes - goes too.
		static std::filesystem::path removable(const core::folder_path folder)
		{
			auto path = platform::to_stream_path(folder);
#ifdef _WIN32
			auto text = path.wstring();
			if (!text.starts_with(L"\\\\?\\"))
			{
				text = std::filesystem::absolute(path).lexically_normal().make_preferred().wstring();
				while (text.size() > 3 && text.ends_with(L'\\')) text.pop_back();
				text = text.starts_with(L"\\\\") ? L"\\\\?\\UNC\\" + text.substr(2) : L"\\\\?\\" + text;
			}
			path = text;
#endif
			return path;
		}

		static void remove_abandoned(const core::folder_path base, const std::string_view prefix)
		{
			namespace fs = std::filesystem;
			std::u8string wanted;
			for (const auto c : prefix) wanted.push_back(static_cast<char8_t>(c));
			const auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24);

			std::error_code error;
			for (fs::directory_iterator it(removable(base), error), end; !error && it != end; it.increment(error))
			{
				std::error_code item_error;
				if (!is_run_folder(it->path().filename().u8string(), wanted) || it->is_symlink(item_error) ||
				    !it->is_directory(item_error))
					continue;
				const auto written = it->last_write_time(item_error);
				if (!item_error && written < cutoff) fs::remove_all(it->path(), item_error);
			}
		}

		core::folder_path resolve_folder() const
		{
			if (!_folder.is_empty()) return _folder;

			const auto base = base_folder().is_empty() ? platform::temp_folder() : base_folder();
			if (!platform::exists(base)) platform::create_folder(base);

			const auto prefix = std::format("{}-test-", core::app_file_stem());
			remove_abandoned(base, prefix);

			for (auto attempt = 0; attempt < 100; ++attempt)
			{
				const auto candidate = base.combine(std::format("{}{}-{}", prefix, core::now_us(), attempt));
				if (platform::exists(candidate)) continue;

				if (platform::create_folder(candidate).success())
				{
					_folder = candidate;
					_owns_folder = true;
					return _folder;
				}
			}

			throw std::runtime_error("Failed to create an exclusive test temp folder");
		}

	public:
		temp_files() = default;
		explicit temp_files(const core::folder_path existing) : _folder(existing) {}
		~temp_files() { (void)delete_temps(); }

		temp_files(const temp_files&) = delete;
		temp_files& operator=(const temp_files&) = delete;
		temp_files(temp_files&&) = delete;
		temp_files& operator=(temp_files&&) = delete;

		// Where each run's own folder is made from now on: a run asked to test on another volume names it before its
		// first test. Empty is the temp folder.
		static void use_base(const core::folder_path base) { base_folder() = base; }

		core::folder_path folder() const { return resolve_folder(); }

		core::file_path next_path(const std::string_view ext) { return next_path_in(resolve_folder(), ext); }

		// A path in a folder of the test's own, which is made if it is not there.
		core::file_path next_path_in(const core::folder_path folder, const std::string_view ext)
		{
			if (!platform::exists(folder)) platform::create_folder(folder);
			auto result = platform::temp_file(ext, folder);
			_paths.emplace_back(result);
			return result;
		}

		// A folder of the test's own, so what it lists is only what it made.
		core::folder_path next_folder(const std::string_view name)
		{
			const auto result = resolve_folder().combine(std::format("{}-{}", name, ++_folder_seq));
			if (!platform::exists(result)) platform::create_folder(result);
			return result;
		}

		std::vector<std::string> delete_temps()
		{
			std::vector<std::string> errors;
			core::file_paths remaining_paths;

			for (const auto& path : _paths)
			{
				if (!platform::exists(path)) continue;

				const auto result = platform::delete_file(path);
				if (result.failed() && platform::exists(path))
				{
					errors.emplace_back(result.format_error("delete temp file", path.str()));
					remaining_paths.emplace_back(path);
				}
			}

			_paths = std::move(remaining_paths);

			if (_owns_folder && !_folder.is_empty() && platform::exists(_folder))
			{
				std::error_code error;
				std::filesystem::remove_all(removable(_folder), error);
				if (error)
				{
					errors.emplace_back(std::format("delete temp folder\n{}\n{}", _folder.text(), error.message()));
				}

				if (!platform::exists(_folder))
				{
					_folder = {};
					_owns_folder = false;
					_folder_seq = 0;
					_paths.clear();
				}
			}

			return errors;
		}
	};
}

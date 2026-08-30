// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the clipboard tests of the SDL backend and of the formats each system's file managers read share: what
// SDL's clipboard offers and holds, what a paste would read of it, another program's clipboard as far as one process
// can be, and files to put on it.

#pragma once

#include "libdesktop/platform.h"
#include "platform/test_support.h"

#include <SDL3/SDL.h>

#include <map>

namespace clipboard_support
{
	inline std::string joined(const std::vector<std::string>& values)
	{
		std::string result;

		for (const auto& value : values)
		{
			if (!result.empty()) result += '|';
			result += value;
		}

		return result;
	}

	inline std::vector<std::string> offered_types()
	{
		size_t count = 0;
		auto* const types = SDL_GetClipboardMimeTypes(&count);
		std::vector<std::string> result;
		for (size_t i = 0; types && i < count; ++i) result.emplace_back(types[i]);
		SDL_free(types);
		return result;
	}

	// One format of the clipboard as SDL hands it over, or "<none>".
	inline std::string format_of(const std::string_view type)
	{
		const std::string name(type);
		size_t size = 0;
		auto* const data = SDL_GetClipboardData(name.c_str(), &size);
		if (!data) return "<none>";

		std::string result(static_cast<const char*>(data), size);
		SDL_free(data);
		return result;
	}

	inline std::string clipboard_text_now()
	{
		auto* const text = SDL_GetClipboardText();
		std::string result = text ? text : "<none>";
		SDL_free(text);
		return result;
	}

	inline std::string paths_of(const platform::clipboard_data& data)
	{
		std::vector<std::string> paths;
		for (const auto& path : data.drop_paths()) paths.push_back(path.str());
		return joined(paths);
	}

	inline bool is_cut(const platform::clipboard_data& data)
	{
		return data.files_description().preferred_drop_effect == platform::drop_effect::move;
	}

	// Another program's clipboard, as far as one process can be: formats given by name, which SDL is asked for as it is
	// asked of any owner.
	class foreign_owner
	{
	public:
		explicit foreign_owner(std::map<std::string, std::string> formats) : _formats(std::move(formats))
		{
			std::vector<const char*> types;
			types.reserve(_formats.size());
			for (const auto& format : _formats) types.push_back(format.first.c_str());
			_set = SDL_SetClipboardData(&give, nullptr, this, types.data(), types.size());
		}

		~foreign_owner() { SDL_ClearClipboardData(); }

		foreign_owner(const foreign_owner&) = delete;
		foreign_owner& operator=(const foreign_owner&) = delete;

		bool set() const { return _set; }

	private:
		static const void* SDLCALL give(void* const userdata, const char* const type, size_t* const size)
		{
			const auto& formats = static_cast<foreign_owner*>(userdata)->_formats;
			const auto found = type ? formats.find(type) : formats.end();
			*size = found == formats.end() ? 0 : found->second.size();
			return found == formats.end() ? nullptr : found->second.data();
		}

		std::map<std::string, std::string> _formats;
		bool _set = false;
	};

	struct placed_file
	{
		core::folder_path folder;
		core::file_path file;
	};

	inline placed_file make_file(const std::string_view folder_name, const std::string_view name,
	                             const std::string_view text)
	{
		const auto folder = temps.next_folder(folder_name);
		const auto file = folder.combine_file(name);
		write_test_file(file, text);
		return {folder, file};
	}
}

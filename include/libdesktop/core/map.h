// This file is part of libdesktop, a C++23 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Hash map and set templates. Provides custom hash containers
// optimized for file paths, strings, and other common key types.

#pragma once

#include "libdesktop/core/dialect.h"

#include <functional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "libdesktop/core/path.h"

namespace core
{
	template <typename K, typename V, typename H = std::hash<K>, typename E = std::equal_to<K>>
	using hash_map = std::unordered_map<K, V, H, E>;

	// 'dense_*' historically used a flat/parallel hash map. The interning pool (the one place
	// that genuinely needed a dense, cache-friendly table for a very large number of strings)
	// now has its own purpose-built append-only table, so the general containers use the
	// standard library. The distinct alias is kept so intent is documented and a specialised
	// implementation can be reintroduced in one place if a specific case ever needs it.
	template <typename K, typename V, typename H = std::hash<K>, typename E = std::equal_to<K>>
	using dense_hash_map = std::unordered_map<K, V, H, E>;

	template <typename V, typename H = std::hash<V>, typename E = std::equal_to<V>>
	using hash_set = std::unordered_set<V, H, E>;

	struct ihash
	{
		using is_transparent = void;

		// The two path overloads hash under path identity (util_path.h), which folds case only where
		// the filesystem does. The text overloads below always fold, because they answer questions
		// about type and vocabulary rather than about which file this is.
		static size_t operator()(const file_path path)
		{
			const auto folder = path_text_hash(path.folder().text());
			const auto name = path_text_hash(path.name());
			return folder ^ (name + 0x9e3779b9u + (folder << 6) + (folder >> 2));
		}

		static size_t operator()(const folder_path path) { return path_text_hash(path.text()); }

		static size_t operator()(const core::cached s) { return s.ihash(); }

		static size_t operator()(const std::string_view s) { return core::fnv1a_i(s); }
	};

	struct ieq
	{
		using is_transparent = void;

		static bool operator()(const file_path l, const file_path r) { return l.icmp(r) == 0; }

		static bool operator()(const folder_path l, const folder_path r) { return l.compare(r) == 0; }

		static bool operator()(const std::string_view l, const std::string_view r)
		{
			const auto ll = l.size();
			const auto rl = r.size();
			if (ll != rl) return false;
			if (ll == 0) return true;
			return core::icmp(l, r) == 0;
		}
	};

	struct hash
	{
		using is_transparent = void;

		static uint32_t operator()(const std::string_view r) { return core::crc32c(r.data(), r.size()); }
	};

	struct eq
	{
		using is_transparent = void;

		static bool operator()(const std::string_view l, const std::string_view r) { return l.compare(r) == 0; }
	};

	using unique_folders = hash_set<folder_path, ihash, ieq>;
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Process-wide font descriptors, portable font metrics, and font families resolved from lists of them.

#include "libdesktop/render.h"

#include "font_families.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{
	struct font_desc_hash
	{
		size_t operator()(const render::font_desc& desc) const noexcept
		{
			size_t result = std::hash<std::string>{}(desc.family);
			const auto mix = [&result](const size_t value)
			{
				result ^= value + static_cast<size_t>(0x9e3779b9) + (result << 6) + (result >> 2);
			};
			mix(std::hash<int>{}(desc.size));
			mix(std::hash<int>{}(desc.weight));
			mix(std::hash<bool>{}(desc.italic));
			mix(std::hash<bool>{}(desc.underline));
			mix(std::hash<bool>{}(desc.strikeout));
			mix(std::hash<bool>{}(desc.cell_size));
			return result;
		}
	};

	std::mutex font_mutex;
	std::unordered_map<render::font_desc, render::font_face, font_desc_hash> font_faces;
	std::vector<render::font_desc> font_descriptions;

	// The names CSS and fontconfig both give the generic families.
	constexpr std::string_view generic_families[] = {"serif",   "sans-serif", "monospace", "cursive",
	                                                 "fantasy", "system-ui",  "emoji",     "math"};

	// The text engine's answers, by the lower-case name asked about, and the lists resolved so far.
	std::mutex family_mutex;
	std::unordered_map<std::string, std::string> installed_families;
	std::unordered_map<std::string, std::string> generic_faces;
	std::unordered_map<std::string, std::string> resolved_lists;
	// A program that makes up lists as it runs would otherwise keep every one.
	constexpr size_t max_resolved_lists = 4096;

	std::string ascii_lower(const std::string_view text)
	{
		std::string result(text);
		for (auto& c : result)
			if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
		return result;
	}

	bool is_generic(const std::string_view lower_name)
	{
		return std::ranges::find(generic_families, lower_name) != std::end(generic_families);
	}

	// The engine is asked outside the lock, so a slow first answer holds up no other family.
	std::string ask_engine(std::unordered_map<std::string, std::string>& answers, const std::string& key,
	                       std::string (*ask)(std::string_view), const std::string_view name)
	{
		{
			std::scoped_lock lock(family_mutex);
			if (const auto found = answers.find(key); found != answers.end()) return found->second;
		}

		auto answer = ask(name);
		std::scoped_lock lock(family_mutex);
		return answers.try_emplace(key, std::move(answer)).first->second;
	}

	std::string installed_family(const std::string_view name)
	{
		return ask_engine(installed_families, ascii_lower(name), render::detail::installed_font_family, name);
	}

	std::string generic_face(const std::string& lower_name)
	{
		return ask_engine(generic_faces, lower_name, render::detail::generic_font_family, lower_name);
	}

	std::string_view trim(std::string_view text)
	{
		const auto is_space = [](const char c)
		{
			return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
		};
		while (!text.empty() && is_space(text.front())) text.remove_prefix(1);
		while (!text.empty() && is_space(text.back())) text.remove_suffix(1);
		return text;
	}
}

render::font_face render::make_font(const render::font_desc& desc)
{
	std::scoped_lock lock(font_mutex);
	if (const auto found = font_faces.find(desc); found != font_faces.end()) return found->second;

	const auto index = font_descriptions.size();
	const auto id = static_cast<int>(render::detail::custom_font_base + index);
	const auto face = static_cast<render::font_face>(id);
	font_descriptions.push_back(desc);
	font_faces.emplace(font_descriptions.back(), face);
	return face;
}

render::font_face render::make_font(const std::string_view families, render::font_desc desc)
{
	desc.family = resolve_font_family(families);
	return make_font(desc);
}

bool render::font_family_installed(const std::string_view family)
{
	if (family.empty()) return false;
	if (const auto lower = ascii_lower(family); is_generic(lower)) return !generic_face(lower).empty();
	return !installed_family(family).empty();
}

std::string render::resolve_font_family(const std::string_view families)
{
	const std::string key(families);
	{
		std::scoped_lock lock(family_mutex);
		if (const auto found = resolved_lists.find(key); found != resolved_lists.end()) return found->second;
	}

	std::string result;
	size_t start = 0;
	while (result.empty() && start <= families.size())
	{
		// A comma inside quotes is part of the name.
		auto end = start;
		char quote = 0;
		for (; end < families.size(); ++end)
		{
			const auto c = families[end];
			if (quote != 0)
			{
				if (c == quote) quote = 0;
			}
			else if (c == '"' || c == '\'')
			{
				quote = c;
			}
			else if (c == ',')
			{
				break;
			}
		}

		auto name = trim(families.substr(start, end - start));
		const auto quoted = name.size() >= 2 && (name.front() == '"' || name.front() == '\'') &&
		                    name.back() == name.front();
		if (quoted) name = name.substr(1, name.size() - 2);

		if (!name.empty())
		{
			const auto lower = ascii_lower(name);
			result = !quoted && is_generic(lower) ? generic_face(lower) : installed_family(name);
		}

		start = end + 1;
	}

	if (result.empty()) result = generic_face("sans-serif");

	std::scoped_lock lock(family_mutex);
	if (resolved_lists.size() >= max_resolved_lists) resolved_lists.clear();
	resolved_lists.try_emplace(key, result);
	return result;
}

bool render::detail::custom_font_description(const render::font_face face, render::font_desc& desc)
{
	const auto id = static_cast<int>(face);
	if (id < custom_font_base) return false;

	std::scoped_lock lock(font_mutex);
	const auto index = static_cast<size_t>(id - custom_font_base);
	if (index >= font_descriptions.size()) return false;
	desc = font_descriptions[index];
	return true;
}

render::font_metrics render::metrics(render::measure_context& mc, const render::font_face face)
{
	render::font_metrics result;
	result.height = std::max(0, mc.text_line_height(face));
	if (result.height == 0) return result;

	// The portable context exposes line height, baseline and advances, not a platform metrics object.
	// These measurements preserve the GDI contract's useful values on every text backend.
	const auto limit = std::numeric_limits<int>::max() / 4;
	const auto cell = mc.measure_text("0", face, render::text_style::single_line, limit, result.height);
	result.avg_char_width = std::max(0, cell.cx);
	// The portable context exposes no glyph ink box; keep the GDI-compatible cell-height value.
	result.x_height = result.height;
	result.ascent = std::clamp(mc.text_baseline(face), 0, result.height);
	result.descent = result.height - result.ascent;
	return result;
}

// This file is part of libdesktop, a C++23 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Text highlight spans, UTF-8 to UTF-16 offset translation, and glyph-cluster colour helpers.

#pragma once

#include "libdesktop/core.h"

#include <algorithm>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace render
{
	struct text_cluster_metric
	{
		uint32_t utf16_length = 0;
		float width = 0.0f;
	};

	inline std::vector<int> logical_text_offset_xs(const std::span<const uint32_t> utf16_positions,
	                                               const std::span<const text_cluster_metric> clusters)
	{
		std::vector<std::pair<uint32_t, float>> advances;
		advances.reserve(clusters.size() + 1);
		advances.emplace_back(0u, 0.0f);

		auto utf16_pos = 0u;
		auto advance = 0.0f;

		for (const auto& cluster : clusters)
		{
			utf16_pos += cluster.utf16_length;
			advance += cluster.width;
			advances.emplace_back(utf16_pos, advance);
		}

		std::vector<int> result;
		result.reserve(utf16_positions.size());

		for (const auto position : utf16_positions)
		{
			const auto found = std::ranges::lower_bound(advances, position, {},
			                                            [](const auto& entry) { return entry.first; });
			const auto x = found == advances.end() ? advances.back().second : found->second;
			result.emplace_back(core::round(x));
		}

		return result;
	}

	struct text_highlight_t
	{
		// For draw_context::draw_text(std::string_view, highlights, ...) these are UTF-8 byte
		// offsets in the supplied text. Backends translate them to UTF-16 before handing text to
		// DirectWrite or CoreText.
		uint32_t offset = 0;
		uint32_t length = 0;
		core::color clr = {};
	};

	struct utf16_text_highlights
	{
		// True 16-bit UTF-16 code units on every platform (DirectWrite WCHAR on Windows, CoreText UniChar on macOS).
		std::u16string text;
		std::vector<text_highlight_t> highlights;
	};

	inline uint32_t utf16_code_units(const uint32_t cp)
	{
		return cp > 0xffff ? 2u : 1u;
	}

	inline void append_utf16(std::u16string& text, const uint32_t cp)
	{
		if (cp > 0xffff)
		{
			text += static_cast<char16_t>((cp >> 10) + core::LEAD_OFFSET);
			text += static_cast<char16_t>((cp & 0x3ff) + core::TRAIL_SURROGATE_MIN);
		}
		else
		{
			text += static_cast<char16_t>(cp);
		}
	}

	inline uint32_t utf16_position_for_utf8_offset(const std::vector<std::pair<uint32_t, uint32_t>>& positions,
	                                               const uint32_t utf8_offset)
	{
		const auto found = std::ranges::lower_bound(positions, utf8_offset, {},
		                                            [](const auto& entry) { return entry.first; });
		return found == positions.end() ? positions.back().second : found->second;
	}

	inline utf16_text_highlights utf8_to_utf16(const std::string_view text,
	                                           const std::span<const text_highlight_t> highlights)
	{
		utf16_text_highlights result;
		result.text.reserve(text.size());

		std::vector<std::pair<uint32_t, uint32_t>> positions;
		positions.reserve(text.size() + 1);
		positions.emplace_back(0u, 0u);

		auto i = text.begin();
		auto utf16_pos = 0u;

		while (i < text.end())
		{
			const auto before = i;
			const auto cp = core::pop_utf8_char(i, text.end());
			if (i == before) break;
			append_utf16(result.text, cp);
			utf16_pos += utf16_code_units(cp);
			positions.emplace_back(static_cast<uint32_t>(i - text.begin()), utf16_pos);
		}

		result.highlights.reserve(highlights.size());
		for (const auto& highlight : highlights)
		{
			const auto begin = utf16_position_for_utf8_offset(positions, highlight.offset);
			const auto end_offset = static_cast<uint32_t>(
				std::min<uint64_t>(static_cast<uint64_t>(highlight.offset) + highlight.length, text.size()));
			const auto end = utf16_position_for_utf8_offset(positions, end_offset);
			if (end > begin) result.highlights.push_back({begin, end - begin, highlight.clr});
		}

		return result;
	}

	inline utf16_text_highlights utf8_to_utf16(const std::string_view text,
	                                           const std::initializer_list<text_highlight_t> highlights)
	{
		return utf8_to_utf16(text, std::span<const text_highlight_t>(highlights.begin(), highlights.size()));
	}

	struct text_cluster_span
	{
		uint32_t offset = 0;
		uint32_t length = 1;
	};

	inline std::vector<text_cluster_span> text_cluster_spans_for_glyph_run(const uint32_t glyph_count,
	                                                                       const uint16_t* const cluster_map,
	                                                                       const uint32_t text_length,
	                                                                       const uint32_t text_position)
	{
		std::vector<text_cluster_span> result;
		result.reserve(glyph_count);

		for (auto glyph = 0u; glyph < glyph_count; ++glyph)
		{
			result.push_back({text_position + glyph, 1});
		}

		if (!cluster_map || text_length == 0) return result;

		std::vector<bool> initialized(glyph_count);
		for (auto text_index = 0u; text_index < text_length; ++text_index)
		{
			const auto glyph = static_cast<uint32_t>(cluster_map[text_index]);
			if (glyph >= glyph_count) continue;

			auto& span = result[glyph];
			const auto position = text_position + text_index;
			if (!initialized[glyph])
			{
				span = {position, 1};
				initialized[glyph] = true;
			}
			else
			{
				span.length = std::max(span.length, position - span.offset + 1);
			}
		}

		return result;
	}

	inline text_cluster_span text_cluster_span_for_glyph(const uint32_t glyph_index, const uint32_t glyph_count,
	                                                     const uint16_t* const cluster_map, const uint32_t text_length,
	                                                     const uint32_t text_position)
	{
		const auto spans = text_cluster_spans_for_glyph_run(glyph_count, cluster_map, text_length, text_position);
		return glyph_index < spans.size() ? spans[glyph_index] : text_cluster_span{text_position + glyph_index, 1};
	}

	inline core::color text_cluster_color(const core::color base, const text_cluster_span cluster,
	                                      const std::span<const text_highlight_t> highlights)
	{
		for (const auto& highlight : highlights)
		{
			const auto begin = highlight.offset;
			const auto end = begin + highlight.length;
			if (cluster.offset >= begin && cluster.offset < end) return highlight.clr;
			if (cluster.offset < end) break;
		}

		return base;
	}

	inline core::color text_cluster_color(const core::color base, const text_cluster_span cluster,
	                                      const std::initializer_list<text_highlight_t> highlights)
	{
		return text_cluster_color(base, cluster,
		                          std::span<const text_highlight_t>(highlights.begin(), highlights.size()));
	}

	inline void clear_text_highlights(std::vector<text_highlight_t>& highlights)
	{
		highlights.clear();
	}

	inline float glyph_top_from_baseline(const float baseline_y, const int base_line_height,
	                                     const float ascender_offset)
	{
		return baseline_y - static_cast<float>(base_line_height) - ascender_offset;
	}
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Implements the wrapped text lines the drawn edit and the selectable text share.

#include "libdesktop/ui.h"
#include "text_lines.h"

#include <algorithm>
#include <string>

namespace ui::detail
{
	shaped_paragraph shape_paragraph(render::measure_context& mc, const render::text_layout_ptr& layout,
	                                 const render::font_face font, const text_edit_model& model, const size_t start,
	                                 const size_t end, const std::string_view mask)
	{
		const auto& text = model.text();
		shaped_paragraph result;
		std::vector<size_t> shaped_offsets;
		std::string shaped;

		for (auto i = start; i < end; i = model.next_boundary(i))
		{
			result.offsets.push_back(i);
			shaped_offsets.push_back(shaped.size());

			if (!mask.empty()) shaped += mask;
			else shaped.append(text, i, model.next_boundary(i) - i);
		}

		result.offsets.push_back(end);
		shaped_offsets.push_back(shaped.size());

		if (layout)
		{
			layout->update(shaped, render::text_style::single_line);
			result.xs = layout->offset_xs(shaped_offsets, 100000);
		}

		if (result.xs.size() != shaped_offsets.size())
		{
			result.xs.clear();
			for (const auto o : shaped_offsets)
			{
				result.xs.push_back(o == 0 ? 0
				                           : mc.measure_text(std::string_view(shaped).substr(0, o), font,
				                                             render::text_style::single_line, 100000)
				                                 .cx);
			}
		}

		return result;
	}

	void wrap_paragraph(std::vector<text_line>& lines, const std::string_view text, const shaped_paragraph& paragraph,
	                    const int width)
	{
		const auto& offsets = paragraph.offsets;
		const auto& xs = paragraph.xs;

		const auto add_line = [&](const size_t first, const size_t last, const bool paragraph_end)
		{
			text_line line;
			line.start = offsets[first];
			line.end = offsets[last];
			line.paragraph_end = paragraph_end;
			line.offsets.assign(offsets.begin() + static_cast<ptrdiff_t>(first),
			                    offsets.begin() + static_cast<ptrdiff_t>(last) + 1);
			line.xs.reserve(line.offsets.size());
			for (auto i = first; i <= last; ++i) line.xs.push_back(xs[i] - xs[first]);
			lines.emplace_back(std::move(line));
		};

		if (width <= 0)
		{
			add_line(0, offsets.size() - 1, true);
			return;
		}

		size_t first = 0;

		while (true)
		{
			auto last = first;
			while (last + 1 < offsets.size() && xs[last + 1] - xs[first] <= width) ++last;

			if (last + 1 >= offsets.size())
			{
				add_line(first, offsets.size() - 1, true);
				break;
			}

			size_t wrap = 0;
			for (auto k = std::min(last + 1, offsets.size() - 1); k > first; --k)
			{
				if (offsets[k] > 0 && text[offsets[k] - 1] == ' ')
				{
					wrap = k;
					break;
				}
			}
			if (wrap == 0) wrap = std::max(last, first + 1);

			add_line(first, wrap, false);
			first = wrap;
		}
	}

	size_t line_of(const std::span<const text_line> lines, const size_t pos)
	{
		for (size_t i = 0; i < lines.size(); ++i)
		{
			const auto& l = lines[i];
			if (pos >= l.start && (pos < l.end || (pos == l.end && l.paragraph_end))) return i;
		}

		return lines.empty() ? 0 : lines.size() - 1;
	}

	int x_of(const text_line& line, const size_t pos)
	{
		if (line.xs.empty()) return 0;
		const auto found = std::ranges::lower_bound(line.offsets, pos);
		const auto i = found == line.offsets.end() ? line.offsets.size() - 1
		                                           : static_cast<size_t>(found - line.offsets.begin());
		return line.xs[i];
	}

	size_t offset_at(const text_line& line, const int x)
	{
		if (line.xs.empty()) return line.start;

		const auto found = std::ranges::lower_bound(line.xs, x);
		size_t result;

		if (found == line.xs.begin())
		{
			result = line.offsets.front();
		}
		else if (found == line.xs.end())
		{
			result = line.offsets.back();
		}
		else
		{
			const auto high = static_cast<size_t>(found - line.xs.begin());
			const auto low = high - 1;
			result = x - line.xs[low] <= line.xs[high] - x ? line.offsets[low] : line.offsets[high];
		}

		if (!line.paragraph_end && result == line.end && line.offsets.size() >= 2)
			result = line.offsets[line.offsets.size() - 2];
		return result;
	}
}

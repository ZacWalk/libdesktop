// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Text laid out on wrapped lines a code point at a time - each line's bytes, the boundaries in it and the x
// of each - which the drawn edit and the selectable text both measure, hit test and draw by.

#pragma once

#include "libdesktop/render/context.h"
#include "libdesktop/ui/edit_model.h"

#include <span>
#include <string_view>
#include <vector>

namespace ui::detail
{
	// One line as it is drawn: the bytes [start, end) of the text, every code point boundary in them as an offset into
	// the text, and the x of each from the line's start.
	struct text_line
	{
		size_t start = 0;
		size_t end = 0;
		// The line ends at a line break or the text's end, rather than where it wrapped.
		bool paragraph_end = true;
		std::vector<size_t> offsets;
		std::vector<int> xs;
	};

	// Every boundary of a paragraph, as offsets into the text, and its x from the paragraph's start as it is drawn.
	struct shaped_paragraph
	{
		std::vector<size_t> offsets;
		std::vector<int> xs;
	};

	// The model's text [start, end) shaped on one line in font, each code point drawn as mask where there is one - a
	// password's dot - and otherwise as itself. Layout shapes it; where it cannot, each prefix is measured.
	shaped_paragraph shape_paragraph(render::measure_context& mc, const render::text_layout_ptr& layout,
	                                 render::font_face font, const text_edit_model& model, size_t start, size_t end,
	                                 std::string_view mask = {});

	// Adds the lines a paragraph wraps to at width - after the last space that fits, a space that would just overflow
	// included, or mid-word where one word is wider than the line - or its one line where width is 0.
	void wrap_paragraph(std::vector<text_line>& lines, std::string_view text, const shaped_paragraph& paragraph,
	                    int width);

	// The line holding an offset. Where a line wrapped, the offset it ends on starts the next.
	size_t line_of(std::span<const text_line> lines, size_t pos);
	int x_of(const text_line& line, size_t pos);
	// The boundary nearest x on a line; past the end of a line that wrapped, the last one before its end.
	size_t offset_at(const text_line& line, int x);

	inline int text_width(const text_line& line)
	{
		return line.xs.empty() ? 0 : line.xs.back();
	}
}

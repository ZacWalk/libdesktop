// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Resize hit testing inside a custom-caption window's client area.

#pragma once

#include "libdesktop/core.h"

namespace platform::detail
{
	enum class resize_edge
	{
		none,
		left,
		right,
		top,
		bottom,
		top_left,
		top_right,
		bottom_left,
		bottom_right
	};

	inline resize_edge resize_edge_at(const core::sizei extent, const core::pointi point, const double scale)
	{
		using enum resize_edge;
		const auto [x, y] = point;
		if (x < 0 || x >= extent.cx || y < 0 || y >= extent.cy) return none;
		const auto side = std::max(1, core::round(9 * scale));
		const auto bottom_width = std::max(side, core::round(16 * scale));
		const auto corner = std::max(side, core::round(24 * scale));
		if (y < side) return x < corner ? top_left : x >= extent.cx - corner ? top_right : top;
		if (y >= extent.cy - bottom_width)
			return x < corner ? bottom_left : x >= extent.cx - corner ? bottom_right : bottom;
		if (x < side) return y < corner ? top_left : y >= extent.cy - corner ? bottom_left : left;
		if (x >= extent.cx - side) return y < corner ? top_right : y >= extent.cy - corner ? bottom_right : right;
		return none;
	}
}

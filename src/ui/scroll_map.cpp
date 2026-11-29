// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Rasterise and draw the scroll track's map in physical pixels: points, and a list's entries as blocks.

#include "libdesktop/ui/scroll_map.h"

#include <algorithm>

namespace ui
{
	void scroll_map::reset(const core::sizei extent)
	{
		_extent = extent.is_empty() ? core::sizei{} : extent;
		_pixels.resize(static_cast<size_t>(_extent.cx) * _extent.cy);
		std::ranges::fill(_pixels, 0);
		if (_extent.is_empty()) free_graphics_resources();
		_dirty = true;
	}

	std::span<core::color32> scroll_map::row(const int y)
	{
		_dirty = true;
		return std::span(_pixels).subspan(static_cast<size_t>(y) * _extent.cx, _extent.cx);
	}

	int scroll_map::project(const int position, const int content_extent, const int pixels)
	{
		if (content_extent <= 0 || pixels <= 0) return 0;
		return static_cast<int>(static_cast<int64_t>(std::clamp(position, 0, content_extent - 1)) * pixels /
		                        content_extent);
	}

	core::recti scroll_map::project(const core::recti bounds, const core::sizei content) const
	{
		if (_extent.is_empty() || content.is_empty() || bounds.is_empty()) return {};
		const auto left = project(bounds.left, content.cx, _extent.cx);
		const auto top = project(bounds.top, content.cy, _extent.cy);
		const auto right = std::max(left + 1, project(bounds.right - 1, content.cx, _extent.cx) + 1);
		const auto bottom = std::max(top + 1, project(bounds.bottom - 1, content.cy, _extent.cy) + 1);
		return {left, top, std::min(right, _extent.cx), std::min(bottom, _extent.cy)};
	}

	void scroll_map::plot(const core::pointi point, const core::sizei content, const core::color32 color)
	{
		if (_extent.is_empty() || content.is_empty()) return;
		const auto x = project(point.x, content.cx, _extent.cx);
		const auto y = project(point.y, content.cy, _extent.cy);
		row(y)[x] = color;
	}

	void scroll_map::fill(const core::recti bounds, const core::color32 color)
	{
		const auto clipped = bounds.intersection({0, 0, _extent.cx, _extent.cy});
		if (clipped.is_empty()) return;
		for (auto y = clipped.top; y < clipped.bottom; ++y)
			std::fill_n(row(y).begin() + clipped.left, clipped.width(), color);
	}

	void scroll_map::block(const core::recti bounds, const core::sizei content, const core::color32 ink)
	{
		if (_extent.is_empty() || content.is_empty() || bounds.is_empty()) return;
		// An edge two entries share falls on the same pixel from either side, so neighbours never overlap.
		const auto edge = [](const int position, const int content_extent, const int pixels)
		{
			return static_cast<int>(static_cast<int64_t>(std::clamp(position, 0, content_extent)) * pixels /
			                        content_extent);
		};
		auto left = edge(bounds.left, content.cx, _extent.cx);
		auto right = edge(bounds.right, content.cx, _extent.cx);
		auto top = edge(bounds.top, content.cy, _extent.cy);
		auto bottom = edge(bounds.bottom, content.cy, _extent.cy);
		// The pixel left of each entry and the one below it are left empty, so entries side by side, and rows, never
		// run into one another; an entry too small to spare them keeps the one pixel it has.
		if (right - left >= 2) ++left;
		else right = left + 1;
		if (bottom - top >= 2) --bottom;
		else bottom = top + 1;
		fill({left, top, right, bottom}, ink);
	}

	core::color32 scroll_map::entry_ink(const core::color32 background, const core::color32 text)
	{
		// The bar is black over the list, as faint as a draw context's backdrops are unless told otherwise.
		const auto backdrop = core::lerp(background, core::rgba(0, 0, 0), render::color_style{}.bg_alpha);
		return pixel_color(core::lerp(backdrop, text, 0.3f));
	}

	void scroll_map::draw(render::draw_context& dc, const core::pointi origin, const float opacity) const
	{
		if (_extent.is_empty()) return;
		const core::recti bounds(origin, _extent);
		if (!bounds.intersects(dc.clip_bounds())) return;
		if (!_texture || !_texture->is_valid())
		{
			_texture = dc.create_texture();
			_dirty = true;
		}
		if (!_texture) return;
		if (_dirty)
		{
			const auto result = _texture->update(_extent, core::pixel_format::bgra8, core::orientation::top_left,
			                                     reinterpret_cast<const uint8_t*>(_pixels.data()),
			                                     _extent.cx * sizeof(core::color32),
			                                     _pixels.size() * sizeof(core::color32));
			if (result == render::texture_update_result::failed)
			{
				core::log("scroll_map", "Could not upload the scroll map");
				return;
			}
			_dirty = false;
		}
		dc.draw_texture(_texture, bounds, opacity * dc.colors.alpha, render::texture_sampler::point);
	}
}

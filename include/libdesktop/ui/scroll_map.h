// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: A pixel map of content, composited into a scroll track in one draw: a point a thing, or the layout of a
// list - each entry a grey block where it lies - as a minimap draws one.

#pragma once

#include "libdesktop/render/context.h"

#include <span>
#include <vector>

namespace ui
{
	class scroll_map
	{
		core::sizei _extent;
		std::vector<core::color32> _pixels;
		mutable render::texture_ptr _texture;
		mutable bool _dirty = false;

	public:
		// Start a transparent map at the track's physical size; reuse its storage.
		void reset(core::sizei extent);
		core::sizei extent() const { return _extent; }
		std::span<core::color32> row(int y);
		// Plot one pixel at the corresponding point in the full scrollable content.
		void plot(core::pointi point, core::sizei content, core::color32 color);
		static int project(int position, int content_extent, int pixels);
		// Where bounds, in content of that extent, falls on the map: at least a pixel each way wherever it falls on it.
		core::recti project(core::recti bounds, core::sizei content) const;
		// Fills a rectangle of the map, in its own pixels.
		void fill(core::recti bounds, core::color32 color);
		// Paints an entry of a list - a thumbnail, a row of details - as a block of ink where it lies in content of that
		// extent, leaving the pixel to its left and the one below it empty, so entries side by side, and rows, read as
		// many rather than as one.
		void block(core::recti bounds, core::sizei content, core::color32 ink);
		// The ink a list's minimap paints its entries in, as a map pixel, from the list's background and text colours:
		// a grey a step from the bar's backdrop towards the text, so the map is a guide to the list beside it and never
		// as bright as what it maps. Mixed here, as the map's pixels are drawn opaque.
		static core::color32 entry_ink(core::color32 background, core::color32 text);
		static core::color32 pixel_color(const core::color32 color)
		{
			return core::rgba(core::get_b(color), core::get_g(color), core::get_r(color));
		}
		void draw(render::draw_context& dc, core::pointi origin, float opacity) const;
		void free_graphics_resources() const { _texture.reset(); }
	};
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Software-rendered extruded charts — the tilted pie chart and the isometric block
// calendar — with a 1x pixel identity buffer for exact hit testing against the drawn silhouette.

#pragma once

#include "libdesktop/core.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace ui
{
	// Shared directional light in view-plane units (y up) so lit charts and globes share one panel.
	inline constexpr double chart_light_x = -0.55;
	inline constexpr double chart_light_y = 0.65;

	// Supersampling factor for antialiased silhouettes; the identity buffer stays at 1x pointer resolution.
	inline constexpr int chart_supersample = 2;

	// Vertical squash, extruded rim, hover lift and centre well as fractions of the pie's radius.
	inline constexpr double pie_chart_squash = 0.72;
	inline constexpr double pie_chart_rim = 0.14;
	inline constexpr double pie_chart_lift = 0.055;
	inline constexpr double pie_chart_hole = 0.56;
	inline constexpr int pie_chart_segment_count = 64;

	// Total tilted pie height as a fraction of its width.
	inline constexpr double pie_chart_aspect = (2.0 * pie_chart_squash + pie_chart_rim + pie_chart_lift) / 2.0;

	// Pixel identities recorded by render_pie_chart: 0 is transparent background, 1 is the centre well.
	inline constexpr uint16_t pie_chart_hole_id = 1;
	inline constexpr uint16_t pie_chart_wedge_id_base = 2;

	// Logarithmic height compression so counts spanning orders of magnitude remain legible together.
	inline double chart_log_height(const uint64_t count, const uint64_t max_count)
	{
		if (count == 0 || max_count == 0) return 0.0;
		return std::log1p(static_cast<double>(count)) / std::log1p(static_cast<double>(max_count));
	}

	// Reusable rasterised chart output: premultiplied 1x bgra8 pixels plus a 1x hit-test identity buffer.
	class chart_surface
	{
		core::surface_ptr _pixels;
		core::surface_ptr _scratch;
		std::vector<uint16_t> _ids;
		core::sizei _extent;

	public:
		static constexpr uint16_t no_id = 0;

		bool prepare(core::sizei extent);
		[[nodiscard]] bool is_ready() const { return _extent.cx > 0 && core::is_valid(_pixels) && core::is_valid(_scratch); }
		[[nodiscard]] core::sizei extent() const { return _extent; }
		[[nodiscard]] const core::surface_ptr& pixels() const { return _pixels; }

		[[nodiscard]] uint16_t id_at(const core::pointi at) const
		{
			if (at.x < 0 || at.y < 0 || at.x >= _extent.cx || at.y >= _extent.cy) return no_id;
			return _ids[static_cast<size_t>(at.y) * _extent.cx + at.x];
		}

		[[nodiscard]] core::surface& supersampled() const { return *_scratch; }
		uint16_t* ids() { return _ids.data(); }
		void clear();
		void reduce() const;
	};

	struct pie_chart_wedge
	{
		core::color32 color = 0; // in surface channel order (ABGR via core::abgr)
		uint16_t id = chart_surface::no_id;
		bool raised = false;
	};

	struct pie_chart_scene
	{
		std::array<pie_chart_wedge, pie_chart_segment_count> wedges{};
		core::color32 hole_color = 0;
		uint16_t hole_id = pie_chart_hole_id;
	};

	void render_pie_chart(chart_surface& destination, const pie_chart_scene& scene);

	struct calendar_chart_cell
	{
		core::recti cell; // 1x cell rect
		int height = 0;   // 1x pixels above the cell floor
		core::color32 color = 0;
		uint16_t id = chart_surface::no_id;
		bool raised = false;
	};

	struct calendar_chart_style
	{
		int depth_x = 4; // signed: >0 recedes up-right, <0 recedes up-left
		int depth_y = 5;
		int gap = 2;
		int lift = 2;
	};

	// With restart=false, composites over existing pixels so callers can layer bands into one surface.
	void render_calendar_chart(chart_surface& destination, const std::vector<calendar_chart_cell>& cells,
	                           const calendar_chart_style& style, bool restart = true);
}

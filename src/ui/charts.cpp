// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Software rasterisers for extruded lit pie and calendar charts with 1x hit-test identity buffers.

#include "libdesktop/ui/charts.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <numbers>

namespace ui
{
	namespace
	{
		inline core::color32 shade(const core::color32 c, const double factor)
		{
			const auto q = static_cast<uint32_t>(std::clamp(factor, 0.0, 1.0) * 256.0);
			const auto rb = (((c & 0x00FF00FFu) * q) >> 8) & 0x00FF00FFu;
			const auto g = (((c & 0x0000FF00u) * q) >> 8) & 0x0000FF00u;
			return 0xFF000000u | rb | g;
		}

		// Fast atan2 (~0.005 rad max error) keeps hover re-rasterisation inside a frame.
		inline double fast_atan2(const double y, const double x)
		{
			if (x == 0.0 && y == 0.0) return 0.0;

			const auto ax = std::abs(x);
			const auto ay = std::abs(y);
			const auto a = std::min(ax, ay) / std::max(ax, ay);
			const auto s = a * a;

			auto r = ((-0.0464964749 * s + 0.15931422) * s - 0.327622764) * s * a + a;

			if (ay > ax) r = (std::numbers::pi * 0.5) - r;
			if (x < 0.0) r = std::numbers::pi - r;
			return y < 0.0 ? -r : r;
		}

		void fill_convex(core::surface& surface, uint16_t* ids, const core::sizei extent,
		                 const std::array<core::pointi, 4>& pts, const core::color32 color, const uint16_t id)
		{
			const auto dims = surface.dimensions();

			auto y_first = pts[0].y;
			auto y_last = pts[0].y;

			for (const auto& p : pts)
			{
				y_first = std::min(y_first, p.y);
				y_last = std::max(y_last, p.y);
			}

			y_first = std::max(y_first, 0);
			y_last = std::min(y_last, dims.cy - 1);

			for (auto y = y_first; y <= y_last; ++y)
			{
				const auto yc = y + 0.5;
				auto x_min = std::numeric_limits<double>::max();
				auto x_max = std::numeric_limits<double>::lowest();

				for (auto i = 0; i < 4; ++i)
				{
					const auto a = pts[i];
					const auto b = pts[(i + 1) & 3];
					if (a.y == b.y) continue;
					if (yc < std::min(a.y, b.y) || yc >= std::max(a.y, b.y)) continue;

					const auto t = (yc - a.y) / static_cast<double>(b.y - a.y);
					const auto x = a.x + t * (b.x - a.x);
					x_min = std::min(x_min, x);
					x_max = std::max(x_max, x);
				}

				if (x_min > x_max) continue;

				const auto x_start = std::max(0, static_cast<int>(std::ceil(x_min - 0.5)));
				const auto x_end = std::min(dims.cx - 1, static_cast<int>(std::floor(x_max - 0.5)));
				if (x_start > x_end) continue;

				auto* const line = std::bit_cast<core::color32*>(surface.pixels_line(y));
				for (auto x = x_start; x <= x_end; ++x) line[x] = color;

				if (id != chart_surface::no_id && (y & 1) == 0)
				{
					auto* const id_line = ids + static_cast<size_t>(y / chart_supersample) * extent.cx;
					for (auto x = x_start + (x_start & 1); x <= x_end; x += chart_supersample)
					{
						id_line[x / chart_supersample] = id;
					}
				}
			}
		}
	}

	bool chart_surface::prepare(const core::sizei extent)
	{
		if (extent.cx < 4 || extent.cy < 4) return false;

		const core::sizei supersampled(extent.cx * chart_supersample, extent.cy * chart_supersample);

		if (!core::is_valid(_scratch) || _scratch->dimensions() != supersampled)
		{
			_scratch = std::make_shared<core::surface>();
			_scratch->alloc(supersampled, core::pixel_format::bgra8);
		}

		if (!core::is_valid(_pixels) || _pixels->dimensions() != extent)
		{
			_pixels = std::make_shared<core::surface>();
			_pixels->alloc(extent, core::pixel_format::bgra8);
		}

		if (_extent != extent)
		{
			_ids.assign(static_cast<size_t>(extent.cx) * extent.cy, no_id);
			_extent = extent;
		}

		return is_ready();
	}

	void chart_surface::clear()
	{
		if (!is_ready()) return;
		std::memset(_scratch->pixels(), 0, _scratch->size());
		std::ranges::fill(_ids, no_id);
	}

	void chart_surface::reduce() const
	{
		if (!is_ready()) return;

		static_assert(chart_supersample == 2, "the box reduction below is written for a 2x supersample");

		for (auto y = 0; y < _extent.cy; ++y)
		{
			const auto* const src0 = std::bit_cast<const core::color32*>(_scratch->pixels_line(y * 2));
			const auto* const src1 = std::bit_cast<const core::color32*>(_scratch->pixels_line(y * 2 + 1));
			auto* const dst = std::bit_cast<core::color32*>(_pixels->pixels_line(y));

			for (auto x = 0; x < _extent.cx; ++x)
			{
				const auto a = src0[x * 2];
				const auto b = src0[x * 2 + 1];
				const auto c = src1[x * 2];
				const auto d = src1[x * 2 + 1];

				const auto rb = (a & 0x00FF00FFu) + (b & 0x00FF00FFu) + (c & 0x00FF00FFu) + (d & 0x00FF00FFu);
				const auto ga = ((a >> 8) & 0x00FF00FFu) + ((b >> 8) & 0x00FF00FFu) + ((c >> 8) & 0x00FF00FFu) +
				                ((d >> 8) & 0x00FF00FFu);

				dst[x] = ((rb >> 2) & 0x00FF00FFu) | (((ga >> 2) & 0x00FF00FFu) << 8);
			}
		}
	}

	void render_pie_chart(chart_surface& destination, const pie_chart_scene& scene)
	{
		if (!destination.is_ready()) return;

		destination.clear();

		auto& surface = destination.supersampled();
		const auto dims = surface.dimensions();
		const auto extent = destination.extent();
		auto* const ids = destination.ids();

		const auto margin = static_cast<double>(chart_supersample);
		const auto width = static_cast<double>(dims.cx);
		const auto height = static_cast<double>(dims.cy);

		const auto radius = std::min((width - 2.0 * margin) / 2.0,
		                             (height - 2.0 * margin) / (2.0 * pie_chart_squash + pie_chart_rim + pie_chart_lift));

		if (radius < 4.0) return;

		const auto rim = radius * pie_chart_rim;
		const auto lift = radius * pie_chart_lift;
		const auto hole = radius * pie_chart_hole;
		const auto drawn_height = 2.0 * radius * pie_chart_squash + rim + lift;

		const auto centre_x = width / 2.0;
		const auto centre_y = (height - drawn_height) / 2.0 + lift + radius * pie_chart_squash;

		const auto radius2 = radius * radius;
		const auto hole2 = hole * hole;
		const auto segments_per_radian = pie_chart_segment_count / (2.0 * std::numbers::pi);

		const auto light_x = chart_light_x;
		const auto light_y = -chart_light_y;

		const auto segment_at = [segments_per_radian](const double dx, const double dz)
		{
			const auto index = static_cast<int>((fast_atan2(dz, dx) + std::numbers::pi) * segments_per_radian);
			return std::clamp(index, 0, pie_chart_segment_count - 1);
		};

		const auto y_first = std::max(0, static_cast<int>(std::floor(centre_y - radius * pie_chart_squash - lift - 1.0)));
		const auto y_last = std::min(dims.cy - 1, static_cast<int>(std::ceil(centre_y + radius * pie_chart_squash + rim)));
		const auto x_first = std::max(0, static_cast<int>(std::floor(centre_x - radius - 1.0)));
		const auto x_last = std::min(dims.cx - 1, static_cast<int>(std::ceil(centre_x + radius)));

		for (auto y = y_first; y <= y_last; ++y)
		{
			auto* const line = std::bit_cast<core::color32*>(surface.pixels_line(y));
			auto* const id_line = (y & 1) == 0 ? ids + static_cast<size_t>(y / chart_supersample) * extent.cx : nullptr;
			const auto py = y + 0.5 - centre_y;

			for (auto x = x_first; x <= x_last; ++x)
			{
				const auto px = x + 0.5 - centre_x;

				core::color32 color = 0;
				auto id = chart_surface::no_id;

				for (auto pass = 0; pass < 2 && color == 0; ++pass)
				{
					const auto want_raised = pass == 0;
					const auto dz = (py + (want_raised ? lift : 0.0)) / pie_chart_squash;
					const auto distance2 = px * px + dz * dz;

					if (distance2 > radius2 || distance2 < hole2) continue;

					const auto& wedge = scene.wedges[segment_at(px, dz)];
					if (wedge.raised != want_raised) continue;

					const auto toward_light = (px * light_x + dz * pie_chart_squash * light_y) / radius;
					color = shade(wedge.color, std::min(1.0, 0.90 + 0.14 * toward_light));
					id = wedge.id;
				}

				if (color == 0 && std::abs(px) <= radius)
				{
					const auto dz = std::sqrt(std::max(0.0, radius2 - px * px));
					const auto& wedge = scene.wedges[segment_at(px, dz)];
					const auto top = dz * pie_chart_squash - (wedge.raised ? lift : 0.0);

					if (py >= top && py <= dz * pie_chart_squash + rim)
					{
						const auto facing = (px * light_x + dz * light_y) / radius;
						color = shade(wedge.color, std::clamp(0.62 + 0.30 * facing, 0.26, 0.95));
						id = wedge.id;
					}
				}

				if (color == 0 && std::abs(px) <= hole)
				{
					const auto dz = -std::sqrt(std::max(0.0, hole2 - px * px));
					const auto& wedge = scene.wedges[segment_at(px, dz)];
					const auto top = dz * pie_chart_squash - (wedge.raised ? lift : 0.0);

					if (py >= top && py <= dz * pie_chart_squash + rim)
					{
						color = shade(wedge.color, 0.34);
						id = wedge.id;
					}
				}

				if (color == 0)
				{
					const auto dz = py / pie_chart_squash;
					const auto distance2 = px * px + dz * dz;

					if (distance2 <= radius2 && distance2 >= hole2)
					{
						const auto& wedge = scene.wedges[segment_at(px, dz)];

						if (wedge.raised)
						{
							color = shade(wedge.color, 0.48);
							id = wedge.id;
						}
					}
				}

				if (color == 0)
				{
					const auto dz = (py - rim) / pie_chart_squash;

					if (px * px + dz * dz <= hole2)
					{
						color = 0xFF000000u | (scene.hole_color & 0x00FFFFFFu);
						id = scene.hole_id;
					}
				}

				if (color == 0) continue;

				line[x] = color;

				if (id_line && (x & 1) == 0) id_line[x / chart_supersample] = id;
			}
		}

		destination.reduce();
	}

	void render_calendar_chart(chart_surface& destination, const std::vector<calendar_chart_cell>& cells,
	                           const calendar_chart_style& style, const bool restart)
	{
		if (!destination.is_ready()) return;

		if (restart) destination.clear();

		auto& surface = destination.supersampled();
		const auto extent = destination.extent();
		auto* const ids = destination.ids();

		const auto scale = chart_supersample;
		const auto depth_x = (style.depth_x == 0 ? 1 : style.depth_x) * scale;
		const auto depth_y = std::max(1, style.depth_y) * scale;
		const auto gap = std::max(1, style.gap) * scale;
		const auto lift = std::max(0, style.lift) * scale;

		for (const auto& cell : cells)
		{
			const auto left = cell.cell.left * scale + std::max(0, -depth_x);
			const auto right = cell.cell.right * scale - gap - std::max(0, depth_x);
			if (right - left < scale) continue;

			const auto floor_y = cell.cell.bottom * scale - scale - (cell.raised ? lift : 0);
			const auto block_height = std::max(0, cell.height) * scale;
			const auto top_y = floor_y - block_height;

			const auto top_face = core::lighten(cell.color, 0.34f);
			const auto front_face = core::darken(cell.color, 0.10f);
			const auto side_face = depth_x > 0 ? core::darken(cell.color, 0.52f) : core::lighten(cell.color, 0.18f);
			const auto side_edge = depth_x > 0 ? right : left;

			fill_convex(surface, ids, extent,
			            {core::pointi(left, top_y), core::pointi(left + depth_x, top_y - depth_y),
			             core::pointi(right + depth_x, top_y - depth_y), core::pointi(right, top_y)},
			            shade(top_face, 1.0), cell.id);

			if (block_height > 0)
			{
				fill_convex(surface, ids, extent,
				            {core::pointi(side_edge, top_y), core::pointi(side_edge + depth_x, top_y - depth_y),
				             core::pointi(side_edge + depth_x, floor_y - depth_y), core::pointi(side_edge, floor_y)},
				            shade(side_face, 1.0), cell.id);

				fill_convex(surface, ids, extent,
				            {core::pointi(left, top_y), core::pointi(right, top_y), core::pointi(right, floor_y),
				             core::pointi(left, floor_y)},
				            shade(front_face, 1.0), cell.id);
			}
		}

		destination.reduce();
	}
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The CPU rasterizer's primitives - fills, gradients, shadows, rounded rectangles, ellipses, strokes, glyphs
// and image blits - into a software_canvas. Onto an opaque canvas a run of pixels is blended by the raster kernels;
// one with alpha of its own is blended a pixel at a time with blend_over. A shape decides each pixel's coverage from
// its own geometry, and passes over pixels it can prove wholly in or out of it with the samples it would otherwise
// take, so what it draws is what sampling every pixel draws.

#include "libdesktop/render.h"
#include "libdesktop/render/software.h"
#include "raster.h"

#include <cstring>
#include <numbers>

namespace
{
	using render::raster::alpha_one;

	const render::raster::kernels& kernels()
	{
		return render::raster::best();
	}

	uint32_t* row_of(uint8_t* const p)
	{
		return reinterpret_cast<uint32_t*>(p);
	}

	uint32_t load_pixel(const uint8_t* const p)
	{
		uint32_t v;
		memcpy(&v, p, sizeof(v));
		return v;
	}

	// Runs of pixels a shape covers whole, all in one colour, prepared once for the shape.
	class span_painter
	{
		const render::software_canvas& _canvas;
		core::color _c;
		render::raster::solid _solid;
		bool _store = false;
		bool _blend = false;

	public:
		span_painter(const render::software_canvas& canvas, const core::color c) : _canvas(canvas), _c(c)
		{
			if (!(c.a > 0.0f)) return;
			_solid = render::raster::make_solid(c.r, c.g, c.b, c.a);
			_store = c.a >= 1.0f || (canvas._opaque && _solid.alpha >= alpha_one);
			_blend = !_store && (!canvas._opaque || _solid.alpha > 0);
		}

		void operator()(const int x0, const int x1, const int y) const
		{
			if (x1 <= x0) return;
			auto* const p = _canvas.pixel(x0, y);

			if (_store)
			{
				std::fill_n(row_of(p), x1 - x0, _solid.pixel);
			}
			else if (_blend && _canvas._opaque)
			{
				kernels().blend_solid(row_of(p), x1 - x0, _solid, _solid.alpha);
			}
			else if (_blend)
			{
				for (auto x = 0; x < x1 - x0; ++x)
					render::blend_over(p + static_cast<ptrdiff_t>(x) * 4, _c, 1.0f, false);
			}
		}
	};

	// The farthest a pixel's sixteen samples lie from its centre, and the slack that keeps a decision made from the
	// centre clear of the arithmetic's rounding.
	constexpr double sample_reach = 0.375 * std::numbers::sqrt2;
	constexpr double decision_margin = 1e-6;

	constexpr int samples_per_axis = 4;
	constexpr int sample_count = samples_per_axis * samples_per_axis;

	double sample_offset(const int s)
	{
		return (s + 0.5) / samples_per_axis;
	}

	// How far either side of an ellipse's centre, in pixels, the rows a pixel row samples reach it - the widest of
	// them when widest, the narrowest otherwise - from each sample row's offset from the centre in radii; negative
	// where none reaches it. A row's offset is worked out as the samples work it out, so a row answered as missing
	// the ellipse has no sample inside it.
	double ellipse_half_width(const double rx, const double cy, const double ry, const int y, const bool widest)
	{
		auto extreme = widest ? std::numeric_limits<double>::max() : 0.0;

		for (auto s = 0; s < samples_per_axis; ++s)
		{
			const auto py = (y + sample_offset(s) - cy) / ry;
			extreme = widest ? std::min(extreme, py * py) : std::max(extreme, py * py);
		}

		if (widest) return extreme > 1.0 ? -1.0 : rx * std::sqrt(std::max(0.0, 1.0 - extreme));
		return extreme >= 1.0 ? -1.0 : rx * std::sqrt(1.0 - extreme);
	}

	struct blit_scratch
	{
		std::vector<int> col_offsets;
		std::vector<float> col_weights;
		std::vector<float> filtered;
		std::vector<uint32_t> pixels;
		std::vector<uint16_t> alphas;

		// Cached horizontal tap key: bands of the same scaled image share one column table.
		int tap_r_left = 0;
		int tap_width = 0;
		int tap_dst_left = 0;
		int tap_dst_w = 0;
		int tap_src_left = 0;
		int tap_src_w_rect = 0;
		int tap_src_w = 0;
		int tap_count_cached = 0;
	};

	blit_scratch& scratch()
	{
		thread_local blit_scratch s;
		return s;
	}

	// Source rows filtered across, kept while the rows below still read them: an enlargement filters each source row
	// once however many destination rows it lies under.
	class filtered_rows
	{
		float* _data = nullptr;
		int _width = 0;
		int _slots = 0;
		std::array<int, 4> _keys{};
		std::array<uint64_t, 4> _stamps{};
		uint64_t _clock = 0;

	public:
		filtered_rows(std::vector<float>& storage, const int taps, const int width) : _width(width), _slots(taps)
		{
			storage.resize(static_cast<size_t>(taps) * width * 4);
			_data = storage.data();
			_keys.fill(-1);
		}

		float* slot(const int i) const { return _data + static_cast<size_t>(i) * _width * 4; }

		// The rows at these byte offsets into the source, filtered with make into any slot the row does not need.
		template <typename Make> void find(const int* const offsets, const int taps, const float** rows, Make&& make)
		{
			int slots[4] = {-1, -1, -1, -1};

			for (auto j = 0; j < taps; ++j)
			{
				for (auto s = 0; s < _slots; ++s)
					if (_keys[s] == offsets[j]) slots[j] = s;
			}

			for (auto j = 0; j < taps; ++j)
			{
				if (slots[j] >= 0) continue;

				for (auto k = 0; k < j; ++k)
					if (offsets[k] == offsets[j]) slots[j] = slots[k];
				if (slots[j] >= 0) continue;

				auto victim = -1;
				for (auto s = 0; s < _slots; ++s)
				{
					const auto needed = std::find(slots, slots + taps, s) != slots + taps;
					if (!needed && (victim < 0 || _stamps[s] < _stamps[victim])) victim = s;
				}

				make(slot(victim), offsets[j]);
				_keys[victim] = offsets[j];
				slots[j] = victim;
			}

			++_clock;
			for (auto j = 0; j < taps; ++j)
			{
				_stamps[slots[j]] = _clock;
				rows[j] = slot(slots[j]);
			}
		}
	};
}

std::string_view render::software_kernels()
{
	return raster::best().name;
}

render::software_canvas::sampled_pixel render::software_canvas::sample(const uint8_t* pixels, const int stride,
                                                                       const int width, const int height,
                                                                       const double x, const double y,
                                                                       const texture_sampler sampler) noexcept
{
	const auto pixel_at = [=](const int px, const int py)
	{
		return pixels + static_cast<ptrdiff_t>(std::clamp(py, 0, height - 1)) * stride +
		       static_cast<ptrdiff_t>(std::clamp(px, 0, width - 1)) * 4;
	};

	if (sampler == texture_sampler::point)
	{
		const auto* p = pixel_at(static_cast<int>(std::floor(x + 0.5)), static_cast<int>(std::floor(y + 0.5)));
		return {p[0], p[1], p[2], p[3]};
	}

	const auto x0 = static_cast<int>(std::floor(x));
	const auto y0 = static_cast<int>(std::floor(y));
	const auto fx = x - x0;
	const auto fy = y - y0;
	if (sampler == texture_sampler::bilinear)
	{
		const auto* p00 = pixel_at(x0, y0);
		const auto* p10 = pixel_at(x0 + 1, y0);
		const auto* p01 = pixel_at(x0, y0 + 1);
		const auto* p11 = pixel_at(x0 + 1, y0 + 1);
		const auto w00 = (1.0 - fx) * (1.0 - fy);
		const auto w10 = fx * (1.0 - fy);
		const auto w01 = (1.0 - fx) * fy;
		const auto w11 = fx * fy;
		const auto channel = [&](const int c)
		{
			return static_cast<int>(p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11);
		};
		return {channel(0), channel(1), channel(2), channel(3)};
	}

	const auto weights = [](const double f)
	{
		return std::array{f * (-0.5 + f * (1.0 - 0.5 * f)), 1.0 + f * f * (1.5 * f - 2.5),
		                  f * (0.5 + f * (2.0 - 1.5 * f)), f * f * (-0.5 + 0.5 * f)};
	};
	const auto wx = weights(fx);
	const auto wy = weights(fy);
	double channels[4]{};
	for (auto yy = 0; yy < 4; ++yy)
	{
		for (auto xx = 0; xx < 4; ++xx)
		{
			const auto* p = pixel_at(x0 + xx - 1, y0 + yy - 1);
			const auto weight = wx[xx] * wy[yy];
			for (auto channel = 0; channel < 4; ++channel) channels[channel] += p[channel] * weight;
		}
	}
	return {
		static_cast<int>(std::clamp(channels[0], 0.0, 255.0)),
		static_cast<int>(std::clamp(channels[1], 0.0, 255.0)),
		static_cast<int>(std::clamp(channels[2], 0.0, 255.0)),
		static_cast<int>(std::clamp(channels[3], 0.0, 255.0)),
	};
}

render::software_canvas::sampled_wide_pixel render::software_canvas::sample_wide(const uint8_t* pixels,
                                                                                 const int stride, const int width,
                                                                                 const int height, const double x,
                                                                                 const double y,
                                                                                 const texture_sampler sampler) noexcept
{
	const auto pixel_at = [=](const int px, const int py)
	{
		return std::bit_cast<const uint16_t*>(pixels + static_cast<ptrdiff_t>(std::clamp(py, 0, height - 1)) * stride) +
		       static_cast<ptrdiff_t>(std::clamp(px, 0, width - 1)) * 4;
	};
	const auto result = [](const double (&channels)[4])
	{
		const auto unit = [](const double v)
		{
			return static_cast<float>(std::clamp(v / 65535.0, 0.0, 1.0));
		};
		return sampled_wide_pixel{unit(channels[0]), unit(channels[1]), unit(channels[2]), unit(channels[3])};
	};
	double channels[4]{};

	if (sampler == texture_sampler::point)
	{
		const auto* p = pixel_at(static_cast<int>(std::floor(x + 0.5)), static_cast<int>(std::floor(y + 0.5)));
		for (auto c = 0; c < 4; ++c) channels[c] = p[c];
		return result(channels);
	}

	const auto x0 = static_cast<int>(std::floor(x));
	const auto y0 = static_cast<int>(std::floor(y));
	const auto fx = x - x0;
	const auto fy = y - y0;

	if (sampler == texture_sampler::bilinear)
	{
		const std::array<std::pair<const uint16_t*, double>, 4> taps{{{pixel_at(x0, y0), (1.0 - fx) * (1.0 - fy)},
		                                                              {pixel_at(x0 + 1, y0), fx * (1.0 - fy)},
		                                                              {pixel_at(x0, y0 + 1), (1.0 - fx) * fy},
		                                                              {pixel_at(x0 + 1, y0 + 1), fx * fy}}};

		for (const auto& [p, weight] : taps)
		{
			for (auto c = 0; c < 4; ++c) channels[c] += p[c] * weight;
		}

		return result(channels);
	}

	const auto weights = [](const double f)
	{
		return std::array{f * (-0.5 + f * (1.0 - 0.5 * f)), 1.0 + f * f * (1.5 * f - 2.5),
		                  f * (0.5 + f * (2.0 - 1.5 * f)), f * f * (-0.5 + 0.5 * f)};
	};
	const auto wx = weights(fx);
	const auto wy = weights(fy);

	for (auto yy = 0; yy < 4; ++yy)
	{
		for (auto xx = 0; xx < 4; ++xx)
		{
			const auto* p = pixel_at(x0 + xx - 1, y0 + yy - 1);
			const auto weight = wx[xx] * wy[yy];
			for (auto c = 0; c < 4; ++c) channels[c] += p[c] * weight;
		}
	}

	return result(channels);
}

void render::software_canvas::clear(const core::color c) const
{
	const auto r = clamp_to_clip(buffer_bounds());
	if (r.is_empty()) return;

	const auto b = to_byte(c.b);
	const auto g = to_byte(c.g);
	const auto red = to_byte(c.r);
	const auto a = _opaque ? uint8_t{255} : to_byte(c.a);
	const auto pixel_value = static_cast<uint32_t>(b) | static_cast<uint32_t>(g) << 8 |
	                         static_cast<uint32_t>(red) << 16 | static_cast<uint32_t>(a) << 24;

	for (auto y = r.top; y < r.bottom; ++y)
	{
		std::fill_n(row_of(pixel(r.left, y)), r.width(), pixel_value);
	}
}

void render::software_canvas::fill_rect(const core::recti bounds, const core::color c) const
{
	const auto r = clamp_to_clip(bounds);
	if (r.is_empty() || c.a <= 0.0f) return;

	const span_painter paint(*this, c);
	for (auto y = r.top; y < r.bottom; ++y) paint(r.left, r.right, y);
}

void render::software_canvas::fill_rect_gradient(const core::recti bounds, const core::color c_centre,
                                                 const core::color c_corner) const
{
	const auto r = clamp_to_clip(bounds);
	if (r.is_empty()) return;
	if (c_centre.a <= 0.0f && c_corner.a <= 0.0f) return;

	const auto cx = (bounds.left + bounds.right) * 0.5f;
	const auto cy = (bounds.top + bounds.bottom) * 0.5f;
	const auto hw = std::max(bounds.width() * 0.5f, 0.5f);
	const auto hh = std::max(bounds.height() * 0.5f, 0.5f);
	const auto opaque_fill = _opaque && c_centre.a >= 1.0f && c_corner.a >= 1.0f;

	for (auto y = r.top; y < r.bottom; ++y)
	{
		const auto ty = std::min(std::abs((y + 0.5f) - cy) / hh, 1.0f);
		const auto span = ty * hw;

		// [mid_left, mid_right) is where the vertical term wins and the colour is constant.
		const auto mid_left = std::clamp(static_cast<int>(std::ceil(cx - span - 0.5f)), r.left, r.right);
		const auto mid_right = std::clamp(static_cast<int>(std::floor(cx + span - 0.5f)) + 1, mid_left, r.right);

		const auto ramp = [&](const int x)
		{
			const auto tx = std::min(std::abs((x + 0.5f) - cx) / hw, 1.0f);
			return lerp_color(c_centre, c_corner, std::max(tx, ty));
		};

		auto* p = pixel(r.left, y);

		for (auto x = r.left; x < mid_left; ++x, p += 4)
		{
			blend_over(p, ramp(x), 1.0f, _opaque);
		}

		if (mid_right > mid_left)
		{
			const auto mid = lerp_color(c_centre, c_corner, ty);

			if (opaque_fill)
			{
				const auto pixel_value = static_cast<uint32_t>(to_byte(mid.b)) |
				                         static_cast<uint32_t>(to_byte(mid.g)) << 8 |
				                         static_cast<uint32_t>(to_byte(mid.r)) << 16 | 0xff000000u;
				std::fill_n(row_of(p), mid_right - mid_left, pixel_value);
				p += static_cast<ptrdiff_t>(mid_right - mid_left) * 4;
			}
			else
			{
				for (auto x = mid_left; x < mid_right; ++x, p += 4)
				{
					blend_over(p, mid, 1.0f, _opaque);
				}
			}
		}

		for (auto x = mid_right; x < r.right; ++x, p += 4)
		{
			blend_over(p, ramp(x), 1.0f, _opaque);
		}
	}
}

void render::software_canvas::fill_border_gradient(const core::recti inside, const core::recti outside,
                                                   const core::color c_inside, const core::color c_outside) const
{
	if (c_inside.a <= 0.0f && c_outside.a <= 0.0f) return;

	constexpr auto never = std::numeric_limits<float>::max();
	const auto wl = static_cast<float>(inside.left - outside.left);
	const auto wr = static_cast<float>(outside.right - inside.right);
	const auto wt = static_cast<float>(inside.top - outside.top);
	const auto wb = static_cast<float>(outside.bottom - inside.bottom);

	const auto fill_band = [&](const core::recti band)
	{
		const auto r = clamp_to_clip(band);
		if (r.is_empty()) return;

		for (auto y = r.top; y < r.bottom; ++y)
		{
			const auto py = y + 0.5f;
			const auto dt = wt > 0.0f ? (py - outside.top) / wt : never;
			const auto db = wb > 0.0f ? (outside.bottom - py) / wb : never;
			const auto ty = std::min(dt, db);

			auto* p = pixel(r.left, y);

			for (auto x = r.left; x < r.right; ++x, p += 4)
			{
				const auto px = x + 0.5f;
				const auto dl = wl > 0.0f ? (px - outside.left) / wl : never;
				const auto dr = wr > 0.0f ? (outside.right - px) / wr : never;
				const auto t = std::min(std::min(dl, dr), ty);

				// Everything the ring does not cover interpolates past the inner edge.
				if (t > 1.0f) continue;
				blend_over(p, lerp_color(c_outside, c_inside, std::max(t, 0.0f)), 1.0f, _opaque);
			}
		}
	};

	fill_band(core::recti(outside.left, outside.top, inside.left, outside.bottom));
	fill_band(core::recti(inside.right, outside.top, outside.right, outside.bottom));
	fill_band(core::recti(inside.left, outside.top, inside.right, inside.top));
	fill_band(core::recti(inside.left, inside.bottom, inside.right, outside.bottom));
}

void render::software_canvas::fill_shadow(const core::recti bounds, const int width, const float alpha) const
{
	const auto r = clamp_to_clip(bounds);
	if (r.is_empty() || width <= 0 || alpha <= 0.0f) return;

	const auto w = static_cast<float>(width);
	const auto cx = static_cast<float>(bounds.left + bounds.right) / 2.0f;
	const auto cy = static_cast<float>(bounds.top + bounds.bottom) / 2.0f;
	// Half the enclosed rectangle: nothing for a shadow too small to hold both its bands.
	const auto hx = std::max(static_cast<float>(bounds.width()) / 2.0f - w, 0.0f);
	const auto hy = std::max(static_cast<float>(bounds.height()) / 2.0f - w, 0.0f);
	const core::color black(0.0f, 0.0f, 0.0f, alpha);

	for (auto y = r.top; y < r.bottom; ++y)
	{
		const auto dy = std::max(std::abs(y + 0.5f - cy) - hy, 0.0f) / w;
		auto* p = pixel(r.left, y);

		for (auto x = r.left; x < r.right; ++x, p += 4)
		{
			const auto dx = std::max(std::abs(x + 0.5f - cx) - hx, 0.0f) / w;
			if (dx + dy <= 0.0f) continue;

			const auto k = 1.0f - (dx * dx + dy * dy);
			if (k > 0.0f) blend_over(p, black, k * k * k, _opaque);
		}
	}
}

void render::software_canvas::fill_rounded_rect(const core::recti bounds, const core::color c, int radius) const
{
	// An inverted rectangle would make the largest radius negative, below the smallest.
	if (bounds.is_empty()) return;

	const auto max_radius = std::min(bounds.width(), bounds.height()) / 2;
	radius = std::clamp(radius, 0, max_radius);

	if (radius <= 0)
	{
		fill_rect(bounds, c);
		return;
	}

	const auto r = clamp_to_clip(bounds);
	if (r.is_empty()) return;

	const auto cxl = bounds.left + radius;   // left corner centre x
	const auto cxr = bounds.right - radius;  // right corner centre x
	const auto cyt = bounds.top + radius;    // top corner centre y
	const auto cyb = bounds.bottom - radius; // bottom corner centre y
	const auto rf = static_cast<float>(radius);
	const span_painter whole(*this, c);

	// Pixels x0 to x1 of row y in the corner centred at ccx, ccy, covered by how far inside its arc they lie.
	const auto corner = [&](const int x0, const int x1, const int y, const int ccx, const int ccy)
	{
		auto* p = pixel(x0, y);

		for (auto x = x0; x < x1; ++x, p += 4)
		{
			const auto dx = (x + 0.5f) - static_cast<float>(ccx);
			const auto dy = (y + 0.5f) - static_cast<float>(ccy);
			const auto dist = std::sqrt(dx * dx + dy * dy);
			const auto coverage = std::clamp(rf - dist + 0.5f, 0.0f, 1.0f);
			if (coverage > 0.0f) blend_over(p, c, coverage, _opaque);
		}
	};

	for (auto y = r.top; y < r.bottom; ++y)
	{
		if (y >= cyt && y < cyb)
		{
			whole(r.left, r.right, y);
			continue;
		}

		const auto ccy = y < cyt ? cyt : cyb;
		corner(r.left, std::min(cxl, r.right), y, cxl, ccy);
		whole(std::max(cxl, r.left), std::min(cxr, r.right), y);
		corner(std::max(cxr, r.left), r.right, y, cxr, ccy);
	}
}

void render::software_canvas::fill_triangle(const core::pointd a, const core::pointd b, const core::pointd c,
                                            const core::color clr) const
{
	const auto min_x = static_cast<int>(std::floor(std::min({a.X, b.X, c.X})));
	const auto max_x = static_cast<int>(std::ceil(std::max({a.X, b.X, c.X})));
	const auto min_y = static_cast<int>(std::floor(std::min({a.Y, b.Y, c.Y})));
	const auto max_y = static_cast<int>(std::ceil(std::max({a.Y, b.Y, c.Y})));

	const core::recti tri_bounds(min_x, min_y, max_x, max_y);
	const auto r = clamp_to_clip(tri_bounds);
	if (r.is_empty()) return;

	const auto area = (b.X - a.X) * (c.Y - a.Y) - (b.Y - a.Y) * (c.X - a.X);
	if (std::abs(area) < 0.0001) return;
	const auto inv_area = 1.0 / area;

	for (auto y = r.top; y < r.bottom; ++y)
	{
		auto* p = pixel(r.left, y);

		for (auto x = r.left; x < r.right; ++x, p += 4)
		{
			const auto px = x + 0.5;
			const auto py = y + 0.5;

			const auto w0 = ((b.X - px) * (c.Y - py) - (b.Y - py) * (c.X - px)) * inv_area;
			const auto w1 = ((c.X - px) * (a.Y - py) - (c.Y - py) * (a.X - px)) * inv_area;
			const auto w2 = 1.0 - w0 - w1;

			if (w0 >= 0.0 && w1 >= 0.0 && w2 >= 0.0)
			{
				blend_over(p, clr, 1.0f, _opaque);
			}
		}
	}
}

bool render::software_canvas::stroke_reach(core::pointd a, core::pointd b, const double radius, const int y, int& left,
                                           int& right) noexcept
{
	if (!std::isfinite(a.X) || !std::isfinite(a.Y) || !std::isfinite(b.X) || !std::isfinite(b.Y)) return false;
	if (a.Y > b.Y) std::swap(a, b);

	const auto top = y - radius;
	const auto bottom = y + 1.0 + radius;
	if (b.Y < top || a.Y > bottom) return false;

	auto x0 = a.X;
	auto x1 = b.X;
	if (const auto dy = b.Y - a.Y; dy > 0.0)
	{
		x0 = a.X + (b.X - a.X) * std::clamp((top - a.Y) / dy, 0.0, 1.0);
		x1 = a.X + (b.X - a.X) * std::clamp((bottom - a.Y) / dy, 0.0, 1.0);
	}

	left = static_cast<int>(std::clamp(std::floor(std::min(x0, x1) - radius - 1.0), -1e9, 1e9));
	right = static_cast<int>(std::clamp(std::ceil(std::max(x0, x1) + radius + 1.0), -1e9, 1e9));
	return true;
}

namespace
{
	struct prepared_segment
	{
		double ax = 0.0;
		double ay = 0.0;
		double dx = 0.0;
		double dy = 0.0;
		double inv_len_sq = 0.0;
		double len = 0.0;
		double ux = 0.0;
		double uy = 0.0;
		double abs_nx = 0.0;
		double abs_ny = 0.0;

		static prepared_segment make(const core::pointd a, const core::pointd b) noexcept
		{
			prepared_segment s;
			s.ax = a.X;
			s.ay = a.Y;
			s.dx = b.X - a.X;
			s.dy = b.Y - a.Y;
			const auto len_sq = s.dx * s.dx + s.dy * s.dy;
			if (len_sq > 0.0)
			{
				s.inv_len_sq = 1.0 / len_sq;
				s.len = std::sqrt(len_sq);
				const auto inv_len = 1.0 / s.len;
				s.ux = s.dx * inv_len;
				s.uy = s.dy * inv_len;
				s.abs_nx = std::abs(s.uy);
				s.abs_ny = std::abs(s.ux);
			}
			return s;
		}

		double distance_sq(const double px, const double py) const noexcept
		{
			const auto vx = px - ax;
			const auto vy = py - ay;
			if (inv_len_sq <= 0.0) return vx * vx + vy * vy;
			const auto t = std::clamp((vx * dx + vy * dy) * inv_len_sq, 0.0, 1.0);
			const auto ex = vx - t * dx;
			const auto ey = vy - t * dy;
			return ex * ex + ey * ey;
		}
	};

	// Exact area of {(u, v) in [-0.5, 0.5]^2 : nx*u + ny*v <= dist} for unit normal (nx, ny) with non-negative components.
	double half_plane_coverage(const double dist, const double nx, const double ny) noexcept
	{
		const auto a = std::max(nx, ny);
		const auto b = std::min(nx, ny);
		const auto h = 0.5 * (a + b);
		if (dist >= h) return 1.0;
		if (dist <= -h) return 0.0;
		if (b <= 1e-6) return std::clamp(dist / a + 0.5, 0.0, 1.0);

		const auto t = dist + h;
		if (t <= b) return 0.5 * t * t / (a * b);
		if (t <= a) return (t - 0.5 * b) / a;
		const auto rem = a + b - t;
		return 1.0 - 0.5 * rem * rem / (a * b);
	}

	// Coverage in [0, 1] of a pixel by any of the prepared segments: analytic straight-body coverage for the common
	// single-segment interior pixel, and 4x4 subpixel sampling for caps and joins.
	template <typename Segments>
	float stroke_coverage(const int x, const int y, const double radius, const Segments& segments)
	{
		const auto cx = x + 0.5;
		const auto cy = y + 0.5;

		if (segments.size() == 1)
		{
			const auto& seg = segments[0];
			if (seg.len > 0.0)
			{
				const auto vx = cx - seg.ax;
				const auto vy = cy - seg.ay;
				const auto proj = vx * seg.ux + vy * seg.uy;
				// Strictly inside the straight body of the segment (every point of the pixel projects inside [0, len]).
				if (proj >= 0.72 && proj <= seg.len - 0.72)
				{
					const auto perp = vx * (-seg.uy) + vy * seg.ux;
					const auto reach = 0.5 * (seg.abs_nx + seg.abs_ny);
					if (std::abs(perp) + reach <= radius) return 1.0f;
					if (std::abs(perp) - reach >= radius) return 0.0f;
					return static_cast<float>(half_plane_coverage(radius - perp, seg.abs_nx, seg.abs_ny) -
					                          half_plane_coverage(-radius - perp, seg.abs_nx, seg.abs_ny));
				}
			}
		}

		auto all_out = true;

		for (const auto& seg : segments)
		{
			const auto centre = std::sqrt(seg.distance_sq(cx, cy));
			if (centre + sample_reach < radius - decision_margin) return 1.0f;
			if (centre - sample_reach <= radius + decision_margin) all_out = false;
		}

		if (all_out) return 0.0f;

		const auto radius_sq = radius * radius;
		auto covered = 0;

		for (auto sy = 0; sy < samples_per_axis; ++sy)
		{
			const auto py = y + sample_offset(sy);

			for (auto sx = 0; sx < samples_per_axis; ++sx)
			{
				const auto px = x + sample_offset(sx);

				for (const auto& seg : segments)
				{
					if (seg.distance_sq(px, py) <= radius_sq)
					{
						++covered;
						break;
					}
				}
			}
		}

		return static_cast<float>(covered) / sample_count;
	}

	// A row of a stroke from left to right: whole pixels painted in runs, the rest blended by their coverage.
	template <typename Coverage>
	void stroke_row(const render::software_canvas& canvas, const span_painter& whole, const int left, const int right,
	                const int y, const core::color c, Coverage&& coverage)
	{
		auto run = -1;

		for (auto x = left; x < right; ++x)
		{
			const auto covered = coverage(x);

			if (covered >= 1.0f)
			{
				if (run < 0) run = x;
				continue;
			}

			if (run >= 0)
			{
				whole(run, x, y);
				run = -1;
			}

			if (covered > 0.0f)
			{
				render::blend_over(canvas.pixel(x, y), c, covered, canvas._opaque);
			}
		}

		if (run >= 0) whole(run, right, y);
	}
}

void render::software_canvas::draw_line(const core::pointd a, const core::pointd b, const core::color c,
                                        const double width) const
{
	if (!(width > 0.0) || c.a <= 0.0f) return;

	const auto radius = width * 0.5;
	const core::recti bounds(static_cast<int>(std::floor(std::min(a.X, b.X) - radius - 1.0)),
	                         static_cast<int>(std::floor(std::min(a.Y, b.Y) - radius - 1.0)),
	                         static_cast<int>(std::ceil(std::max(a.X, b.X) + radius + 1.0)),
	                         static_cast<int>(std::ceil(std::max(a.Y, b.Y) + radius + 1.0)));
	const auto r = clamp_to_clip(bounds);
	if (r.is_empty()) return;

	const span_painter whole(*this, c);
	const std::array<prepared_segment, 1> segment{prepared_segment::make(a, b)};

	for (auto y = r.top; y < r.bottom; ++y)
	{
		// Only the pixels the stroke reaches on this row are sampled, not the whole box a diagonal spans.
		int left = 0;
		int right = 0;
		if (!stroke_reach(a, b, radius, y, left, right)) continue;
		left = std::max(left, r.left);
		right = std::min(right, r.right);
		if (left >= right) continue;

		stroke_row(*this, whole, left, right, y, c,
		           [&](const int x) { return stroke_coverage(x, y, radius, segment); });
	}
}

void render::software_canvas::draw_polyline(const std::span<const core::pointd> points, const core::color c,
                                            const double width) const
{
	if (points.size() < 2 || !(width > 0.0) || c.a <= 0.0f) return;

	const auto radius = width * 0.5;
	auto min_x = points.front().X;
	auto min_y = points.front().Y;
	auto max_x = min_x;
	auto max_y = min_y;
	for (const auto point : points)
	{
		min_x = std::min(min_x, point.X);
		min_y = std::min(min_y, point.Y);
		max_x = std::max(max_x, point.X);
		max_y = std::max(max_y, point.Y);
	}

	const core::recti bounds(static_cast<int>(std::floor(min_x - radius - 1.0)),
	                         static_cast<int>(std::floor(min_y - radius - 1.0)),
	                         static_cast<int>(std::ceil(max_x + radius + 1.0)),
	                         static_cast<int>(std::ceil(max_y + radius + 1.0)));
	const auto r = clamp_to_clip(bounds);
	if (r.is_empty()) return;

	// Each segment by the first row its stroke can reach, so a row asks only the segments near it.
	struct segment
	{
		size_t index;
		int top;
		int bottom;
		prepared_segment geom;
	};

	thread_local std::vector<segment> segments;
	thread_local std::vector<size_t> active;
	segments.clear();
	active.clear();

	for (size_t i = 1; i < points.size(); ++i)
	{
		const auto a = points[i - 1];
		const auto b = points[i];
		if (!std::isfinite(a.X) || !std::isfinite(a.Y) || !std::isfinite(b.X) || !std::isfinite(b.Y)) continue;

		// A superset of the rows stroke_reach answers true for.
		const auto top = std::floor(std::min(a.Y, b.Y) - radius - 1.0) - 1.0;
		const auto bottom = std::ceil(std::max(a.Y, b.Y) + radius) + 2.0;
		if (bottom <= r.top || top >= r.bottom) continue;
		segments.push_back({i, static_cast<int>(std::max(top, static_cast<double>(r.top))),
		                    static_cast<int>(std::min(bottom, static_cast<double>(r.bottom))),
		                    prepared_segment::make(a, b)});
	}

	std::ranges::sort(segments, {}, &segment::top);

	const span_painter whole(*this, c);
	// Per row: the segments that reach it with the pixels they reach, and the merged runs of those pixels.
	struct reach
	{
		prepared_segment geom;
		int left;
		int right;
	};
	thread_local std::vector<reach> reaching;
	thread_local std::vector<std::pair<int, int>> spans;
	thread_local std::vector<prepared_segment> near;
	size_t next = 0;

	for (auto y = r.top; y < r.bottom; ++y)
	{
		while (next < segments.size() && segments[next].top <= y) active.push_back(next++);
		std::erase_if(active, [&](const size_t s) { return segments[s].bottom <= y; });

		reaching.clear();
		spans.clear();
		for (const auto s : active)
		{
			const auto i = segments[s].index;
			int left = 0;
			int right = 0;
			if (!stroke_reach(points[i - 1], points[i], radius, y, left, right)) continue;
			left = std::max(left, r.left);
			right = std::min(right, r.right);
			if (left >= right) continue;
			reaching.push_back({segments[s].geom, left, right});
			spans.emplace_back(left, right);
		}
		if (spans.empty()) continue;
		std::ranges::sort(spans);

		for (size_t s = 0; s < spans.size();)
		{
			const auto left = spans[s].first;
			auto right = spans[s].second;
			for (++s; s < spans.size() && spans[s].first <= right; ++s) right = std::max(right, spans[s].second);

			stroke_row(*this, whole, left, right, y, c, [&](const int x)
			{
				// Only a segment whose reach takes in this pixel can come within the radius of its samples.
				near.clear();
				for (const auto& candidate : reaching)
					if (x >= candidate.left && x < candidate.right) near.push_back(candidate.geom);
				return stroke_coverage(x, y, radius, near);
			});
		}
	}
}

void render::software_canvas::fill_ellipse(const core::recti bounds, const core::color c) const
{
	if (bounds.is_empty() || c.a <= 0.0f) return;

	const auto rx = bounds.width() * 0.5;
	const auto ry = bounds.height() * 0.5;
	if (rx <= 0.0 || ry <= 0.0) return;

	const auto cx = (bounds.left + bounds.right) * 0.5;
	const auto cy = (bounds.top + bounds.bottom) * 0.5;
	const auto r = clamp_to_clip(bounds);
	if (r.is_empty()) return;

	const span_painter whole(*this, c);
	const auto edge_pixel = [&](const int x, const int y)
	{
		auto covered = 0;
		for (auto sy = 0; sy < samples_per_axis; ++sy)
		{
			for (auto sx = 0; sx < samples_per_axis; ++sx)
			{
				const auto px = (x + sample_offset(sx) - cx) / rx;
				const auto py = (y + sample_offset(sy) - cy) / ry;
				if (px * px + py * py <= 1.0) ++covered;
			}
		}
		if (covered > 0) blend_over(pixel(x, y), c, static_cast<float>(covered) / sample_count, _opaque);
	};

	for (auto y = r.top; y < r.bottom; ++y)
	{
		// Pixels no sample row reaches are passed over; between them, those all four rows' widest reach contains
		// with every sample are whole, and the rest are sampled.
		const auto reach = ellipse_half_width(rx, cy, ry, y, true);
		if (reach < 0.0) continue;

		const auto first = std::max(r.left, static_cast<int>(std::floor(cx - reach)) - 2);
		const auto last = std::min(r.right, static_cast<int>(std::ceil(cx + reach)) + 2);
		const auto inner = ellipse_half_width(rx, cy, ry, y, false) - decision_margin;
		auto whole_left = last;
		auto whole_right = last;

		if (inner > 0.0)
		{
			whole_left = std::clamp(static_cast<int>(std::ceil(cx - inner - sample_offset(0))), first, last);
			whole_right = std::clamp(static_cast<int>(std::floor(cx + inner - sample_offset(samples_per_axis - 1))) + 1,
			                         whole_left, last);
		}

		for (auto x = first; x < whole_left; ++x) edge_pixel(x, y);
		whole(whole_left, whole_right, y);
		for (auto x = whole_right; x < last; ++x) edge_pixel(x, y);
	}
}

void render::software_canvas::draw_ellipse(const core::recti bounds, const core::color c, const double width) const
{
	if (bounds.is_empty() || !(width > 0.0) || c.a <= 0.0f) return;

	const auto rx = bounds.width() * 0.5;
	const auto ry = bounds.height() * 0.5;
	if (rx <= 0.0 || ry <= 0.0) return;
	if (width >= std::min(rx, ry))
	{
		fill_ellipse(bounds, c);
		return;
	}

	const auto cx = (bounds.left + bounds.right) * 0.5;
	const auto cy = (bounds.top + bounds.bottom) * 0.5;
	const auto r = clamp_to_clip(bounds);
	if (r.is_empty()) return;
	const auto inner_rx = rx - width;
	const auto inner_ry = ry - width;

	const auto ring_pixel = [&](const int x, const int y)
	{
		auto covered = 0;
		for (auto sy = 0; sy < samples_per_axis; ++sy)
		{
			for (auto sx = 0; sx < samples_per_axis; ++sx)
			{
				const auto px = x + sample_offset(sx);
				const auto py = y + sample_offset(sy);
				const auto ox = (px - cx) / rx;
				const auto oy = (py - cy) / ry;
				const auto outer = ox * ox + oy * oy;
				const auto ix = (px - cx) / inner_rx;
				const auto iy = (py - cy) / inner_ry;
				const auto inner = ix * ix + iy * iy;
				if (outer <= 1.0 && inner >= 1.0) ++covered;
			}
		}
		if (covered > 0) blend_over(pixel(x, y), c, static_cast<float>(covered) / sample_count, _opaque);
	};

	for (auto y = r.top; y < r.bottom; ++y)
	{
		const auto reach = ellipse_half_width(rx, cy, ry, y, true);
		if (reach < 0.0) continue;

		const auto first = std::max(r.left, static_cast<int>(std::floor(cx - reach)) - 2);
		const auto last = std::min(r.right, static_cast<int>(std::ceil(cx + reach)) + 2);

		// Pixels whose every sample lies inside the inner ellipse are not in the ring.
		const auto hole = ellipse_half_width(inner_rx, cy, inner_ry, y, false) - decision_margin;
		auto hole_left = last;
		auto hole_right = last;

		if (hole > 0.0)
		{
			hole_left = std::clamp(static_cast<int>(std::ceil(cx - hole - sample_offset(0))), first, last);
			hole_right = std::clamp(static_cast<int>(std::floor(cx + hole - sample_offset(samples_per_axis - 1))) + 1,
			                        hole_left, last);
		}

		for (auto x = first; x < hole_left; ++x) ring_pixel(x, y);
		for (auto x = hole_right; x < last; ++x) ring_pixel(x, y);
	}
}

void render::software_canvas::blend_glyph(const int px, const int py, const uint8_t* coverage, const core::sizei extent,
                                          const core::color clr) const
{
	if (!coverage || extent.cx < 1 || extent.cy < 1) return;

	const core::recti glyph_bounds(px, py, px + extent.cx, py + extent.cy);
	const auto r = clamp_to_clip(glyph_bounds);
	if (r.is_empty()) return;

	if (_opaque)
	{
		const auto solid = raster::make_solid(clr.r, clr.g, clr.b, clr.a);
		if (solid.alpha == 0) return;

		kernels().blend_mask_rect(pixel(r.left, r.top), _stride,
		                          coverage + static_cast<ptrdiff_t>(r.top - py) * extent.cx + (r.left - px), extent.cx,
		                          r.width(), r.height(), solid);
		return;
	}

	for (auto y = r.top; y < r.bottom; ++y)
	{
		const auto* src = coverage + static_cast<ptrdiff_t>(y - py) * extent.cx + (r.left - px);
		auto* p = pixel(r.left, y);

		for (auto x = r.left; x < r.right; ++x, p += 4, ++src)
		{
			const auto a = *src;
			if (a) blend_over(p, clr, a / 255.0f, false);
		}
	}
}

void render::software_canvas::copy_rows(const uint8_t* src_row, const size_t src_stride, const core::recti r,
                                        const float alpha, const bool has_alpha) const
{
	const bool opaque_write = _opaque && !has_alpha && alpha >= 0.999f;
	const auto a = raster::to_alpha(alpha);

	for (auto y = r.top; y < r.bottom; ++y, src_row += src_stride)
	{
		auto* p = pixel(r.left, y);

		if (opaque_write)
		{
			memcpy(p, src_row, static_cast<size_t>(r.width()) * 4);
		}
		else if (_opaque)
		{
			if (a > 0)
				kernels().blend_image(row_of(p), reinterpret_cast<const uint32_t*>(src_row), r.width(), a, has_alpha);
		}
		else
		{
			const auto* s = src_row;
			for (auto x = r.left; x < r.right; ++x, p += 4, s += 4)
			{
				const auto pixel_alpha = (has_alpha ? s[3] / 255.0f : 1.0f) * alpha;
				blend_over_bgra(p, s[0], s[1], s[2], pixel_alpha, false);
			}
		}
	}
}

void render::software_canvas::blit_surface(const core::surface& src, const core::recti src_rect,
                                           const core::recti dst_rect, const float alpha, const texture_sampler sampler,
                                           const bool has_alpha) const
{
	const auto r = clamp_to_clip(dst_rect);
	if (r.is_empty() || dst_rect.width() <= 0 || dst_rect.height() <= 0) return;

	const auto* src_pixels = src.pixels();
	const auto src_stride = static_cast<int>(src.stride());
	const auto src_w = static_cast<int>(src.width());
	const auto src_h = static_cast<int>(src.height());
	if (!src_pixels || src_w <= 0 || src_h <= 0) return;

	// At the source's own size and inside it every sampler lands on texel centres, so each pixel is its texel.
	if (src_rect.extent() == dst_rect.extent() && src_rect.left >= 0 && src_rect.top >= 0 && src_rect.right <= src_w &&
	    src_rect.bottom <= src_h)
	{
		const auto* first = src_pixels + static_cast<ptrdiff_t>(r.top - dst_rect.top + src_rect.top) * src_stride +
		                    static_cast<ptrdiff_t>(r.left - dst_rect.left + src_rect.left) * 4;
		copy_rows(first, static_cast<size_t>(src_stride), r, alpha, has_alpha);
		return;
	}

	const auto scale_x = static_cast<double>(src_rect.width()) / dst_rect.width();
	const auto scale_y = static_cast<double>(src_rect.height()) / dst_rect.height();
	// Opaque source into an opaque canvas: skip Porter-Duff and write the sample.
	const bool opaque_write = _opaque && !has_alpha && alpha >= 0.999f;
	const auto taps = tap_count(sampler);
	const auto width = r.width();
	auto& s = scratch();

	// The destination -> source map is affine, so every row shares the same column footprint, each column's from its
	// own position so a clipped blit samples what the whole one does. Reuse the table across bands of the same image.
	if (s.tap_r_left != r.left || s.tap_width != width || s.tap_dst_left != dst_rect.left ||
	    s.tap_dst_w != dst_rect.width() || s.tap_src_left != src_rect.left || s.tap_src_w_rect != src_rect.width() ||
	    s.tap_src_w != src_w || s.tap_count_cached != taps)
	{
		s.col_offsets.resize(static_cast<size_t>(width) * taps);
		s.col_weights.resize(static_cast<size_t>(width) * taps);
		for (auto i = 0; i < width; ++i)
		{
			const auto sx = (r.left + i - dst_rect.left + 0.5) * scale_x + src_rect.left - 0.5;
			build_taps(sx, src_w, 4, taps, s.col_offsets.data() + static_cast<size_t>(i) * taps,
			           s.col_weights.data() + static_cast<size_t>(i) * taps);
		}
		s.tap_r_left = r.left;
		s.tap_width = width;
		s.tap_dst_left = dst_rect.left;
		s.tap_dst_w = dst_rect.width();
		s.tap_src_left = src_rect.left;
		s.tap_src_w_rect = src_rect.width();
		s.tap_src_w = src_w;
		s.tap_count_cached = taps;
	}

	if (!opaque_write)
	{
		s.pixels.resize(static_cast<size_t>(width));
		s.alphas.resize(static_cast<size_t>(width));
	}

	const auto& k = kernels();
	const auto a = raster::to_alpha(alpha);
	int row_offsets[4]{};
	float row_weights[4]{};

	// What a row of samples becomes: written, blended by the kernels, or blended a pixel at a time.
	const auto finish = [&](uint8_t* const p, const uint32_t* const samples, const uint16_t* const alphas)
	{
		if (_opaque)
		{
			k.blend_pixels(row_of(p), samples, alphas, width);
			return;
		}

		for (auto i = 0; i < width; ++i)
		{
			const auto v = samples[i];
			blend_over_bgra(p + static_cast<ptrdiff_t>(i) * 4, static_cast<int>(v & 0xff),
			                static_cast<int>(v >> 8 & 0xff), static_cast<int>(v >> 16 & 0xff),
			                static_cast<float>(alphas[i]) / static_cast<float>(alpha_one), false);
		}
	};

	if (taps == 1)
	{
		auto previous_offset = -1;

		for (auto y = r.top; y < r.bottom; ++y)
		{
			const auto sy = (y - dst_rect.top + 0.5) * scale_y + src_rect.top - 0.5;
			build_taps(sy, src_h, src_stride, 1, row_offsets, row_weights);
			const auto* const row = src_pixels + row_offsets[0];
			auto* const p = pixel(r.left, y);

			if (opaque_write)
			{
				// Enlarged, successive rows often sample one source row: the row above is that row already.
				if (row_offsets[0] == previous_offset) memcpy(p, pixel(r.left, y - 1), static_cast<size_t>(width) * 4);
				else
				{
					auto* const out = row_of(p);
					for (auto i = 0; i < width; ++i) out[i] = load_pixel(row + s.col_offsets[i]) | 0xff000000u;
				}

				previous_offset = row_offsets[0];
				continue;
			}

			for (auto i = 0; i < width; ++i) s.pixels[i] = load_pixel(row + s.col_offsets[i]);

			if (_opaque)
			{
				if (a > 0) k.blend_image(row_of(p), s.pixels.data(), width, a, has_alpha);
				continue;
			}

			for (auto i = 0; i < width; ++i)
			{
				const auto v = s.pixels[i];
				const auto pixel_alpha = (has_alpha ? static_cast<float>(v >> 24) / 255.0f : 1.0f) * alpha;
				blend_over_bgra(p + static_cast<ptrdiff_t>(i) * 4, static_cast<int>(v & 0xff),
				                static_cast<int>(v >> 8 & 0xff), static_cast<int>(v >> 16 & 0xff), pixel_alpha, false);
			}
		}

		return;
	}

	filtered_rows rows(s.filtered, taps, width);
	const float* filtered[4]{};
	const auto scale = has_alpha ? alpha * static_cast<float>(alpha_one) / 255.0f
	                             : alpha * static_cast<float>(alpha_one);

	for (auto y = r.top; y < r.bottom; ++y)
	{
		const auto sy = (y - dst_rect.top + 0.5) * scale_y + src_rect.top - 0.5;
		build_taps(sy, src_h, src_stride, taps, row_offsets, row_weights);
		rows.find(row_offsets, taps, filtered, [&](float* const out, const int offset)
		{ k.filter_row(out, src_pixels + offset, s.col_offsets.data(), s.col_weights.data(), taps, width); });

		auto* const p = pixel(r.left, y);

		if (opaque_write)
		{
			k.filter_column(row_of(p), nullptr, filtered, row_weights, taps, width, 0.0f, false);
			continue;
		}

		k.filter_column(s.pixels.data(), s.alphas.data(), filtered, row_weights, taps, width, scale, has_alpha);
		finish(p, s.pixels.data(), s.alphas.data());
	}
}

void render::software_canvas::blit_copy(const core::surface& src, const core::recti dst_rect, const float alpha,
                                        const bool has_alpha) const
{
	const auto r = clamp_to_clip(dst_rect);
	if (r.is_empty()) return;

	const auto* src_pixels = src.pixels();
	if (!src_pixels) return;

	const auto src_stride = src.stride();
	const auto* first = src_pixels + static_cast<ptrdiff_t>(r.top - dst_rect.top) * static_cast<ptrdiff_t>(src_stride) +
	                    static_cast<ptrdiff_t>(r.left - dst_rect.left) * 4;
	copy_rows(first, src_stride, r, alpha, has_alpha);
}

void render::software_canvas::blit_quad(const core::surface& src, const core::recti src_rect, const core::quadd& q,
                                        const float alpha, const texture_sampler sampler, const bool has_alpha,
                                        const texture_transform* transform) const
{
	const auto r = clamp_to_clip(q.bounding_rect_i());
	if (r.is_empty()) return;

	const auto wide = core::is_wide(src.format());
	const auto* src_pixels = src.pixels();
	const auto src_stride = static_cast<int>(src.stride());
	const auto src_w = static_cast<int>(src.width());
	const auto src_h = static_cast<int>(src.height());
	if (!src_pixels || src_w <= 0 || src_h <= 0) return;

	const auto o = q[0];
	const auto ex = q[1] - q[0]; // dest vector for the source width
	const auto ey = q[3] - q[0]; // dest vector for the source height
	const auto det = ex.X * ey.Y - ex.Y * ey.X;
	if (std::abs(det) < 1e-9) return;
	const auto inv_det = 1.0 / det;

	const auto src_fw = static_cast<double>(src_rect.width());
	const auto src_fh = static_cast<double>(src_rect.height());
	// Opaque source into an opaque canvas: skip Porter-Duff and write the sample.
	const bool opaque_write = _opaque && !has_alpha && alpha >= 0.999f;

	for (auto y = r.top; y < r.bottom; ++y)
	{
		auto* p = pixel(r.left, y);

		for (auto x = r.left; x < r.right; ++x, p += 4)
		{
			const auto dx = (x + 0.5) - o.X;
			const auto dy = (y + 0.5) - o.Y;

			auto u = (dx * ey.Y - dy * ey.X) * inv_det;
			auto v = (ex.X * dy - ex.Y * dx) * inv_det;

			if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) continue;

			if (transform && transform->has_perspective)
			{
				const auto normalized_x = u - 0.5;
				const auto normalized_y = v - 0.5;
				const auto denominator = 1.0 + transform->perspective_horizontal * normalized_x +
				                         transform->perspective_vertical * normalized_y;
				if (denominator <= 0.0) continue;
				u = 0.5 + normalized_x / denominator;
				v = 0.5 + normalized_y / denominator;
				if (u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) continue;
			}

			const auto sx = src_rect.left + u * src_fw - 0.5;
			const auto sy = src_rect.top + v * src_fh - 0.5;

			int sb;
			int sg;
			int sr;
			int sample_a;

			if (wide)
			{
				// Graded from the sixteen-bit sample, so an edit's curve has the source's precision
				// to work with and is rounded to a byte once, at the end.
				const auto sampled = sample_wide(src_pixels, src_stride, src_w, src_h, sx, sy, sampler);
				auto red = sampled.r;
				auto green = sampled.g;
				auto blue = sampled.b;

				if (transform && transform->has_color_changes)
				{
					render::grade_color(red, green, blue, transform->curve.data(), texture_transform::curve_len,
					                    transform->saturation, transform->vibrance, transform->red_gain,
					                    transform->green_gain, transform->blue_gain);
				}

				sr = core::round(std::clamp(red, 0.0f, 1.0f) * 255.0f);
				sg = core::round(std::clamp(green, 0.0f, 1.0f) * 255.0f);
				sb = core::round(std::clamp(blue, 0.0f, 1.0f) * 255.0f);
				sample_a = core::round(std::clamp(sampled.a, 0.0f, 1.0f) * 255.0f);
			}
			else
			{
				const auto sampled = sample(src_pixels, src_stride, src_w, src_h, sx, sy, sampler);
				sb = sampled.b;
				sg = sampled.g;
				sr = sampled.r;
				sample_a = sampled.a;

				if (transform && transform->has_color_changes)
				{
					auto red = sr / 255.0f;
					auto green = sg / 255.0f;
					auto blue = sb / 255.0f;
					render::grade_color(red, green, blue, transform->curve.data(), texture_transform::curve_len,
					                    transform->saturation, transform->vibrance, transform->red_gain,
					                    transform->green_gain, transform->blue_gain);
					sr = core::round(std::clamp(red, 0.0f, 1.0f) * 255.0f);
					sg = core::round(std::clamp(green, 0.0f, 1.0f) * 255.0f);
					sb = core::round(std::clamp(blue, 0.0f, 1.0f) * 255.0f);
				}
			}

			if (opaque_write)
			{
				p[0] = static_cast<uint8_t>(sb);
				p[1] = static_cast<uint8_t>(sg);
				p[2] = static_cast<uint8_t>(sr);
				p[3] = 255;
			}
			else
			{
				const auto a = (has_alpha ? sample_a / 255.0f : 1.0f) * alpha;
				blend_over_bgra(p, sb, sg, sr, a, _opaque);
			}
		}
	}
}

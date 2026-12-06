// This file is part of libdesktop, a C++23 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Image colour grading, tone curves, and GPU/CPU texture transform parameters.

#pragma once

#include "libdesktop/core.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace render
{
	struct texture_transform;

	// The colour grade one pixel takes, on the gamma-encoded RGB it is stored as, each channel 0 to 1: white
	// balance gains that keep a neutral's luma; the tone curve on BT.709 luma - sRGB's own primaries - with
	// every channel scaled by the same ratio, so a change of tone leaves saturation alone; saturation and
	// vibrance about that luma, vibrance weighted to the least saturated colours and away from skin; and last
	// a fit into the cube that desaturates towards the luma rather than clipping a channel, which keeps hue
	// and lightness. The curve holds the tone at i / (curve_len - 1) and is read between entries.
	// color_adjust::apply and the software renderer share this; texture_transform.hlsli repeats it.
	template <typename T>
	void grade_color(T& r, T& g, T& b, const T* const curve, const int curve_len, const T saturation, const T vibrance,
	                 const T red_gain, const T green_gain, const T blue_gain) noexcept
	{
		r *= red_gain;
		g *= green_gain;
		b *= blue_gain;

		const auto y = T(0.2126) * r + T(0.7152) * g + T(0.0722) * b;
		const auto position = std::clamp(y, T(0), T(1)) * static_cast<T>(curve_len - 1);
		const auto index = std::min(static_cast<int>(position), curve_len - 2);
		const auto luma = curve[index] + (curve[index + 1] - curve[index]) * (position - static_cast<T>(index));

		if (y > T(1e-6))
		{
			const auto ratio = luma / y;
			r *= ratio;
			g *= ratio;
			b *= ratio;
		}
		else
		{
			r += luma - y;
			g += luma - y;
			b += luma - y;
		}

		auto factor = saturation;

		if (vibrance != T(0))
		{
			const auto high = std::max(r, std::max(g, b));
			const auto low = std::min(r, std::min(g, b));
			const auto chroma = high > T(1e-6) ? std::clamp((high - low) / high, T(0), T(1)) : T(0);
			// The hue on the opponent axes, red at 0, against skin's at 25 degrees, wrapped to a half turn. A grey
			// has no hue - nor chroma for the factor to scale - and atan2(0, 0) is undefined on a GPU.
			constexpr auto skin_hue = T(0.43633231);
			constexpr auto skin_width = T(0.31415927);
			constexpr auto turn = T(6.28318531);
			auto from_skin = std::atan2(T(0.8660254) * (g - b), r - T(0.5) * (g + b)) - skin_hue;
			from_skin -= turn * std::round(from_skin / turn);
			const auto skin = chroma > T(0) ? std::exp(-(from_skin * from_skin) / (skin_width * skin_width)) : T(0);
			factor *= T(1) + vibrance * (T(1) - chroma) * (T(1) - chroma) * (T(1) - T(0.7) * skin);
		}

		r = luma + (r - luma) * factor;
		g = luma + (g - luma) * factor;
		b = luma + (b - luma) * factor;

		if (luma >= T(1))
		{
			r = g = b = T(1);
			return;
		}

		if (luma <= T(0))
		{
			r = g = b = T(0);
			return;
		}

		auto fit = T(1);

		for (const auto c : {r, g, b})
		{
			if (c > T(1)) fit = std::min(fit, (T(1) - luma) / (c - luma));
			else if (c < T(0)) fit = std::min(fit, luma / (luma - c));
		}

		r = luma + (r - luma) * fit;
		g = luma + (g - luma) * fit;
		b = luma + (b - luma) * fit;
	}

	class color_adjust
	{
	public:
		static constexpr int curve_len = 0x1000;

		color_adjust() noexcept;

		// Each control from -1 to 1, 0 leaving the picture alone; values past that range are held to it.
		void color_params(double vibrance, double saturation, double darks, double midtones, double lights,
		                  double contrast, double brightness, double temperature = 0, double tint = 0);
		// Rows of the source's own format, a byte or sixteen bits a channel, written to dst with the fourth
		// channel unchanged. False for a planar source, and when the token stopped it part-way, which leaves
		// the rows it never reached holding whatever the destination allocation came with. A cancelled
		// result is not a picture.
		bool apply(const core::const_surface_ptr& src, uint8_t* dst, size_t dst_stride,
		           const core::cancel_token& token) const;
		void populate_texture_transform(texture_transform& transform) const;
		// The tone curve at x, 0 to 1, as apply reads it.
		double tone(double x) const noexcept;

	private:
		std::array<double, curve_len> _curve{};
		double _saturation = 1;
		double _vibrance = 0;
		double _red_gain = 1;
		double _green_gain = 1;
		double _blue_gain = 1;
	};

	struct texture_transform
	{
		static constexpr int curve_len = 0x100;

		// The tone curve at i / (curve_len - 1), read between entries as grade_color reads it.
		std::array<float, curve_len> curve{};
		float perspective_horizontal = 0;
		float perspective_vertical = 0;
		float saturation = 1;
		float vibrance = 0;
		float red_gain = 1;
		float green_gain = 1;
		float blue_gain = 1;
		bool has_perspective = false;
		bool has_color_changes = false;

		texture_transform()
		{
			for (auto index = 0; index < curve_len; ++index)
			{
				curve[index] = index / static_cast<float>(curve_len - 1);
			}
		}

		// Lets a backend reuse the transform it already uploaded instead of re-staging the curve.
		bool operator==(const texture_transform&) const = default;

		bool has_changes() const { return has_perspective || has_color_changes; }
	};
}

// This file is part of libdesktop, a C++23 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Shape paints (solid colour, linear and radial gradients) and polygon stroke/fill style.

#pragma once

#include "libdesktop/core.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <variant>

namespace render
{
	struct solid_paint
	{
		core::color color{};
		bool operator==(const solid_paint&) const = default;
	};

	struct linear_gradient
	{
		core::pointd start{};
		core::pointd end{};
		core::color start_color{};
		core::color end_color{};
		bool operator==(const linear_gradient&) const = default;
	};

	struct radial_gradient
	{
		core::pointd centre{};
		double radius = 0.0;
		core::color centre_color{};
		core::color edge_color{};
		bool operator==(const radial_gradient&) const = default;
	};

	// What fills a shape: one colour, or a gradient between two - along the line from start to end, or out
	// from centre to radius. A gradient holds its end colours beyond its ends, one with no length
	// is its end colour throughout, and colours mix premultiplied, so one fading to transparent keeps its hue.
	// Points are the context's pixels, as the shape's are.
	struct paint
	{
		using value_type = std::variant<solid_paint, linear_gradient, radial_gradient>;
		value_type value{solid_paint{}};

		paint() = default;
		paint(const core::color c) : value(solid_paint{c}) {}
		paint(const solid_paint p) : value(p) {}
		paint(const linear_gradient g) : value(g) {}
		paint(const radial_gradient g) : value(g) {}

		static paint solid(const core::color c) { return paint(solid_paint{c}); }

		static paint linear(const core::pointd from, const core::color from_color, const core::pointd to,
		                    const core::color to_color)
		{
			return paint(linear_gradient{from, to, from_color, to_color});
		}

		static paint radial(const core::pointd centre, const double r, const core::color centre_color,
		                    const core::color edge_color)
		{
			return paint(radial_gradient{centre, r, centre_color, edge_color});
		}

		template <class... Visitors> decltype(auto) visit(Visitors&&... visitors) const
		{
			return std::visit(core::overloaded{std::forward<Visitors>(visitors)...}, value);
		}

		[[nodiscard]] bool is_solid() const noexcept { return std::holds_alternative<solid_paint>(value); }
		[[nodiscard]] bool is_linear() const noexcept { return std::holds_alternative<linear_gradient>(value); }
		[[nodiscard]] bool is_radial() const noexcept { return std::holds_alternative<radial_gradient>(value); }

		[[nodiscard]] std::optional<core::color> solid_color() const noexcept
		{
			if (const auto* s = std::get_if<solid_paint>(&value)) return s->color;
			return std::nullopt;
		}

		[[nodiscard]] core::color primary_color() const noexcept
		{
			return visit([](const solid_paint& s) { return s.color; }, [](const linear_gradient& g)
			{ return g.start_color; }, [](const radial_gradient& g) { return g.centre_color; });
		}

		[[nodiscard]] paint offset(const double dx, const double dy) const noexcept
		{
			return visit([](const solid_paint& s) { return paint(s); },
			             [dx, dy](linear_gradient g)
			{
				g.start = g.start.offset(dx, dy);
				g.end = g.end.offset(dx, dy);
				return paint(g);
			}, [dx, dy](radial_gradient g)
			{
				g.centre = g.centre.offset(dx, dy);
				return paint(g);
			});
		}

		bool is_visible() const noexcept
		{
			return visit([](const solid_paint& s) { return s.color.a > 0.0f; }, [](const linear_gradient& g) {
				return g.start_color.a > 0.0f || g.end_color.a > 0.0f;
			}, [](const radial_gradient& g) { return g.centre_color.a > 0.0f || g.edge_color.a > 0.0f; });
		}

		// How far along the gradient a point is: 0 at start/centre, 1 at end or radius, and past them beyond.
		double position(const core::pointd p) const noexcept
		{
			return visit([](const solid_paint&) { return 0.0; }, [p](const linear_gradient& g)
			{
				const auto along = g.end - g.start;
				const auto length_sq = along.dot(along);
				return length_sq > 1e-12 ? (p - g.start).dot(along) / length_sq : 1.0;
			}, [p](const radial_gradient& g) { return g.radius > 1e-6 ? (p - g.centre).dist({}) / g.radius : 1.0; });
		}

		// The colour at a gradient position, held to its ends and mixed premultiplied.
		core::color at(const double position) const noexcept
		{
			const auto blend = [position](const core::color from, const core::color to) noexcept -> core::color
			{
				const auto t = static_cast<float>(std::clamp(position, 0.0, 1.0));
				const auto a = from.a + (to.a - from.a) * t;
				if (a <= 0.0f) return {from.r, from.g, from.b, 0.0f};
				const auto mix = [&](const float f, const float b)
				{
					return (f * from.a + (b * to.a - f * from.a) * t) / a;
				};
				return {mix(from.r, to.r), mix(from.g, to.g), mix(from.b, to.b), a};
			};

			return visit([](const solid_paint& s) { return s.color; }, [&blend](const linear_gradient& g) {
				return blend(g.start_color, g.end_color);
			}, [&blend](const radial_gradient& g) { return blend(g.centre_color, g.edge_color); });
		}
	};

	// How a polygon is drawn: its fill, then a border centred on its outline - half inside, half outside -
	// mitred at its corners, or bevelled where a mitre would reach past four times the border's half width.
	struct polygon_style
	{
		paint fill{};
		core::color border{};
		double border_width = 0.0;
		// Anti-aliased edges. Crisp ones fill exactly the pixels whose centres are inside, so polygons that
		// share an edge meet with neither gap nor overlap, as a mesh of them needs.
		bool smooth = true;

		bool has_border() const { return border.a > 0.0f && border_width > 0.0; }
	};
}

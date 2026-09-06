// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026 Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the SDL window code works out without opening a display or a window: the generated window-icon format
// decoded, and the display a rectangle is placed on.

#include "window_internal.h"
#include "test.h"

#include <array>

namespace
{
	void should_decode_window_icon_alpha()
	{
		std::array<uint8_t, 130> data{};
		const auto write = [&data](const size_t offset, const uint32_t value)
		{
			for (auto i = 0u; i < 4; ++i) data[offset + i] = static_cast<uint8_t>(value >> (i * 8));
		};
		data[0] = 'B';
		data[1] = 'M';
		write(2, static_cast<uint32_t>(data.size()));
		write(10, 122);
		write(14, 108);
		write(18, 2);
		write(22, 0xffffffffu);
		data[26] = 1;
		data[28] = 32;
		write(30, 3);
		write(34, 8);
		write(54, 0x00ff0000);
		write(58, 0x0000ff00);
		write(62, 0x000000ff);
		write(66, 0xff000000);
		write(70, 0x73524742);
		write(122, 0x80112233);

		auto* const icon = platform::sdl_detail::load_window_icon(data);
		assert_equal(true, icon != nullptr, "V4 window icon decoded");
		if (!icon) return;
		const core::scope_exit destroy([icon] { SDL_DestroySurface(icon); });
		assert_equal(2, icon->w, "window icon width");
		assert_equal(1, icon->h, "top-down window icon height");
		uint8_t r = 0, g = 0, b = 0, a = 0;
		assert_equal(true, SDL_ReadSurfacePixel(icon, 0, 0, &r, &g, &b, &a), "read the icon pixel");
		assert_equal(0x11, static_cast<int>(r), "icon red channel");
		assert_equal(0x22, static_cast<int>(g), "icon green channel");
		assert_equal(0x33, static_cast<int>(b), "icon blue channel");
		assert_equal(0x80, static_cast<int>(a), "icon alpha channel");
		assert_equal(true, SDL_ReadSurfacePixel(icon, 1, 0, &r, &g, &b, &a), "read transparent pixel");
		assert_equal(0, static_cast<int>(a), "transparent icon padding");
	}

	void should_reject_malformed_window_icons()
	{
		assert_equal(true, platform::sdl_detail::load_window_icon({}) == nullptr, "missing icon is optional");
		const std::array<uint8_t, 4> truncated{'B', 'M', 0, 0};
		assert_equal(true, platform::sdl_detail::load_window_icon(truncated) == nullptr, "truncated BMP rejected");
		const std::array<uint8_t, 8> png{0x89, 'P', 'N', 'G', 13, 10, 26, 10};
		assert_equal(true, platform::sdl_detail::load_window_icon(png) == nullptr, "wrong icon format rejected");
	}

	// A rectangle of physical pixels is on the display it overlaps most, in that display's own scale, and on the first
	// where it overlaps none.
	void should_place_a_rectangle_on_the_display_it_overlaps_most()
	{
		using platform::sdl_detail::display_geometry;
		const std::vector<display_geometry> displays{{1, {0, 0, 1000, 800}, {0, 0, 1000, 760}, 1.0f},
		                                             {2, {1000, 0, 800, 600}, {1000, 0, 800, 560}, 2.0f}};
		const auto at = [&displays](const core::recti physical) -> uint32_t
		{
			const auto* const display = platform::sdl_detail::display_at(physical, displays);
			return display ? display->id : 0;
		};
		assert_equal(1u, at({100, 100, 900, 700}), "a rectangle within the first is on it");
		// The second, 800 by 600 at twice the scale, spans 2000 to 3600 physical pixels across.
		assert_equal(2u, at({2100, 100, 2500, 500}), "one within the second's physical pixels is on that");
		assert_equal(2u, at({900, 0, 2500, 500}), "one across both is on the one it overlaps most");
		assert_equal(1u, at({-500, -500, -100, -100}), "one on neither is on the first");
		assert_equal(1u, at({}), "as is an empty one");
		assert_equal(true, platform::sdl_detail::display_at({0, 0, 10, 10}, {}) == nullptr,
		             "and without displays, none");
	}

	// Mixed-DPI displays (such as a 2x Retina laptop beside a 1x external monitor) pack cleanly without overlapping
	// physical rectangles, and points round-trip accurately between SDL logical points and physical pixels.
	void should_pack_mixed_dpi_displays_without_overlap()
	{
		using platform::sdl_detail::display_geometry;
		std::vector<display_geometry> displays{
			{1, {0, 0, 1440, 900}, {0, 25, 1440, 875}, 2.0f},
			{2, {1440, 0, 1920, 1080}, {1440, 0, 1920, 1040}, 1.0f},
		};
		platform::sdl_detail::layout_physical_displays(displays);

		assert_equal(true, displays[0].physical_bounds == core::recti(0, 0, 2880, 1800),
		             "Retina primary spans its physical pixel size at the origin");
		assert_equal(true, displays[1].physical_bounds == core::recti(2880, 0, 4800, 1080),
		             "adjacent 1x monitor sits immediately right of the Retina display without overlapping");
		assert_equal(true, displays[0].physical_bounds.intersection(displays[1].physical_bounds).is_empty(),
		             "physical display rectangles never overlap");

		const auto p1 = platform::sdl_detail::sdl_point_to_physical(100.0f, 50.0f, displays);
		assert_equal(true, p1 == core::pointi(200, 100), "Retina logical point scales by 2x");
		const auto p2 = platform::sdl_detail::sdl_point_to_physical(1540.0f, 80.0f, displays);
		assert_equal(true, p2 == core::pointi(2980, 80), "external monitor logical point maps into packed physical");

		float scale = 0.0f;
		const auto back1 = platform::sdl_detail::physical_point_to_sdl(p1, displays, scale);
		assert_equal(true, back1 == core::pointi(100, 50) && scale == 2.0f, "Retina point round-trips with 2x scale");
		const auto back2 = platform::sdl_detail::physical_point_to_sdl(p2, displays, scale);
		assert_equal(true, back2 == core::pointi(1540, 80) && scale == 1.0f,
		             "external monitor point round-trips with 1x scale");
	}
}

void register_window_icon_tests(test_registry& tests)
{
	tests.add("Should decode embedded window icon alpha", should_decode_window_icon_alpha);
	tests.add("Should reject malformed embedded window icons", should_reject_malformed_window_icons);
	tests.add("Should place a rectangle on the display it overlaps most",
	          should_place_a_rectangle_on_the_display_it_overlaps_most);
	tests.add("Should pack mixed-DPI displays without overlap", should_pack_mixed_dpi_displays_without_overlap);
}

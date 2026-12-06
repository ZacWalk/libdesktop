// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Element styles, logical padding, and flexbox item/container layout descriptors.

#pragma once

#include "libdesktop/core.h"

namespace ui
{
	enum class element_style : uint32_t
	{
		none = 0,
		// Resolving a different width does not change the measured height.
		fixed_measure_height = 1 << 0,
		// An animation keyed on this element is active; ~element() stops it deterministically.
		animating = 1 << 1,
		checked = 1 << 16,

		visible = 1 << 17,
		can_invoke = 1 << 18,
		has_tooltip = 1 << 19,

		hover = 1 << 20,
		tracking = 1 << 21,
		selected = 1 << 22,
		error = 1 << 23,
		highlight = 1 << 24,

		important = 1 << 25,
		info = 1 << 26,
		background = 1 << 27,
		dark_background = 1 << 28,
		shaded_background = 1 << 29,
		// Takes no input, and neither does anything it holds: a control under it draws dimmed.
		disabled = 1 << 30,
	};

	constexpr element_style operator|(const element_style a, const element_style b)
	{
		return static_cast<element_style>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
	}

	constexpr element_style operator&(const element_style a, const element_style b)
	{
		return static_cast<element_style>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
	}

	constexpr element_style operator^(const element_style a, const element_style b)
	{
		return static_cast<element_style>(static_cast<uint32_t>(a) ^ static_cast<uint32_t>(b));
	}

	constexpr element_style operator~(const element_style a)
	{
		return static_cast<element_style>(~static_cast<uint32_t>(a));
	}

	constexpr bool operator&&(const element_style a, const element_style b)
	{
		return (static_cast<uint32_t>(a) & static_cast<uint32_t>(b)) != 0;
	}

	constexpr element_style& operator|=(element_style& a, const element_style b)
	{
		a = a | b;
		return a;
	}

	constexpr element_style& operator&=(element_style& a, const element_style b)
	{
		a = a & b;
		return a;
	}

	constexpr element_style& operator^=(element_style& a, const element_style b)
	{
		a = a ^ b;
		return a;
	}

	struct element_padding
	{
		int16_t cx = 0;
		int16_t cy = 0;

		void operator()(const int16_t xy) { cx = cy = xy; }

		void operator()(const int16_t x, const int16_t y)
		{
			cx = x;
			cy = y;
		}

		operator core::sizei() const { return {cx, cy}; }

		core::sizei operator*(const double d) const noexcept { return {core::round(cx * d), core::round(cy * d)}; }
	};

	enum class flex_direction : uint8_t
	{
		row,
		column
	};

	enum class flex_wrap : uint8_t
	{
		no_wrap,
		wrap
	};

	enum class flex_justify : uint8_t
	{
		start,
		center,
		end,
		space_between
	};

	enum class flex_align : uint8_t
	{
		automatic,
		start,
		center,
		end,
		stretch
	};

	struct flex_item_layout
	{
		// All lengths are logical units; calc_flex_layout applies the measure-context scale once.
		float grow = 0.0f;
		float shrink = 0.0f;
		int basis = -1;
		core::sizei min_size{};
		core::sizei max_size{INT_MAX, INT_MAX};
		flex_align align_self = flex_align::automatic;
		bool main_start_auto : 1 = false;
		bool break_before : 1 = false;
		bool break_after : 1 = false;
		bool keep_with_next : 1 = false;
		bool center_line : 1 = false;
	};

	struct flex_container_layout
	{
		// Gap and padding use the same logical-unit contract as item basis/min/max sizes.
		flex_direction direction = flex_direction::row;
		flex_wrap wrap = flex_wrap::wrap;
		flex_justify justify = flex_justify::start;
		flex_align align_items = flex_align::center;
		core::sizei gap{};
		core::sizei padding{};
	};

	constexpr flex_item_layout operator|(flex_item_layout left, const flex_item_layout& right)
	{
		left.grow = std::max(left.grow, right.grow);
		left.shrink = std::max(left.shrink, right.shrink);
		if (right.basis >= 0) left.basis = right.basis;
		left.min_size.cx = std::max(left.min_size.cx, right.min_size.cx);
		left.min_size.cy = std::max(left.min_size.cy, right.min_size.cy);
		left.max_size.cx = std::min(left.max_size.cx, right.max_size.cx);
		left.max_size.cy = std::min(left.max_size.cy, right.max_size.cy);
		if (right.align_self != flex_align::automatic) left.align_self = right.align_self;
		left.main_start_auto |= right.main_start_auto;
		left.break_before |= right.break_before;
		left.break_after |= right.break_after;
		left.keep_with_next |= right.keep_with_next;
		left.center_line |= right.center_line;
		return left;
	}

	namespace flex_item
	{
		inline constexpr auto grow = []
		{
			flex_item_layout result;
			result.grow = 1.0f;
			return result;
		}();
		inline constexpr auto shrink = []
		{
			flex_item_layout result;
			result.shrink = 1.0f;
			return result;
		}();
		// A media pane yields space to the controls beside it, but never below a height at which the
		// image or video stops being recognisable.
		inline constexpr auto media = []
		{
			flex_item_layout result;
			result.shrink = 1.0f;
			result.min_size.cy = 64;
			return result;
		}();
		inline constexpr auto stretch = []
		{
			flex_item_layout result;
			result.align_self = flex_align::stretch;
			return result;
		}();
		inline constexpr auto center = []
		{
			flex_item_layout result;
			result.align_self = flex_align::center;
			result.center_line = true;
			return result;
		}();
		inline constexpr auto right_justified = []
		{
			flex_item_layout result;
			result.main_start_auto = true;
			return result;
		}();
		inline constexpr auto line_break = []
		{
			flex_item_layout result;
			result.break_after = true;
			return result;
		}();
		inline constexpr auto no_break = []
		{
			flex_item_layout result;
			result.keep_with_next = true;
			return result;
		}();
		inline constexpr auto new_line = []
		{
			flex_item_layout result;
			result.break_before = true;
			return result;
		}();
	}

	struct element_options
	{
		element_style style = element_style::none;
		flex_item_layout flex;

		constexpr element_options() = default;

		constexpr element_options(const element_style style_in) : style(style_in) {}

		constexpr element_options(const flex_item_layout& flex_in) : flex(flex_in) {}
	};

	constexpr element_options operator|(element_options left, const element_options& right)
	{
		left.style |= right.style;
		left.flex = left.flex | right.flex;
		return left;
	}

	constexpr element_options operator|(const element_style left, const flex_item_layout& right)
	{
		return element_options(left) | element_options(right);
	}

	constexpr element_options operator|(const flex_item_layout& left, const element_style right)
	{
		return element_options(left) | element_options(right);
	}

	constexpr element_options operator|(const element_options& left, const element_style right)
	{
		return left | element_options(right);
	}

	constexpr element_options operator|(const element_style left, const element_options& right)
	{
		return element_options(left) | right;
	}

	constexpr element_options operator|(const element_options& left, const flex_item_layout& right)
	{
		return left | element_options(right);
	}

	constexpr element_options operator|(const flex_item_layout& left, const element_options& right)
	{
		return element_options(left) | right;
	}

}

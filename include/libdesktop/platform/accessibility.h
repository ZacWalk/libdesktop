// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Portable accessibility model exposed by UI frames to native assistive technologies
// (Windows UI Automation, and an OS-neutral seam on other platforms).

#pragma once

#include "libdesktop/core.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace platform
{
	enum class a11y_role : uint8_t
	{
		window,
		pane,
		button,
		checkbox,
		radio_button,
		edit,
		slider,
		combo_box,
		tab_item,
		text,
		link,
		progress_bar,
		list,
		list_item,
		toolbar,
		menu_bar,
		menu_item,
	};

	// One semantic node exposed to assistive technology, with coordinates in desktop screen pixels.
	struct a11y_node
	{
		int32_t id = 0;
		a11y_role role = a11y_role::pane;
		std::string name;
		std::string value;
		core::recti screen_bounds;
		bool enabled = true;
		bool focusable = false;
		bool focused = false;
		bool checkable = false;
		bool checked = false;
		bool has_value = false;
		bool read_only = false;
		bool has_range = false;
		double range_value = 0.0;
		double range_min = 0.0;
		double range_max = 100.0;
	};

	// Non-virtual accessibility callbacks bound by a UI frame and attached to its native platform::window via
	// set_accessibility_provider(). All callbacks are invoked on the UI thread.
	struct accessibility_provider
	{
		// Current accessible nodes in Tab / reading order.
		std::function<std::vector<a11y_node>()> nodes;
		// Runtime id of the focused node, or 0 when focus is on the window itself.
		std::function<int32_t()> focused_id;
		// Runtime id of the node at screen_point, or 0 for the window itself.
		std::function<int32_t(core::pointi screen_point)> hit_test;

		// Standard assistive-technology actions by runtime id.
		std::function<bool(int32_t id)> invoke;
		std::function<bool(int32_t id)> set_focus;
		std::function<bool(int32_t id, std::string_view value)> set_value;
		std::function<bool(int32_t id, double value)> set_range_value;

		std::vector<a11y_node> accessibility_nodes() const { return nodes ? nodes() : std::vector<a11y_node>{}; }
		int32_t accessibility_focused_id() const { return focused_id ? focused_id() : 0; }
		int32_t accessibility_hit_test(const core::pointi screen_point) const
		{
			return hit_test ? hit_test(screen_point) : 0;
		}
		bool accessibility_invoke(const int32_t id) const { return invoke && invoke(id); }
		bool accessibility_set_focus(const int32_t id) const { return set_focus && set_focus(id); }
		bool accessibility_set_value(const int32_t id, const std::string_view value) const
		{
			return set_value && set_value(id, value);
		}
		bool accessibility_set_range_value(const int32_t id, const double value) const
		{
			return set_range_value && set_range_value(id, value);
		}
	};
}

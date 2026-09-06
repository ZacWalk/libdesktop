// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Semantic accessibility tree built directly from the UI element tree (shared with agent inspection and
// backing native assistive technologies such as Windows UI Automation).

#pragma once

#include "libdesktop/platform/accessibility.h"
#include "libdesktop/ui/controls.h"

namespace ui
{
	// Collects semantic accessibility nodes from a frame_host's element tree (in Tab/reading order, with bounds in
	// desktop screen pixels) and dispatches assistive-technology actions back to the live elements and controls.
	class accessibility_tree final
	{
	public:
		// Collects nodes for host inside frame (mapping client coordinates via frame.client_to_screen).
		static std::vector<platform::a11y_node> collect(const frame& owner_frame, frame_host& host);

		// Returns the runtime id of the focused control inside owner_frame/host, or 0 if none.
		static int32_t focused_id(const frame& owner_frame, frame_host& host);

		// Returns the runtime id of the topmost accessible node containing screen_point, or 0 if none.
		static int32_t hit_test(const frame& owner_frame, frame_host& host, core::pointi screen_point);

		// Dispatches assistive-technology actions onto the element/control identified by id.
		static bool invoke(const frame& owner_frame, frame_host& host, int32_t id);
		static bool set_focus(const frame& owner_frame, frame_host& host, int32_t id);
		static bool set_value(const frame& owner_frame, frame_host& host, int32_t id, std::string_view value);
		static bool set_range_value(const frame& owner_frame, frame_host& host, int32_t id, double value);
	};
}

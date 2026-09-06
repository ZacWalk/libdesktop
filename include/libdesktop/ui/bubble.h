// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The drawn bubble: screen-space placement and popup factory.

#pragma once

#include <functional>

#include "libdesktop/ui/frame.h"

namespace ui
{
	// Where a bubble with content of content_extent goes beside anchor, in screen pixels: above it - or
	// to its left when horizontal - and on the other side when the work area leaves no room. The bounds
	// take the shadow and the padding around the content; focus is the point the bubble's arrow aims at.
	// x_focus is relative to the anchor's left edge, or -1 to use its centre.
	struct bubble_placement
	{
		core::recti bounds;
		core::pointi focus;
	};

	bubble_placement place_bubble(core::sizei content_extent, core::recti anchor, int x_focus, bool horizontal,
	                              core::recti work);

	// Custom popup/metrics/work-area hooks for creating a drawn bubble without a live window frame (e.g. unit tests).
	struct bubble_ops
	{
		std::function<frame_ptr(frame_host&)> create_popup;
		std::function<render::measure_context*(frame&)> measure;
		std::function<core::recti(core::recti)> work_area;
	};

	// A bubble the module draws in a layered popup of its own, the same on every platform: placed beside
	// what it points at, with its arrow and shadow, faded in and out where animations run.
	// owner is the frame that makes it, by id: the bubble can outlast it, and shows nothing then.
	bubble_window_ptr create_drawn_bubble(frame_id owner);
	bubble_window_ptr create_drawn_bubble(bubble_ops ops);
}

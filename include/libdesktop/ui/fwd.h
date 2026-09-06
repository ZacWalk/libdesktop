// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The application's icon_index, forward declarations, and shared UI pointer aliases.

#pragma once

#include "libdesktop/render.h"

// The code points of the application's icon font: the type is the UI's, its values the application's, and a
// value-initialized one is none.
enum class icon_index;

namespace ui
{
	class app;
	class bubble_frame;
	class button;
	class control;
	class element;
	class element_host;
	class edit;
	class command;
	class toolbar;
	class slider_control;
	class date_time_control;
	class frame_host;
	class frame;
	class window_frame;
	class dialog_frame;
	class pane;

	// What names an element for as long as the process runs - never reused - so what keeps one to find it again, a
	// gesture's target or the control with the focus, learns when it has gone.
	using element_id = uint64_t;
	// What names a frame - a window, a dialog, a popup, a pane - for as long as the process runs: what keeps one to
	// reach it again, as a focus snapshot does, looks it up with find_frame and finds nothing once it has gone.
	using frame_id = uint32_t;

	using bubble_window_ptr = std::unique_ptr<bubble_frame>;
	using button_ptr = std::unique_ptr<button>;
	using control_ptr = std::unique_ptr<control>;
	using element_ptr = std::unique_ptr<element>;
	using edit_ptr = std::unique_ptr<edit>;
	using command_ptr = std::shared_ptr<command>;
	using toolbar_ptr = std::unique_ptr<toolbar>;
	using slider_control_ptr = std::unique_ptr<slider_control>;
	using date_time_control_ptr = std::unique_ptr<date_time_control>;
	using frame_ptr = std::unique_ptr<frame>;
	using window_frame_ptr = std::unique_ptr<window_frame>;
	using dialog_frame_ptr = std::unique_ptr<dialog_frame>;
}

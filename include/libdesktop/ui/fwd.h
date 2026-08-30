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
	class edit;
	class command;
	class toolbar;
	class slider_control;
	class date_time_control;
	class frame_host;
	class frame;
	class window_frame;
	class dialog_frame;

	using app_ptr = std::shared_ptr<app>;
	using weak_app_ptr = std::weak_ptr<app>;
	using bubble_window_ptr = std::shared_ptr<bubble_frame>;
	using button_ptr = std::shared_ptr<button>;
	using control_ptr = std::shared_ptr<control>;
	using element_ptr = std::shared_ptr<element>;
	using edit_ptr = std::shared_ptr<edit>;
	using command_ptr = std::shared_ptr<command>;
	using toolbar_ptr = std::shared_ptr<toolbar>;
	using slider_control_ptr = std::shared_ptr<slider_control>;
	using date_time_control_ptr = std::shared_ptr<date_time_control>;
	using frame_host_weak_ptr = std::weak_ptr<frame_host>;
	using frame_ptr = std::shared_ptr<frame>;
	using window_frame_ptr = std::shared_ptr<window_frame>;
	using dialog_frame_ptr = std::shared_ptr<dialog_frame>;
	using frame_weak_ptr = std::weak_ptr<frame>;
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Internal Windows UI Automation bridge between win_window (WM_GETOBJECT) and platform::accessibility_provider.

#pragma once

#include "libdesktop/platform/accessibility.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace platform::win_detail
{
	struct uia_window_bridge;

	// Handles WM_GETOBJECT for UiaRootObjectId; returns the LRESULT from UiaReturnRawElementProvider, or 0 if not handled.
	LRESULT handle_uia_get_object(HWND hwnd, WPARAM wparam, LPARAM lparam, accessibility_provider* provider,
	                              uia_window_bridge*& bridge);

	// Detaches and disconnects any live UIA provider before the window or accessibility_provider is destroyed.
	void detach_uia_bridge(uia_window_bridge*& bridge);
}

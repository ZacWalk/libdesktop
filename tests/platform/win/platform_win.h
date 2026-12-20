// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the Windows suites share: a window's HWND, a message sent to its procedure as the system would, a point
// as a message's lparam - and the Windows answers to what the shared suites ask of the system. C17.

#ifndef PLATFORM_WIN_H
#define PLATFORM_WIN_H

#include "platform_tests.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

HWND pt_hwnd_of(uint64_t key);
LRESULT pt_send(uint64_t key, UINT message, WPARAM wparam, LPARAM lparam);
LPARAM pt_point_lparam(ld_point at);
/* The window's frame on the screen. */
RECT pt_frame_of(HWND hwnd);

#endif

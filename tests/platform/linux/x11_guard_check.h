// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The platform smoke's check that an X server's refusal of a message to a window that has gone does not end
// the process, as Xlib's default handler would.

#pragma once

#include "libdesktop/platform.h"

#include <memory>

// Whether an X server answers, and so whether the check can run.
bool x11_server_reachable();

// The application that makes the check, in the event loop the platform runs.
std::unique_ptr<platform::app> make_x11_guard_check();

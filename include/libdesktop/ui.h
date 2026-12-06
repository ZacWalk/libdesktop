// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: ui's umbrella; rendering, window-layer vocabulary and application UI interfaces.

#pragma once

#include "libdesktop/render.h"

namespace ui
{
	using namespace std::literals;
}
#include "libdesktop/ui/fwd.h"
#include "libdesktop/ui/style.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/events.h"
#include "libdesktop/ui/frame.h"
#include "libdesktop/ui/app.h"

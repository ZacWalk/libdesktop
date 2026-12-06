// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the library's own fades ask of the animations ui::animate runs, beyond the public calls.

#pragma once

#include "libdesktop/core.h"

#include <functional>

namespace ui::detail
{
	// The step running for owner, for a fade of the library's own to retarget in place; null where none runs. Empty
	// while that step itself runs.
	std::function<bool()>* running_animation(const void* owner);
	// Stops every step pred answers true for.
	void stop_animations_where(core::function_ref<bool(std::function<bool()>& step)> pred);
}

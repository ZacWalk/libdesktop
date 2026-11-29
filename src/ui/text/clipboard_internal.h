// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: The system's clipboard as the text_clipboard a view falls back on where it was given none (clipboard.cpp).

#pragma once

#include "libdesktop/ui/text/clipboard.h"

namespace ui::detail
{
	// platform::set_clipboard and platform::clipboard_text.
	text_clipboard& system_clipboard();
}

// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: Adapter from the UI clipboard seam to platform text clipboard services.

#include "libdesktop/ui/text/clipboard.h"
#include "libdesktop/platform/clipboard.h"

namespace ui
{
	text_clipboard& text_clipboard::system()
	{
		static text_clipboard clipboard(nullptr, [](void*, const std::string_view value)
		{ return platform::set_clipboard(value); }, [](void*) { return platform::clipboard_text(); });
		return clipboard;
	}
}

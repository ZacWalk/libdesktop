// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the text code both backends share (text.cpp) asks of each backend's system: Windows answers in
// win/text_encoding.cpp, POSIX in posix/services.cpp.

#pragma once

#include "libdesktop/platform.h"

namespace platform::detail
{
	// Text in a code page other than UTF-8 and UTF-16 made UTF-8 by the system's converter; the bytes as they are where
	// it has none for the code page, or they do not convert.
	std::string transcode_code_page(std::string_view bytes, uint32_t codepage);
}

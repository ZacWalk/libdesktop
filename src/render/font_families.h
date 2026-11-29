// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the portable font-family queries ask of the platform's text engine. Each backend answers
// both; the portable code reads family lists, recognises the generic families and keeps the answers.

#pragma once

#include <string>
#include <string_view>

namespace render::detail
{
	// The name to draw an installed family with, given a name it answers to; empty when no installed family does.
	std::string installed_font_family(std::string_view family);

	// The installed family the platform draws a generic family in, named in lower case as CSS names it ("serif",
	// "sans-serif"); empty when the system has no face for it.
	std::string generic_font_family(std::string_view generic);
}

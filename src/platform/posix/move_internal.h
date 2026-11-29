// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the POSIX backend's moves share between translation units: the rename that never replaces and the hard
// link that stands in for it, each as the move test seams in platform/linux.h allow (platform.cpp), for a move by
// name and a move by token (files.cpp) alike.

#pragma once

namespace platform::posix_detail
{
	// Each name within a folder held by a descriptor, or AT_FDCWD: 0, or -1 with errno, as sys::rename_no_replace and
	// linkat answer.
	int rename_no_replace(int from_folder, const char* from, int to_folder, const char* to);
	int link_no_replace(int from_folder, const char* from, int to_folder, const char* to);
}

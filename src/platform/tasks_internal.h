// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the event loops tell the workers of tasks.h (workers.cpp): that the process is closing, so their
// threads take no more work.

#pragma once

namespace platform::detail
{
	// The process is closing: every worker, serial executor and worker thread stops taking work. Called where
	// is_closing() is set.
	void process_closing();
}

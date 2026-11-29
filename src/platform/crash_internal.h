// This file is part of libdesktop, a C++20 platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: What the platform code shared by both backends asks of the crash reporter's: the stack a thread keeps for
// the handler, and the end of the log, which a report carries. Linux's are in linux/crash.cpp, and Windows, which
// reports in process, has none to keep.

#pragma once

#include "libdesktop/platform.h"

namespace platform::detail
{
	// Gives the calling thread a stack of its own for the crash handler, for as long as the thread lives, so a stack
	// overflow is reported as well as any other fault. A thread libdesktop starts calls it first thing; a thread of
	// the application's has the same from holding a thread_init. Nothing before a reporter is installed, and nothing
	// where the thread already has a stack set aside by someone else.
	void use_crash_stack();

	// Keeps the end of what the log has been given, where the handler can read it without the log's lock, since the
	// file's own buffer is lost with the process. Called with the log's lock held, so it must be quick.
	void keep_log_tail(std::string_view text);
}

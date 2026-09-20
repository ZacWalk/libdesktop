// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: whether the machine has a way out, on Windows: WinINet's connected-state answer, which the system keeps and
// answers at once.

#include "web_internal.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <wininet.h>

bool web_backend_is_online(void)
{
	DWORD flags = 0;
	return InternetGetConnectedState(&flags, 0) != FALSE;
}

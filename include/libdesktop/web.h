// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: web, the umbrella of libdesktop's web client in C: the synchronous client (web/client.h), the asynchronous
// session (web/async.h), the sending of crash reports (web/crash.h) and verified downloads (web/download.h). It needs
// base and sys, and the system's own
// network: WinHTTP on Windows, libcurl elsewhere. A program may include only the header it needs, each of which
// compiles alone as C and as C++.

#ifndef LIBDESKTOP_WEB_H
#define LIBDESKTOP_WEB_H

#include "libdesktop/web/async.h"
#include "libdesktop/web/client.h"
#include "libdesktop/web/crash.h"
#include "libdesktop/web/download.h"

#endif

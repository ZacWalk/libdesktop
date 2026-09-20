// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the umbrella of platform, the window system at the top of libdesktop's layers (docs/platform.md): the
// application and its loop, posted work, windows and their input, the clipboard, drags, file dialogs, the shell's
// taskbar, tray and spell checker, the system's theme and screens, audio, the system's image codecs, the packed results
// these hand out, and the agent's transport. Written once over Win32 or SDL, it wires base, sys, text, draw and ui.
// backend.h, which a backend implements, is not here. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_H
#define LIBDESKTOP_PLATFORM_H

#include "libdesktop/platform/agent.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/audio.h"
#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/data.h"
#include "libdesktop/platform/dialogs.h"
#include "libdesktop/platform/drag.h"
#include "libdesktop/platform/image.h"
#include "libdesktop/platform/input.h"
#include "libdesktop/platform/post.h"
#include "libdesktop/platform/shell.h"
#include "libdesktop/platform/system.h"
#include "libdesktop/platform/window.h"

#endif

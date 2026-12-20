// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: ui, the views layer of libdesktop (docs/ui.md): windows' slots, views and their definitions, controls,
// events, bindings and templates, commands and menus, popups, dialogs, transitions, the semantic snapshot and the
// agent's tools. It is pure C17 over base, text and draw: it makes no system call, includes neither sys nor platform,
// and allocates nothing - its memory is the application's view blocks and bindings, and the window block platform gives
// it. This header includes every ui header; each also compiles alone, as C and as C++.

#ifndef LIBDESKTOP_UI_H
#define LIBDESKTOP_UI_H

#include "libdesktop/ui/types.h"
#include "libdesktop/ui/theme.h"
#include "libdesktop/ui/def.h"
#include "libdesktop/ui/event.h"
#include "libdesktop/ui/bind.h"
#include "libdesktop/ui/command.h"
#include "libdesktop/ui/messages.h"
#include "libdesktop/ui/host.h"
#include "libdesktop/ui/window.h"
#include "libdesktop/ui/controls.h"
#include "libdesktop/ui/snapshot.h"
#include "libdesktop/ui/agent.h"

#endif

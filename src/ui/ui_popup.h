// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#ifndef LIBDESKTOP_UI_POPUP_H
#define LIBDESKTOP_UI_POPUP_H

#include "libdesktop/ui/window.h"

typedef enum ui_dialog_hit
{
	UI_DIALOG_HIT_INACTIVE = 0, /* not an available drawn dialog; no native hit */
	UI_DIALOG_HIT_CLIENT,
	UI_DIALOG_HIT_BACKGROUND /* marked, inert client area; the system may move the window */
} ui_dialog_hit;

/* Hits a popup in the owner's UI at a pixel of that surface, without running layout or calling the view. */
ui_dialog_hit ui_window_dialog_hit(const ui_window* w, uint32_t surface, ld_point pixel);

/* ui_window_tick for a window nothing of which can be seen: its timers run and its animations are carried forward, but
   an animation asks for no wake of its own. True when one is still moving, so the window is owed a tick once seen. */
bool ui_window_tick_hidden(ui_window* w, double now);

#endif

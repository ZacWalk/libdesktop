// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

#ifndef LIBDESKTOP_UI_FRAME_H
#define LIBDESKTOP_UI_FRAME_H

#include "libdesktop/ui/window.h"

/* Like ui_window_frame, but record drawable layers whole even when the UI has not changed. */
bool ui_window_record_frame(ui_window* w, dd_arena* frame, ui_frame* out, bool redraw_all);

uint64_t ui_core_hash_span(uint64_t seed, const draw_list* list, draw_span span);

#endif

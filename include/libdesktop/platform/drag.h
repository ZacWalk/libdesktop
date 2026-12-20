// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: dragging between windows and programs. What is dropped on a window that accepts drops reaches the window's
// ui where it lands, as one packed list; what the application drags out is offered to the system, and how it ended
// reaches the window's ui as input. Nothing waits for the user. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_DRAG_H
#define LIBDESKTOP_PLATFORM_DRAG_H

#include "libdesktop/platform/clipboard.h"
#include "libdesktop/platform/data.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* What a drag may do with what it carries, as bits. */
enum
{
	PF_DROP_COPY = 1u << 0,
	PF_DROP_MOVE = 1u << 1,
	PF_DROP_LINK = 1u << 2
};

/* While a drag from outside is over a window opened with PF_WINDOW_ACCEPTS_DROPS, the window's ui hears it come, move
   and go, with the effects it may have (ui_input.effects): those the source allows - all three where the system does
   not say, as SDL's do not - or, where the keys held ask for one the source allows, that one alone: Shift a move, Ctrl
   a copy, Ctrl and Shift a link. The ui says which of them a drop where it is would do (UI_Q_DROP,
   ui_window_drop_effect), and the pointer shows it where the system lets the platform say it, as Windows does; SDL's
   systems are told nothing, and its drags carry nothing the ui can see until they are dropped. A drop is made a
   pf_paths_block - its kind what was dropped - from the run's allocator, and handed to the window's ui with the point
   it landed at: the view under it hears the paths, valid for the call, the platform gives the block back after, and the
   source is told what the ui says the drop did. */

/* Starts dragging out of window, from the press that is down in it: files, text or a picture offered to whatever it is
   dropped on, with the PF_DROP_* the source allows (0: copy). It returns at once; the pointer is the system's until the
   drag ends, and how it ended reaches the window's ui as UI_IN_DRAG_DONE, its value the PF_DROP_* bit performed - the
   same bits as UI_EFFECT_* - or 0 for a drag that was cancelled or dropped nowhere that took it. ui_host.drag_out is
   this. DD_UNSUPPORTED where the platform cannot drag out (pf_capabilities), DD_INVALID_ARGUMENT for no data,
   DD_NOT_FOUND for a window not open, DD_EXISTS while a drag is going. */
dd_status pf_drag_start(uint64_t window, const pf_clip_data* data, uint32_t effects);

#ifdef __cplusplus
}
#endif

#endif

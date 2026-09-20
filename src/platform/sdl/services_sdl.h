// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what the SDL services share among their files, and the seams their tests drive: the check a path that a
// clipboard or a drop names must pass, the PNG check the picture formats wait on, the stand-in a test puts in place of
// the desktop's file dialogs, and the SDL stream an audio output queues into. Internal to the backend; C17.

#ifndef LIBDESKTOP_PLATFORM_SDL_SERVICES_H
#define LIBDESKTOP_PLATFORM_SDL_SERVICES_H

#include "sdl_internal.h"

#include <stdbool.h>
#include <stddef.h>

/* The path a clipboard, a drop or a dialog names, as the file lists keep it: trailing separators but a root's are
   dropped, and the rest must be absolute, with no NUL, no backslash (core reads that as a separator) and no empty part,
   which core would spell differently. False where it is not one; out is set where it is. */
bool sdl_path_from_native(dd_string path, dd_string* out);

/* Whether this SDL writes and reads PNG, which a picture needs both of. Probed once. */
bool sdl_png_available(void);

/* The outcomes of a stand-in for the desktop's file dialogs. */
enum
{
	SDL_TEST_DIALOG_NONE = 0, /* no stand-in: the dialogs are the desktop's */
	SDL_TEST_DIALOG_CHOSEN,   /* answers with the paths given, under the filter given */
	SDL_TEST_DIALOG_CANCELLED,
	SDL_TEST_DIALOG_REFUSED /* the desktop will not show one: pf_file_dialog_show answers DD_UNSUPPORTED */
};

/* Puts a stand-in in place of the desktop's file dialogs. A dialog shown while it is set is answered as the outcome
   says, at once, and handed over by the loop's next pass, as the desktop's answer is. SDL_TEST_DIALOG_NONE takes it
   away. The paths are copied here. */
void sdl_test_dialog_stand_in(int outcome, dd_view_string paths, int filter);

/* The SDL stream an output queues into, for a test to read back what was queued; null for any other output. */
SDL_AudioStream* sdl_test_audio_stream(const pf_audio_output* output);

#endif

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the words ui shows - key names in shortcut text and the built-in edit commands' labels - which an
// application may translate and install process-wide. C17 that also compiles as C++.

#ifndef LIBDESKTOP_UI_MESSAGES_H
#define LIBDESKTOP_UI_MESSAGES_H

#include "libdesktop/base.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* The words ui shows, in English by default. An application fills its own copy from its catalog (leaving any
   untranslated field empty to keep English) and installs it with ui_messages_install; the struct must outlive any
   use. */
typedef struct ui_messages
{
	dd_string keyboard_alt;
	dd_string keyboard_meta;
	dd_string keyboard_backspace;
	dd_string keyboard_control;
	dd_string keyboard_del;
	dd_string keyboard_down;
	dd_string keyboard_end;
	dd_string keyboard_enter;
	dd_string keyboard_escape;
	dd_string keyboard_f1;
	dd_string keyboard_f2;
	dd_string keyboard_f3;
	dd_string keyboard_f4;
	dd_string keyboard_f5;
	dd_string keyboard_f6;
	dd_string keyboard_f7;
	dd_string keyboard_f8;
	dd_string keyboard_f9;
	dd_string keyboard_f10;
	dd_string keyboard_f11;
	dd_string keyboard_f12;
	dd_string keyboard_home;
	dd_string keyboard_insert;
	dd_string keyboard_left;
	dd_string keyboard_next;
	dd_string keyboard_oem_4;
	dd_string keyboard_oem_6;
	dd_string keyboard_oem_minus;
	dd_string keyboard_oem_plus;
	dd_string keyboard_prior;
	dd_string keyboard_right;
	dd_string keyboard_shift;
	dd_string keyboard_space;
	dd_string keyboard_tab;
	dd_string keyboard_up;
	dd_string menu_undo;
	dd_string menu_cut;
	dd_string menu_copy;
	dd_string menu_paste;
	dd_string menu_delete;
	dd_string menu_select_all;
} ui_messages;

/* Installs a process-wide message set; m must outlive any use. NULL restores the static English set. */
void ui_messages_install(const ui_messages* m);

/* Returns the installed message set, or the static English set when none is installed. */
const ui_messages* ui_messages_text(void);

#ifdef __cplusplus
}
#endif

#endif

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what an application shows of itself outside its windows - its taskbar button's progress and attention, a
// tray icon with its balloons - whether the machine may sleep while it works, and the system's spell checker. What the
// user does to the tray is posted to the view the application names. Every call is for the loop's thread. C17 that also
// compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_SHELL_H
#define LIBDESKTOP_PLATFORM_SHELL_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

struct ui_view;

/* ---- The taskbar ------------------------------------------------------------------------------------------------- */

typedef enum pf_progress
{
	PF_PROGRESS_NONE = 0,
	PF_PROGRESS_INDETERMINATE, /* working, with no way to say how far */
	PF_PROGRESS_NORMAL,        /* done of total */
	PF_PROGRESS_ERROR,
	PF_PROGRESS_PAUSED
} pf_progress;

/* Shows progress on window's taskbar button, where the platform has one (PF_CAP_TASKBAR_PROGRESS). done is held to
   total. PF_PROGRESS_NONE takes it away. A window not open is DD_NOT_FOUND, a platform without it DD_UNSUPPORTED. */
dd_status pf_taskbar_progress(uint64_t window, pf_progress state, uint64_t done, uint64_t total);

/* Asks for the user's attention to window without taking the keyboard: its taskbar button flashes until it is
   activated; false clears it. */
dd_status pf_window_attention(uint64_t window, bool attention);

/* ---- The tray ---------------------------------------------------------------------------------------------------- */

/* What the user did to the tray icon, as the payload of what is posted to the tray's view: a uint32_t pf_tray_event,
   then, for PF_TRAY_MENU, the screen point as two int32_t, x then y, and a uint32_t 1 where the keyboard asked. */
typedef enum pf_tray_event
{
	PF_TRAY_ACTIVATE = 1, /* a click */
	PF_TRAY_MENU,         /* the context menu was asked for: the application shows its own menu there */
	PF_TRAY_BALLOON       /* the balloon was clicked */
} pf_tray_event;

/* A tray icon (PF_CAP_TRAY). */
typedef struct pf_tray_desc
{
	dd_image_view icon; /* BGRA8, copied; the icon is square, at the size the system shows it */
	dd_string tooltip;  /* copied */
	/* Where what the user does goes: posted to view under token (pf_post), with the generation the view had when it set
	   the icon. A null view hears nothing. */
	struct ui_view* view;
	uint64_t token;
	uint64_t generation;
} pf_tray_desc;

/* Puts the icon on the tray, or changes the one there to desc. */
dd_status pf_tray_set(const pf_tray_desc* desc);
/* Takes it off. */
dd_status pf_tray_remove(void);

typedef enum pf_balloon_kind
{
	PF_BALLOON_INFO = 0,
	PF_BALLOON_WARNING,
	PF_BALLOON_ERROR
} pf_balloon_kind;

/* A notification beside the icon. DD_NOT_FOUND where no icon is on the tray. */
dd_status pf_tray_balloon(dd_string title, dd_string text, pf_balloon_kind kind);

/* ---- The machine ------------------------------------------------------------------------------------------------- */

/* Keeps the machine and its screen awake while the application works - a slide show, a movie - or lets them sleep
   again. */
dd_status pf_keep_awake(bool awake);

/* ---- Spelling ---------------------------------------------------------------------------------------------------- */

/* The system's spell checker for one language (PF_CAP_SPELLING). A handle is the platform's, the same one for the same
   language, valid until pf_end; zero is none. */
typedef struct pf_spell
{
	uintptr_t native;
} pf_spell;

enum
{
	/* The most suggestions a word is offered. */
	PF_SPELL_SUGGESTIONS = 8
};

/* The checker of language, a BCP 47 tag - "en-US" - or empty for the user's own, which is English where the system has
   no dictionary for it. DD_NOT_FOUND for a language the system has no dictionary for, DD_UNSUPPORTED where it has no
   spell checker, DD_LIMIT past four languages. The words the user added are kept for the next run. */
dd_status pf_spell_open(dd_string language, pf_spell* out);
/* Whether the dictionary knows word - or the user added it. A handle that is none knows every word. */
bool pf_spell_check(pf_spell spell, dd_string word);
/* What word might have been meant, best first, at most PF_SPELL_SUGGESTIONS: their text written into storage and each a
   view of it in out, *count of them. DD_TOO_SMALL, writing nothing, where storage or out cannot hold them. */
dd_status pf_spell_suggest(pf_spell spell, dd_string word, dd_slice_u8 storage, dd_slice_string out, size_t* count);
/* Adds word to the user's own dictionary, for this run and the next. */
dd_status pf_spell_add(pf_spell spell, dd_string word);

#ifdef __cplusplus
}
#endif

#endif

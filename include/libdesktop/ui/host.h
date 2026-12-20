// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what ui asks of the system, as a table platform fills: draw's text engine and the fonts of a window's faces,
// the clock and the frames, popups as native windows, the clipboard's text, the cursor, the IME's place, drags out,
// accessibility's notifications, times in the user's locale, textures from pixels, spelling, and a drawn caption's
// buttons. ui never includes sys or platform. Tests fill it with fakes: a fixed text engine, a clipboard in memory,
// popups recorded. C17 that also compiles as C++.

#ifndef LIBDESKTOP_UI_HOST_H
#define LIBDESKTOP_UI_HOST_H

#include "libdesktop/ui/types.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* What a popup is, which says how the platform makes its native window. */
typedef enum ui_popup_kind
{
	UI_POPUP_MENU = 1, /* a menu or a submenu: it takes the keyboard from its owner while it is open */
	UI_POPUP_LIST,     /* a dropdown's list, an edit's completions: the keyboard stays with the owner's control */
	UI_POPUP_TOOLTIP,  /* shows, and the pointer passes through it */
	UI_POPUP_BUBBLE,   /* a view pointing at a control, with a shadow and an arrow */
	UI_POPUP_DIALOG    /* a view in a window of its own over its owner, moved by the user */
} ui_popup_kind;

/* ui_popup_desc.flags */
enum
{
	UI_POPUP_MODAL = 0x0001,        /* while it is open its owner takes no input: a modal dialog */
	UI_POPUP_FOCUS = 0x0002,        /* it takes the keyboard */
	UI_POPUP_LAYERED = 0x0004,      /* per-pixel alpha: its corners and shadow show what is under them */
	UI_POPUP_RESIZABLE = 0x0008,    /* a dialog the user may resize */
	UI_POPUP_DRAWN_CAPTION = 0x0010 /* a dialog with client chrome in place of the system caption */
};

/* A popup to open: its bounds are in its owner window's client pixels, and may lie outside the window. */
typedef struct ui_popup_desc
{
	uint32_t kind;  /* ui_popup_kind */
	uint32_t flags; /* UI_POPUP_* */
	ld_rect bounds;
	float scale; /* the owner's pixels per dip */
	uint32_t reserved;
	dd_string title; /* a dialog's name and, unless drawn, its system caption; valid for the call */
} ui_popup_desc;

/* What a notification to accessibility says changed (ui_host.access). */
typedef enum ui_access_change
{
	UI_ACCESS_FOCUS = 1, /* the keyboard moved to the control */
	UI_ACCESS_VALUE,     /* its value or its text */
	UI_ACCESS_NAME,
	UI_ACCESS_STATE,     /* checked, expanded, disabled, selected */
	UI_ACCESS_SELECTION, /* a collection's selection */
	UI_ACCESS_STRUCTURE  /* what the view holds: shown, hidden, bound again, a view swapped */
} ui_access_change;

/* ui_host.window_state's bits. */
enum
{
	UI_WINDOW_ACTIVE = 0x01,    /* it has the keyboard */
	UI_WINDOW_MAXIMISED = 0x02, /* a drawn caption's maximise button shows restore */
	UI_WINDOW_FULLSCREEN = 0x04
};

/* The host table. Every function takes ctx first and is called on the window's thread. A string or a view it is
   given is valid for the call: it copies what it keeps. Functions marked optional may be null. */
typedef struct ui_host
{
	void* ctx;

	/* Text. The cache every window on the thread measures and lays out through, over the system's text engine - or,
	   in tests, draw's test host - which outlives the windows. */
	draw_text_cache* text;
	/* The font of a face at a scale (pixels per dip) and a zoom (a percent of the face's size; 100 is its own),
	   made in the text cache: the family and size the application's configuration chose. */
	dd_status (*font)(void* ctx, uint32_t face, float scale, uint32_t zoom, draw_font* out);

	/* Time and frames. */
	double (*now)(void* ctx);                         /* seconds on a clock that never goes back */
	void (*invalidate)(void* ctx, ui_window* w);      /* w has something to draw: ui_window_frame at the next refresh */
	void (*wake)(void* ctx, ui_window* w, double at); /* ui_window_tick at the clock's `at` or soon after; a later call
	                                                     replaces an earlier one */

	/* Popups: a native window each, for a surface of w. popup is ui's number for it, which input names as its
	   surface. open fails, with nothing made, where the platform cannot make the window. */
	dd_status (*popup_open)(void* ctx, ui_window* w, uint32_t popup, const ui_popup_desc* desc);
	void (*popup_move)(void* ctx, ui_window* w, uint32_t popup, ld_rect bounds);
	void (*popup_close)(void* ctx, ui_window* w, uint32_t popup);
	/* The work area of the monitor w is on, in w's client pixels, which popups are kept inside. */
	ld_rect (*work_area)(void* ctx, ui_window* w);

	/* The clipboard's text. get writes it into out and its length into *len; DD_TOO_SMALL, with *len the length
	   needed and nothing written, where out is short; DD_NOT_FOUND where there is no text. */
	dd_status (*clipboard_set)(void* ctx, dd_string text);
	dd_status (*clipboard_get)(void* ctx, dd_slice_u8 out, size_t* len);

	/* The pointer's shape over w, a ui_cursor. */
	void (*cursor)(void* ctx, ui_window* w, uint32_t cursor);
	/* Where the IME composes, in the surface's pixels: the caret of the edit with the keyboard; on false, none
	   does. */
	void (*ime)(void* ctx, ui_window* w, uint32_t surface, ld_rect caret, bool on);

	/* Optional. Begins dragging out of w: text and paths, the UI_EFFECT_* allowed. The drag's end comes back as
	   UI_IN_DRAG_DONE. DD_UNSUPPORTED where the system has none. */
	dd_status (*drag_out)(void* ctx, ui_window* w, dd_string text, dd_view_string paths, uint32_t effects);

	/* Optional. What changed for accessibility: change of control id, of the view numbered view (ui_view.index), at
	   record item. The platform raises the system's event, and reads the snapshot again where it needs to. */
	void (*access)(void* ctx, ui_window* w, uint32_t change, uint32_t view, uint32_t id, uint64_t item);

	/* A time - seconds since 1970 UTC - in the user's time zone and locale, as its style says (UI_TIME_*), written into
	   out with its length in *len; DD_TOO_SMALL with *len what it needs. */
	dd_status (*format_time)(void* ctx, int64_t seconds, uint32_t style, dd_slice_u8 out, size_t* len);

	/* Optional. Textures from pixels, for a framebuffer: put copies image into the texture keyed key for w - made, or
	   replaced - and gives its ref; drop lets it go. */
	dd_status (*texture_put)(void* ctx, ui_window* w, uint64_t key, const dd_image_view* image, draw_texture_ref* out);
	void (*texture_drop)(void* ctx, ui_window* w, uint64_t key);

	/* Optional. Spelling: whether a word is known, and the suggestions for one, written into out as strings each
	   followed by a zero byte, their number in *count, cut where out is short. */
	bool (*spelled)(void* ctx, dd_string word);
	dd_status (*suggest)(void* ctx, dd_string word, dd_slice_u8 out, size_t* count);

	/* A drawn caption's button: UI_CMD_MINIMISE, UI_CMD_MAXIMISE (or restore) and UI_CMD_CLOSE, for w; and what w is
	   now, UI_WINDOW_* bits. */
	void (*window_command)(void* ctx, ui_window* w, uint32_t command);
	uint32_t (*window_state)(void* ctx, ui_window* w);
} ui_host;

/* format_time's styles. */
enum
{
	UI_TIME_DATE_TIME = 0, /* 16/12/2026 10:00 */
	UI_TIME_DATE,
	UI_TIME_TIME,
	UI_TIME_RELATIVE /* 5 minutes ago, yesterday */
};

#ifdef __cplusplus
}
#endif

#endif

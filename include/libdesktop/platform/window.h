// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: windows, keyed by numbers the application chooses. A window is the system's - a caption, a frame, a place on
// the screen - and one block of the platform's, from the application's allocator, which holds the window's ui: the
// slots its views are shown in, which the application fills through pf_window_ui. Opening one, closing it, what the
// system is asked for it - its cursor, its input method's place, the pointer's capture - its state, the hit test of a
// drawn caption, its last frame as pixels, and input given to it as a person's would be, are here. Every call is for
// the loop's thread. C17 that also compiles as C++.

#ifndef LIBDESKTOP_PLATFORM_WINDOW_H
#define LIBDESKTOP_PLATFORM_WINDOW_H

#include "libdesktop/base.h"
#include "libdesktop/platform/app.h"
#include "libdesktop/platform/input.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The window's ui (ui/window.h): its slots, its views, its frames and snapshot. */
struct ui_window;
/* The textures the windows' draw lists refer to (draw/textures.h). */
struct draw_textures;

/* ---- Opening a window -------------------------------------------------------------------------------------------- */

typedef enum pf_window_kind
{
	/* A top-level window: its caption, its place on the taskbar. */
	PF_WINDOW_APP = 0,
	/* A window of its own over another, which owns it: no taskbar button, closed with its owner, and modal where it
	   says. A dialog is this, and its answer an event - nothing waits for it. */
	PF_WINDOW_DIALOG,
	/* A borderless top-level window owned by an application window, at the screen rectangle placement gives, in that
	   screen's scale, that never takes the keyboard: what the application shows on another screen. */
	PF_WINDOW_PRESENTATION,
	/* A window of the system's that leaves its owner - a menu, a tooltip, a completion list - which the owner's ui
	   opens (ui_host's popups): never by pf_window_open. */
	PF_WINDOW_POPUP
} pf_window_kind;

enum
{
	PF_WINDOW_KIND_COUNT = 4
};

/* pf_window_desc.flags */
enum
{
	/* The application draws the caption, in a view whose controls the ui hit-tests as the caption, its maximise button
	   and its edges (pf_window_hit). The window has no system caption and paints to its edge; the platform keeps a
	   narrow band inside it for resizing. */
	PF_WINDOW_DRAWN_CAPTION = 1u << 0,
	/* The user cannot resize it. */
	PF_WINDOW_FIXED_SIZE = 1u << 1,
	/* Opened maximised; placement.bounds is where it returns to when restored. */
	PF_WINDOW_MAXIMISED = 1u << 2,
	/* A real window the desktop never shows: drawn, composed and captured as any, refusing the keyboard, with no
	   taskbar button. Windows cloaks it, SDL's offscreen driver draws it. Tests and agent sessions open their windows
	   so. */
	PF_WINDOW_OFFSCREEN = 1u << 3,
	/* Drawn by the CPU rasteriser though a GPU is there. Dialogs and presentations are, unless PF_WINDOW_GPU says
	   otherwise; so is every window where pf_config.render is PF_RENDER_SOFTWARE. */
	PF_WINDOW_SOFTWARE = 1u << 4,
	/* Drawn on the GPU where there is one, though it is a dialog or a presentation. */
	PF_WINDOW_GPU = 1u << 5,
	/* It never takes the keyboard. */
	PF_WINDOW_NO_FOCUS = 1u << 6,
	/* While it is open, its owner takes no input. */
	PF_WINDOW_MODAL = 1u << 7,
	/* Files, text and addresses may be dropped on it: the window's ui hears each drag over it, says what a drop would
	   do, and hears each drop where it lands (drag.h). */
	PF_WINDOW_ACCEPTS_DROPS = 1u << 8,
	/* Made hidden: pf_window_command with PF_CMD_SHOW shows it. Otherwise it is shown once its first frame is drawn. */
	PF_WINDOW_HIDDEN = 1u << 9,
	/* With PF_WINDOW_ACCEPTS_DROPS: accept copy-only bitmap drops where available (Windows OLE). */
	PF_WINDOW_DROP_IMAGES = 1u << 10
};

/* Where a window returns to when it is restored, in screen pixels, and whether it is maximised: what an application
   saves when it closes and gives back when it opens. An application's window opens where it is given, kept on the
   screens - a place that reaches no screen, is larger than the work area of the screen nearest it, or shows less of
   itself there than a caption's width and height is fitted to that work area - and where none is given, in the middle
   of the primary screen's work area, no larger than it. An offscreen window, a dialog, a presentation or a popup is
   made where it is asked, or where the system puts it. */
typedef struct pf_placement
{
	ld_rect bounds;
	bool maximised;
	bool valid; /* no place is given where this is not set */
} pf_placement;

/* What a window is made from. Zero is the default of every field. */
typedef struct pf_window_desc
{
	dd_string title; /* copied */
	/* The client area at scale 1, in logical units: the window is made as large as that is at the scale of the screen
	   it opens on. 0: 960 by 600. */
	ld_size size;
	uint32_t kind; /* pf_window_kind: PF_WINDOW_APP, _DIALOG or _PRESENTATION */
	/* The key of the window that owns it: a dialog's owner, a presentation's. 0: the first window opened. */
	uint64_t owner;
	uint32_t flags;
	/* The least the user may resize it to, in logical units; 0: 640 by 320 for a window of PF_WINDOW_APP, none for the
	   rest. */
	ld_size min_size;
	pf_placement placement;
} pf_window_desc;

/* Opens a window under key, from start or later: one block from the run's allocator holds the platform's record of it
   and its ui, and the system's window is made at once, hidden, and shown once its first frame has been drawn, so no one
   sees it empty. The application then fills its slots through pf_window_ui. DD_EXISTS for a key in use, DD_NOT_FOUND
   for an owner that is not open or when no run is going, DD_INVALID_ARGUMENT for a kind of PF_WINDOW_POPUP or none,
   DD_LIMIT when sixty-four windows and popups are open, DD_NO_MEMORY when the allocator refuses, and the system's
   status where it refuses. */
dd_status pf_window_open(uint64_t window, const pf_window_desc* desc);
/* Closes the window and its dialogs and popups as the pass ends - nothing is destroyed inside a callback, so a view may
   close its own window - each of its views hearing that it closed, and gives its block back. The last window's closing
   ends the run unless pf_config.keep_running. DD_NOT_FOUND for a key not open. */
dd_status pf_window_close(uint64_t window);
bool pf_window_exists(uint64_t window);

/* What a window is now. */
typedef struct pf_window_info
{
	ld_size size;   /* its client area in pixels */
	double scale;   /* pixels to a logical unit: its screen's density over 96 DPI */
	ld_rect bounds; /* its frame on the screen, in pixels */
	pf_placement placement;
	uint32_t flags; /* as it was opened, less PF_WINDOW_HIDDEN once it is shown */
	bool visible;
	bool minimised;
	bool maximised;
	bool fullscreen;
	bool focused;    /* it has the keyboard */
	bool occluded;   /* nothing drawn now could reach the screen: minimised, on another desktop, or locked away */
	bool gpu;        /* its last frame was drawn on the GPU */
	uint64_t frames; /* frames presented since it opened */
	ld_rect damage;  /* what the last of them drew, in client pixels */
} pf_window_info;

dd_status pf_window_get(uint64_t window, pf_window_info* out);

/* What a window can be told to do. */
typedef enum pf_command
{
	PF_CMD_SHOW = 1,
	PF_CMD_HIDE,
	PF_CMD_MINIMISE,
	PF_CMD_MAXIMISE, /* maximises, or restores a maximised window: what the drawn caption's maximise button means */
	PF_CMD_RESTORE,
	PF_CMD_FULLSCREEN, /* in and out */
	PF_CMD_ACTIVATE, /* to the front, with the keyboard, as far as the system allows; else it flashes on the taskbar */
	PF_CMD_FOCUS     /* the keyboard, within the application */
} pf_command;

dd_status pf_window_command(uint64_t window, pf_command command);
/* The caption's text. Copied. */
dd_status pf_window_set_title(uint64_t window, dd_string title);
/* Resizes the client area, in logical units, at the window's scale. */
dd_status pf_window_set_size(uint64_t window, ld_size size);
/* Draws the system's caption for a dark window or a light one, where the system draws a caption. */
dd_status pf_window_set_dark_caption(uint64_t window, bool dark);

/* The window's ui, in the window's block: what the application puts its slots and views in (ui_window_set_slots,
   ui_window_set_view). It lasts until the window closes; the application never frees or moves it. Null for a key not
   open. */
struct ui_window* pf_window_ui(uint64_t window);
/* The system's native handle - an HWND on Windows, an SDL_Window* over SDL - for what only the system can do to it. */
void* pf_window_native(uint64_t window);

/* The textures the windows draw: one table for the run, its pixels in memory from the run's allocator, which the
   application puts its pictures in (draw_textures_put) and names in what its views answer - an item's picture, a
   canvas's image. Null outside a run. */
struct draw_textures* pf_textures(void);

/* The window's last frame as pixels: its ui's layers as the CPU rasteriser drew them, its popups over them where they
   lie, composited by the rasteriser into out - BGRA8, as large as the window's client area (pf_window_get's size) - as
   an agent's screenshot is made. The platform keeps every layer's pixels between frames, so this is what the window
   shows on any backend. DD_NOT_FOUND for a key not open, DD_INVALID_ARGUMENT for pixels of another size or format and
   before a first frame has been drawn. */
dd_status pf_window_screenshot(uint64_t window, dd_image_slice out);

/* ---- What a window asks of the system ---------------------------------------------------------------------------- */

/* The pointer's shape. */
typedef enum pf_cursor
{
	PF_CURSOR_NORMAL = 0,
	PF_CURSOR_NONE, /* hidden */
	PF_CURSOR_LINK,
	PF_CURSOR_ZOOM,
	PF_CURSOR_SELECT, /* a region being chosen */
	PF_CURSOR_TEXT,
	PF_CURSOR_MOVE,
	PF_CURSOR_SIZE_ALL,
	PF_CURSOR_SIZE_WE,
	PF_CURSOR_SIZE_NS,
	PF_CURSOR_SIZE_NWSE,
	PF_CURSOR_SIZE_NESW,
	PF_CURSOR_HAND_UP,   /* an open hand: what is under it can be dragged */
	PF_CURSOR_HAND_DOWN, /* a closed hand: it is being dragged */
	PF_CURSOR_WAIT,
	PF_CURSOR_NO /* what is dragged cannot land here */
} pf_cursor;

enum
{
	PF_CURSOR_COUNT = 16
};

/* The pointer's shape where it is over window, now and until it is asked again. A window's ui asks for its own; this is
   for what the ui does not draw. */
dd_status pf_window_set_cursor(uint64_t window, pf_cursor cursor);
/* The system gives window every pointer event, wherever the pointer is, while a button is down that began in it. */
dd_status pf_window_capture(uint64_t window, bool capture);
/* The input method's place: while a control takes typing, active is set and caret is the box of its caret in the
   window's client pixels, where the input method puts its candidates. */
dd_status pf_window_set_ime(uint64_t window, bool active, ld_rect caret);

/* What the platform last asked of the system for a window - the cursor, the capture, the input method - for tests and
   the agent to read. */
typedef struct pf_requests
{
	uint32_t cursor; /* pf_cursor */
	bool capture;
	bool ime_active;
	ld_rect ime_caret;
} pf_requests;

dd_status pf_window_requests(uint64_t window, pf_requests* out);

/* ---- The drawn caption ------------------------------------------------------------------------------------------- */

/* What a point of a window is to the system. The platform answers it for the system's hit test - Windows' WM_NCHITTEST,
   SDL's hit test - and an application may ask. */
typedef enum pf_hit
{
	PF_HIT_CLIENT = 0, /* an ordinary point of the window, and a drawn control in a caption */
	PF_HIT_CAPTION,    /* where a drag moves the window */
	/* The maximise button: the system offers its snap layouts over it, and its press and release reach the window as
	   the pointer's, so the button answers as it does. */
	PF_HIT_MAXIMISE,
	PF_HIT_RESIZE_TOP,
	PF_HIT_RESIZE_BOTTOM,
	PF_HIT_RESIZE_LEFT,
	PF_HIT_RESIZE_RIGHT,
	PF_HIT_RESIZE_TOP_LEFT,
	PF_HIT_RESIZE_TOP_RIGHT,
	PF_HIT_RESIZE_BOTTOM_LEFT,
	PF_HIT_RESIZE_BOTTOM_RIGHT
} pf_hit;

enum
{
	PF_HIT_COUNT = 11
};

/* The hit test of a window with a drawn caption, at a point in its client pixels. The resize edges come first, from the
   window's state and scale: a narrow band inside a restored, resizable window, none where it is maximised, fullscreen
   or fixed. Then the window's ui: a caption it draws is PF_HIT_CAPTION unless a control that takes the pointer is over
   it, and its maximise button PF_HIT_MAXIMISE. Anything else, and a window without a drawn caption, is
   PF_HIT_CLIENT. */
pf_hit pf_window_hit(uint64_t window, ld_point at);

/* What the system draws over the client area of a window whose caption the application draws - macOS's traffic lights -
   so a drawn title bar leaves room for them: the width they take from the window's left and from its right edge, the
   height of the band they sit in, all in client pixels, and whether the system keeps its own caption buttons. Zero, and
   false, where the system draws nothing there. */
typedef struct pf_titlebar_insets
{
	int32_t left;
	int32_t right;
	int32_t height;
	bool native_buttons;
} pf_titlebar_insets;

/* DD_NOT_FOUND for a window that does not exist, DD_INVALID_ARGUMENT for a null out. */
dd_status pf_window_titlebar_insets(uint64_t window, pf_titlebar_insets* out);

/* ---- Input ------------------------------------------------------------------------------------------------------- */

/* Gives window an event as the system gives a person's, in its client pixels. *result, which may be null, is
   PF_INPUT_HANDLED if the window took it at once, PF_INPUT_DEFERRED if queued until the current callback returns, or
   zero if the window did not take it. For tests, and for an agent session working a window nobody is using.
   DD_NOT_FOUND for a key not open; DD_LIMIT if the deferred queue has no room. */
dd_status pf_window_input(uint64_t window, const pf_input* input, uint32_t* result);

/* Whether a key - a PF_KEY_* code or a letter or digit's upper-case ASCII - is held down, as the loop has seen the
   keyboard: a window's key-down sets it and its key-up, or the window's losing the keyboard, clears it. For a game that
   reads its keys at each step. */
bool pf_key_down(uint16_t key);
/* The PF_MOD_* the keyboard holds now. */
uint16_t pf_modifiers(void);

/* The pointer as a window last saw it. */
typedef struct pf_pointer
{
	ld_point at;      /* in the window's client pixels */
	uint32_t buttons; /* bit n set while pf_button n is down */
	bool inside;      /* it is over the window */
} pf_pointer;

dd_status pf_window_pointer(uint64_t window, pf_pointer* out);

#ifdef __cplusplus
}
#endif

#endif

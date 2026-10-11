// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: a view, which is two things joined by offsets: its definition, a static const table of rows - each
// control's kind, id, layout and label, and where in the block its state lives - and its block, the application's
// own struct, whose first member is the ui_view header. A view is checked when it is shown and stops the program on any
// mismatch. The application writes its block and calls ui_update; what it changes is never reported back to it.
// C17 that also compiles as C++.

#ifndef LIBDESKTOP_UI_DEF_H
#define LIBDESKTOP_UI_DEF_H

#include "libdesktop/ui/types.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* One row of a definition. Flat, because C++ applications write it too, with designated initialisers in declaration
   order: name the fields in the order they are declared here. Every length is in dips, which the window's scale
   turns into pixels. Zero is the default of every field.

   A layout kind's `children` direct children follow it, each followed by its own subtree, so a definition is its
   rows in depth-first order and the first row's subtree is every row. UI_SWITCH, UI_SPLIT and UI_SCROLL hold their
   children so; UI_REPEAT holds one, its element, whose offsets name its array's first element, from the block's start
   - element i is the same rows over the block moved on by i strides; UI_RADIO, UI_DROPDOWN and UI_TABS may hold
   UI_LABEL rows as their static choices, each choice's id its value. */
typedef struct ui_def
{
	uint16_t kind;     /* ui_kind */
	uint16_t children; /* the rows of its direct children: a layout kind's children, a choice list's choices */
	uint32_t id;       /* unique in the view, and in a repeat's element; 0 for a row the application never names */

	/* Layout */
	int16_t width; /* 0: what its content asks */
	int16_t height;
	int16_t min_width; /* 0: none */
	int16_t max_width;
	int16_t min_height;
	int16_t max_height;
	uint16_t grow;    /* its share of the room its parent has to spare along its axis */
	uint16_t pad;     /* room inside it on every side */
	uint16_t pad_x;   /* more room at its left and right */
	uint16_t pad_y;   /* more room above and below */
	uint16_t gap;     /* between children or tiles (UI_TILES: zero takes the theme's tile gap) */
	uint16_t columns; /* UI_GRID: cells in a row */
	uint16_t align;   /* UI_ALIGN_* | UI_JUSTIFY_* */
	uint16_t dock;    /* a child of UI_DOCK: the edge it takes, a ui_dock */

	/* The block: offsets from the start of the application's struct (in a repeat's element, from the element's) */
	uint32_t state;          /* the kind's state struct (controls.h); 0: none */
	uint32_t buffer;         /* the text it shows or edits: its bytes up to the first zero; 0: none */
	uint32_t capacity;       /* that buffer's bytes */
	uint32_t extra;          /* a second buffer: an edit's undo, a repeat's array, the items of tabs and a path */
	uint32_t extra_capacity; /* its bytes */
	uint32_t stride;         /* UI_REPEAT: the bytes of one element of its array */

	/* What it shows and does */
	uint32_t label;    /* a string id of the application's table (ui_app_def); 0: text */
	dd_string text;    /* a literal: DD_STR("Save"); where label and text are empty, its command's text */
	uint32_t icon;     /* a code point of the icon font; 0: none, or its command's */
	uint32_t command;  /* the command it runs (command.h): its press is UI_EV_COMMAND */
	uint32_t group;    /* the command group a UI_COMMANDS shows; the menu a menu bar, a menu or split button shows; a
	                      UI_CHECK_RADIO's group */
	uint16_t style;    /* the kind's variant (controls.h) */
	uint16_t field;    /* in a template: 1 + the index of the binding's field it shows; 0: none */
	uint64_t flags;    /* UI_HIDDEN, UI_DISABLED, ...: how it starts */
	uint16_t motion;   /* UI_MOTION_* | UI_CURVE_*: what animates as it shows, hides and moves */
	uint16_t duration; /* that transition's milliseconds; 0: the theme's */
	double min;        /* a slider's, a number's, a progress's range, and a chart's axis where it is fixed */
	double max;
	double step;           /* a slider's and a number's step; 0: none */
	uint32_t restore_icon; /* UI_BUTTON_ICON with UI_CMD_MAXIMISE: the glyph shown while maximised; 0: none */
	int16_t tooltip_delay; /* milliseconds; 0: theme, -1: immediate */
} ui_def;

/* ui_view.flags, ui's own. */
enum
{
	UI_VIEW_CHECKED = 0x0001, /* its definition passed the checks of the call that showed it */
	UI_VIEW_DIRTY = 0x0002,   /* something of it is to be drawn again */
	UI_VIEW_LAYOUT = 0x0004,  /* it is to be laid out again */
	UI_VIEW_NEW = 0x0008,     /* its layer has not been drawn since it was shown: drawn whole */
	UI_VIEW_CLOSING = 0x0010, /* closed during its own callback: it closes when the callback returns */
	UI_VIEW_MODAL = 0x0020,   /* a modal dialog: its owner takes no input while it shows */
	UI_VIEW_POPUP = 0x0040,   /* shown in a popup: a menu, a bubble, a dialog */
	UI_VIEW_FOCUS = 0x0080    /* it has the window's keyboard */
};

enum
{
	UI_NO_SLOT = 0xFFFF /* ui_view.slot of a view a popup shows */
};

/* The header of a view's block: the first member of the application's struct. The application writes the first four
   fields and zeroes the rest; ui writes the rest from the call that shows the view until its closed event. The block
   must stay where it is while the view is shown: ui holds it by contract, from the call that shows it until the view's
   closed event. */
struct ui_view
{
	const ui_def* def; /* its definition: count rows */
	uint32_t count;
	uint32_t size;  /* sizeof the application's struct, which every offset and capacity is checked against */
	dd_string name; /* what the agent and a screen reader call it; empty: its slot's number */

	/* ui's own */
	ui_window* window; /* the window that shows it; null while none does */
	ui_view_fn* fn;    /* its callback, and what it was shown with */
	void* app;
	uint64_t generation; /* rises each time it is shown: what a post compares to drop stale work */
	ld_rectf bounds;     /* where it lies in its surface, in dips */
	float opacity;       /* a transition's, from 0 to 1 */
	float scale;         /* its surface's pixels per dip */
	uint32_t surface;    /* 0: the window itself; else the popup that shows it */
	uint32_t slot;       /* the slot that shows it, or UI_NO_SLOT */
	uint32_t layer;      /* the key of the layer it draws into (ui_layer) */
	uint32_t focus;      /* the id of its control with the keyboard; 0: none */
	uint32_t hot;        /* the id of its control under the pointer; 0: none */
	uint32_t capture;    /* the id of its control that a press holds; 0: none */
	uint32_t flags;      /* UI_VIEW_* */
	uint32_t depth;      /* its callbacks running now: a close waits for 0 */
	uint32_t index;      /* its number in the window while it is shown: the snapshot and ui_action name it by this */
	uint32_t focus_row;  /* 1 + the row of its focused control; 0: none */
	double shown_at;     /* when it was shown, on the window's clock: its transition's start */
	ld_rect damage;      /* its layer's pixels changed since it was last drawn */
	uint64_t frame;      /* the frame it was last drawn in */
};

/* ---- What the application calls when it has written its block ------------------------------------------------- */

/* Control id's state or buffer changed: ui reads it again and measures it again - where it measures as it did, it is
   arranged and drawn alone, and only where its size changed is the view laid out again - and draws what differs. The
   text of a control with a buffer is its bytes up to the first zero. Nothing is reported back to the view. An id the
   view does not have stops the program; 0 is the whole view. Any time on the window's thread, inside a callback too:
   it only marks what is to be done. */
void ui_update(ui_view* view, uint32_t id);

/* Every control of the view, as ui_update(view, 0). */
void ui_update_view(ui_view* view);

/* Copies text into control id's buffer, cut at a character's boundary where it does not fit with a zero after it, and
   updates it. DD_NOT_FOUND for no such control, DD_INVALID_ARGUMENT for one with no buffer. text may not lie in the
   buffer. */
dd_status ui_set_text(ui_view* view, uint32_t id, dd_string text);

/* Shows or hides control id (UI_HIDDEN), enables or disables it (UI_DISABLED), and updates it; its transition runs
   where its definition names one. An id the view does not have, or one with no state, stops the program. */
void ui_show(ui_view* view, uint32_t id, bool shown);
void ui_enable(ui_view* view, uint32_t id, bool enabled);

/* Gives control id the keyboard, scrolling it into view; false where it cannot take it: hidden, disabled, a kind that
   takes no keyboard, or a view not shown. */
bool ui_focus(ui_view* view, uint32_t id);

/* Scrolls what holds control id so that it shows - and, in a collection or a document, its record of this key or its
   line of this number. 0 is the control itself. */
void ui_reveal(ui_view* view, uint32_t id, uint64_t key);

/* Whether viewer id is inspecting: a press of UI_VIEWER_CLICK_ZOOM holds its picture magnified until the press ends.
   False for a control that is no viewer. */
bool ui_viewer_inspecting(const ui_view* view, uint32_t id);

/* Gives viewer from's inspect - the press, the picture's point under it and its scale - to viewer to of the same view,
   whose moves and release then come to to: so that an application that shows the magnified picture in a larger viewer
   hands the press over as it hears the UI_EV_VIEW that says the inspect began, once it has shown to. The keyboard goes
   with it where from had it. DD_NOT_FOUND where either is no viewer of the view; DD_INVALID_ARGUMENT where they are
   one, or from is not inspecting under a press it holds. */
dd_status ui_viewer_hand_over(ui_view* view, uint32_t from, uint32_t to);

/* The row of control id, and its state in the block; null where the view has no such control, or it has no state. */
const ui_def* ui_def_find(const ui_view* view, uint32_t id);
void* ui_state(ui_view* view, uint32_t id);

/* Closes the view wherever it shows - its slot emptied, its popup or dialog closed. It hears UI_EV_CLOSED, after its
   own callback returns where it is running. Nothing for a view not shown. */
void ui_view_close(ui_view* view);

/* Whether the view is shown in a window. */
bool ui_view_shown(const ui_view* view);

/* Starts the view's timer: every interval_ms it hears UI_EV_TIMER with timer in id, replacing a timer of that number.
   0 stops it, as the view's closing does. DD_LIMIT when the window's timers are all running; DD_INVALID_ARGUMENT for
   a view not shown. */
dd_status ui_view_timer(ui_view* view, uint32_t timer, uint32_t interval_ms);

#ifdef __cplusplus
}
#endif

#endif

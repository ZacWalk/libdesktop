// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: what goes into a window and what a view hears. Platform feeds a window ui_inputs; the controls handle their
// own pointer, keys, IME, clipboard and undo, and the view hears what they mean as ui_events: notifications, queries it
// answers into a ui_reply of libdesktop's bounded buffers, a canvas's raw input, and its own life. C17 that also
// compiles as C++.

#ifndef LIBDESKTOP_UI_EVENT_H
#define LIBDESKTOP_UI_EVENT_H

#include "libdesktop/ui/types.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/text/buffer.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Input, from the platform --------------------------------------------------------------------------------- */

typedef enum ui_input_kind
{
	UI_IN_POINTER_MOVE = 1, /* at */
	UI_IN_POINTER_DOWN,     /* at, button, clicks: 2 for a double click */
	UI_IN_POINTER_UP,       /* at, button */
	UI_IN_POINTER_LEAVE,    /* the pointer left the surface */
	UI_IN_WHEEL,            /* at, delta */
	UI_IN_ZOOM,             /* a pinch: at, and delta.x the factor, above 1 to zoom in */
	UI_IN_KEY_DOWN,         /* key, mods */
	UI_IN_KEY_UP,           /* key, mods */
	UI_IN_TEXT,             /* text typed, or committed by the IME */
	UI_IN_COMPOSE,          /* the IME's composition so far: text, with its caret at byte value; empty text ends it */
	UI_IN_FOCUS,            /* the surface gained the keyboard (value 1) or lost it (value 0) */
	UI_IN_CAPTURE_LOST,     /* the system took the pointer from a press, which ends unperformed */
	UI_IN_DRAG_ENTER,       /* a drag from outside came over the surface: at, text, paths */
	UI_IN_DRAG_OVER,        /* it moved: at */
	UI_IN_DRAG_LEAVE,       /* it left, or was abandoned */
	UI_IN_DROP,             /* it was dropped: at, text, paths */
	UI_IN_DRAG_DONE,        /* a drag out (ui_host.drag_out) ended: value the effect it had, UI_EFFECT_* */
	UI_IN_CLOSED,           /* the system closed the popup surface: it went with its owner's focus */
	UI_IN_MOVED             /* the surface - a dialog's window - was moved or resized by the user: bounds */
} ui_input_kind;

/* ui_input.button */
typedef enum ui_pointer_button
{
	UI_POINTER_LEFT = 0,
	UI_POINTER_MIDDLE,
	UI_POINTER_RIGHT,
	UI_POINTER_BACK,
	UI_POINTER_FORWARD
} ui_pointer_button;

/* What a drag and drop does, UI_EFFECT_* bits where several are offered. */
enum
{
	UI_EFFECT_NONE = 0,
	UI_EFFECT_COPY = 1,
	UI_EFFECT_MOVE = 2,
	UI_EFFECT_LINK = 4
};

/* One input, in the pixels of the surface it came to as the platform gives it, and in the view's dips - at and delta -
   as a control or a canvas is given it. Zero is the default of every field. */
typedef struct ui_input
{
	uint16_t kind;        /* ui_input_kind */
	uint16_t via;         /* UI_VIA_POINTER or UI_VIA_TOUCH for the pointer, UI_VIA_KEY for keys and text */
	uint16_t button;      /* ui_pointer_button */
	uint16_t clicks;      /* 1, or 2 for the second press of a double click */
	uint16_t key;         /* UI_KEY_* or a letter's or digit's upper-case ASCII */
	uint16_t mods;        /* UI_MOD_*, for keys and for the pointer alike */
	uint32_t surface;     /* 0: the window; else the popup it came to (ui_host.popup_open) */
	ld_pointf at;         /* pixels from the surface's top-left corner */
	ld_pointf delta;      /* UI_IN_WHEEL: how far to scroll, positive further down and further right */
	int64_t value;        /* UI_IN_FOCUS, UI_IN_COMPOSE and UI_IN_DRAG_DONE, as their kinds say */
	double time;          /* the host's clock in seconds when it happened; 0: it gave none */
	dd_string text;       /* UTF-8 typed, composed or dropped: valid for the call */
	dd_view_string paths; /* the files dropped or dragged over: valid for the call */
	ld_rect bounds;       /* UI_IN_MOVED: the surface's new bounds in its owner window's client pixels */
	uint32_t effects;     /* UI_IN_DRAG_ENTER, _OVER and UI_IN_DROP: the UI_EFFECT_* the drag's source allows, one of
	                         which the control chooses; 0: all three. A control is given those the drag allows */
	uint32_t reserved;
	float item_fraction;             /* UI_POINTER tiles: horizontal fraction within the reported item */
	const dd_image_view* drop_image; /* Borrowed for this call; empty image while hovering. */
} ui_input;

/* ---- What a view hears ---------------------------------------------------------------------------------------- */

typedef enum ui_event_type
{
	/* Notifications: what a control means. id is the control, item a record's key where there is one. */
	UI_EV_PRESS = 1, /* a button, a link, a picture: pressed - by the pointer, Enter or Space, a mnemonic, the agent */
	UI_EV_COMMAND,   /* a command ran: id is the command, item the record a context menu was opened for, in.value the
	                    control it came from (0: a key or the menu bar). A menu row, a key, a button and the agent's
	                    command are this same event */
	UI_EV_TOGGLE,    /* a check, a switch, a toggle button: in.value its new state */
	UI_EV_CHANGE,    /* a value changing as the user changes it: a slider's in.number, an edit's in.text as typed, a
	                    colour's in.value, a form's field (item the field's index, written into the struct already) */
	UI_EV_COMMIT,    /* a value accepted: an edit's in.text (Enter, or the keyboard leaving it changed), a number's
	                    in.number, the end of a slider's drag */
	UI_EV_CANCEL,    /* Escape in an entry, a rename or a drag given up */
	UI_EV_SELECT,    /* a choice: a radio's, a dropdown's, a tab's - in.value its id or position, item its key - or a
	                    collection's selection, changed: in.selection */
	UI_EV_OPEN,      /* a record opened: a double click, Enter: item */
	UI_EV_EXPAND,    /* a tree's record or a section opened: item. A tree's children may be bound now */
	UI_EV_COLLAPSE,  /* closed: item */
	UI_EV_RENAME,    /* a record renamed in place: item, and in.text the new name */
	UI_EV_DROP,      /* something dropped on the control: in.drop, and item the record it fell on. The view may answer
	                    UI_ANSWERED with ui_reply_effect, the effect the drop had, which the source is told; else it
	                    had the one UI_Q_DROP last answered */
	UI_EV_CONTEXT,   /* a context menu asked for - the secondary button, the menu key, Shift+F10: item the record,
	                    in.point where, in the view's dips. ui_menu_show opens one */
	UI_EV_RANGE,     /* the records a collection shows changed: in.range */
	UI_EV_CLOSE,     /* a tab or a chip asks to close: item its key or position */
	UI_EV_MOVE,      /* a tab or a record was dragged to another place: item, and in.value its new position */
	UI_EV_SORT,      /* a column heading was pressed: in.sort. In Tiles, item is the section key. */
	UI_EV_LINK,      /* a link in Markdown or a label was pressed: in.text its target */
	UI_EV_VIEW,      /* the part of its content a viewer, a chart or a document shows changed - zoom, pan, range:
	                    the control's state says what. A viewer's inspect emits it as it begins and as it ends
	                    (ui_viewer_inspecting) */

	/* Queries: the view answers into reply and returns UI_ANSWERED, or UI_DEFAULT to leave the control its own. A query
	   is asked while a callback runs - one view's callback may hear another's query inside it - but only of a view, or
	   a window, whose own callback is not running, and never while another query is being answered. Where it cannot be
	   asked, what needs its answer waits for the callbacks to return: a close asked for (UI_CMD_CLOSE,
	   ui_window_may_close answering false meanwhile) and an entry's commit as it loses the keyboard, so UI_Q_VALIDATE
	   and UI_Q_CLOSE are never skipped. Other queries are answered UI_DEFAULT. */
	UI_Q_PICTURE,     /* a record's picture (item; 0 for a UI_PICTURE): in.size the pixels wanted. ui_reply_picture,
	                     or ui_reply_pending while it loads - then ui_changed with its key when it has arrived */
	UI_Q_TOOLTIP,     /* what the control (or item, or the command in.value) says when the pointer rests on it:
	                     ui_reply_text, with optional detail, picture and anchor. See UI_TOOLTIP_MINIMAP_SECTION. */
	UI_Q_MENU,        /* a menu's dynamic rows: id the menu, in.value the section's id, item the record it is for.
	                     ui_reply_choice for each row */
	UI_Q_COMPLETIONS, /* what an edit's in.text may complete to: ui_reply_choice for each */
	UI_Q_WHY,         /* why the command id is disabled: ui_reply_text */
	UI_Q_DRAG,        /* what dragging the control's selection (in.selection) carries: ui_reply_path for each file,
	                     ui_reply_text for text, ui_reply_effect for the effects it allows */
	UI_Q_DROP,        /* whether what is dragged over the control may land (in.drop, item the record under it):
	                     ui_reply_effect */
	UI_Q_CLOSE,       /* whether the view, or the window (asked of its ui_window_fn), may close now: ui_reply_bool.
	                     Unanswered, it may */
	UI_Q_LINE,        /* huge virtual text - a disassembly, a log - line item of control id: ui_reply_text */
	UI_Q_SNAPSHOT,    /* what a canvas shows, for the agent and a screen reader: ui_reply_node for each part */
	UI_Q_VALIDATE,    /* whether an entry's in.text is acceptable: ui_reply_bool, and ui_reply_text why not */
	UI_Q_CELL,        /* the text of field in.value of record item, where its type is UI_TYPE_QUERY: ui_reply_text */

	/* A canvas's input: in its dips, and only what its state's wants asks for. */
	UI_EV_PAINT,   /* in.paint: record the canvas's commands into its recorder, inside its pixels - or a video's or a
	                  viewer's over its picture, where its state's overlay asks */
	UI_EV_POINTER, /* in.input, its at in the view's dips; UI_POINTER tiles also give the hovered item or 0 */
	UI_EV_KEY,     /* in.input: a key the canvas has the keyboard for; also, to a view and its window, a key - pressed
	                  or let go - no control took (id the control that had the keyboard, or 0) */
	UI_EV_TEXT,    /* in.text typed to the canvas */
	UI_EV_STEP,    /* in.step: the window's fixed step, to each canvas that wants it, which is then drawn again */

	/* The view's own life. id is 0 but where it says. */
	UI_EV_OPENED,   /* it was shown: its block is ui's until UI_EV_CLOSED */
	UI_EV_CLOSED,   /* it was swapped out, emptied or closed: the block is the application's again */
	UI_EV_RESIZED,  /* in.size, its new size in dips */
	UI_EV_FOCUS,    /* it gained the keyboard (in.value 1) or lost it (0); id the control that has it */
	UI_EV_THEME,    /* its window's theme changed */
	UI_EV_SCALE,    /* its pixels per dip changed: in.number */
	UI_EV_POSTED,   /* a worker's result, handed over by platform: in.posted */
	UI_EV_TIMER,    /* id is the timer (ui_view_timer), in.value the times it has fired */
	UI_Q_CODE_LINK, /* UI_CODE at in.code_link.at (a UTF-8 byte location), with its txt_style: ui_reply_code_link */
	UI_EV_CODE_LINK_HOVER, /* UI_CODE entered or left a queried link: in.value 1 or 0 */
	UI_EV_COLUMN_RESIZE    /* Tiles: item is the section key, in.column_resize its new width or request to fit */
} ui_event_type;

/* UI_Q_TOOLTIP.in.value for an opted-in UI_TILES minimap. item is the current ui_section.key (never zero),
   not a record or heading action key. Use ui_tooltip_refresh to update a visible tooltip after its picture arrives. */
enum
{
	UI_TOOLTIP_MINIMAP_SECTION = -1
};

/* The answer a callback returns. */
enum
{
	UI_DEFAULT = 0, /* the control or the window does its default: an unhandled key or command passes to the window */
	UI_DONE = 1,    /* handled: nothing more is done with it */
	UI_ANSWERED = 2 /* a query's answer is in reply */
};

/* A collection's selection: the record with the keyboard's cursor, where a range extends from, and how many are
   selected - each a bit in its record's state byte. */
typedef struct ui_selection
{
	uint64_t focus;
	uint64_t anchor;
	uint32_t count;
	uint32_t reserved;
} ui_selection;

/* The records a collection shows: positions in its order. */
typedef struct ui_range
{
	uint32_t first;
	uint32_t count;
	uint32_t total;
	uint32_t reserved;
} ui_range;

/* What was dropped, or is dragged over. */
typedef struct ui_drop
{
	dd_view_string paths; /* files, UTF-8, valid for the call */
	dd_string text;
	ld_pointf at;     /* in the view's dips */
	uint32_t effects; /* UI_EFFECT_* the source allows */
	uint16_t mods;    /* UI_MOD_* at this point in the drag */
	bool local;       /* the drag originated in this UI window */
	uint8_t reserved;
	const dd_image_view* image; /* Non-null for a picture; pixels available only at drop, valid for the call. */
} ui_drop;

typedef struct ui_sort
{
	uint32_t field;      /* the index of the binding's field whose heading was pressed */
	uint32_t descending; /* 1 for the order the heading now asks: it was ascending */
} ui_sort;

typedef struct ui_column_resize
{
	uint32_t field; /* zero-based binding field */
	uint32_t width; /* dips; 0 to fit the column again */
} ui_column_resize;

/* What a canvas paints into: the recorder, which holds the view's layer, its owner set to the canvas, and a clip
   pushed to its pixels. The canvas's commands are in the layer's pixels; scale turns its dips into them. */
typedef struct ui_paint_event
{
	draw_recorder* rec;
	ld_rect pixels; /* the canvas's bounds in the layer's pixels */
	float scale;    /* pixels per dip */
	uint32_t reserved;
	double now;            /* the window's clock */
	draw_text_cache* text; /* the window's text cache, for fonts, measuring and laying out the canvas's text */
	dd_arena* scratch;     /* for the layouts the paint builds, as the stock controls do; restored after the paint */
	struct ui_canvas_parts* parts; /* only during a canvas paint */
} ui_paint_event;

/* Opt into damage by command changes instead of whole-canvas updates. Commands until the next call belong to
   this stable, unique part; pixels must enclose them. Zero resumes the canvas background. Not for textures
   changed in place. Ignored outside a canvas paint. */
void ui_canvas_part(const ui_paint_event* paint, uint64_t part, ld_rect pixels);

/* A worker's result, handed over whole for the call. */
typedef struct ui_posted
{
	uint64_t token;
	uint64_t generation; /* the generation the work was asked for, which the view compares to drop stale work */
	dd_view_u8 payload;  /* valid during the call */
} ui_posted;

typedef struct ui_step
{
	double now;
	double dt;      /* seconds since the last step */
	uint64_t count; /* steps so far */
} ui_step;

/* One event. Only the member of `in` its type names is meaningful. */
struct ui_event
{
	uint16_t type; /* ui_event_type */
	uint16_t via;  /* ui_via */
	uint32_t id;   /* the control, as the definition names it; a command; a menu; a timer; 0 for the view */
	uint64_t item; /* in a collection, the record's key; in a repeat, the element's index; a line; a field */
	union
	{
		int64_t value;
		double number;
		dd_string text; /* valid during the call */
		ui_selection selection;
		ui_range range;
		ui_drop drop;
		ui_sort sort;
		ui_column_resize column_resize;
		ld_pointf point;
		ld_sizef size;
		ld_size pixels; /* UI_Q_PICTURE: the size wanted */
		struct
		{
			ld_size pixels;
			uint32_t index; /* UI_Q_PICTURE for UI_PICTURE_STACK only, from zero, back to front */
		} stack;
		ui_input input;
		ui_paint_event paint;
		ui_posted posted;
		ui_step step;
		struct
		{
			txt_location at;
			uint32_t style; /* txt_style */
		} code_link;
	} in;
};

/* ---- Answering a query ---------------------------------------------------------------------------------------- */

/* A row a popup lists: a menu's dynamic row, a completion. */
typedef struct ui_choice
{
	dd_string text;   /* what it shows; & marks a menu row's mnemonic */
	dd_string detail; /* beside it, at its right: keys, a path, a kind */
	uint64_t item;    /* what choosing it carries: UI_EV_COMMAND's item, or UI_EV_SELECT's */
	uint32_t command; /* the command choosing it runs; 0: its list's own choice */
	uint32_t icon;    /* a code point of the icon font; 0: none */
	uint32_t flags;   /* UI_CHOICE_* */
	uint32_t reserved;
} ui_choice;

enum
{
	UI_CHOICE_CHECKED = 0x01,
	UI_CHOICE_RADIO = 0x02, /* its check is a dot, one of a group */
	UI_CHOICE_DISABLED = 0x04,
	UI_CHOICE_SEPARATOR = 0x08, /* a rule between rows: nothing else of it is read */
	UI_CHOICE_HEADING = 0x10,   /* a title over the rows that follow, never chosen */
	UI_CHOICE_WHOLE = 0x20,     /* a completion that is whole: choosing it commits the edit rather than completing on */
	UI_CHOICE_DEFAULT = 0x40    /* the completion Enter takes where the keyboard has chosen no other: shown chosen */
};

/* A part of what a canvas shows, as UI_Q_SNAPSHOT is answered. */
typedef struct ui_access_node
{
	uint64_t key;
	uint64_t state; /* UI_STATE_* (snapshot.h) */
	dd_string name;
	dd_string value;
	ld_rectf bounds; /* in the canvas's dips */
	uint32_t role;   /* ui_role */
	uint32_t parent; /* the index, among the nodes answered before it, of the node it is in; UINT32_MAX: the canvas */
} ui_access_node;

/* The writers of an answer. A reply is ui's, in the window's block, with a stated capacity: what does not fit is cut,
   at a character's boundary, and the writer answers DD_TOO_SMALL; rows that do not fit are left out the same way. Only
   the writers of the query being answered are meaningful; the rest are ignored. Everything is copied, so nothing a
   view passes need outlive the call. */
dd_status ui_reply_text(ui_reply* reply, dd_string text);
dd_status ui_reply_detail(ui_reply* reply, dd_string text);
void ui_reply_picture(ui_reply* reply, draw_texture_ref texture, ld_size size);
/* UI_Q_PICTURE only, for a template UI_PICTURE styled UI_PICTURE_ICON_FALLBACK. Return UI_ANSWERED with the icon
   font's code point (0: keep the default). May accompany a pending or picture reply. A texture with nonzero
   generation and positive dimensions is the caller's promise that it is ready, and takes precedence. */
void ui_reply_picture_fallback_icon(ui_reply* reply, uint32_t icon);
/* Places a tooltip beside this rectangle, in the answering view's dips. */
void ui_reply_tooltip_anchor(ui_reply* reply, ld_rectf anchor);
void ui_reply_pending(ui_reply* reply);
void ui_reply_bool(ui_reply* reply, bool yes);
/* A queried code link: a nonempty, half-open span on the asked line, containing the asked byte. */
void ui_reply_code_link(ui_reply* reply, txt_selection span);
void ui_reply_effect(ui_reply* reply, uint32_t effects);
dd_status ui_reply_choice(ui_reply* reply, const ui_choice* choice);
dd_status ui_reply_path(ui_reply* reply, dd_string path);
dd_status ui_reply_node(ui_reply* reply, const ui_access_node* node);

/* The bytes of text the reply still takes. */
size_t ui_reply_room(const ui_reply* reply);

#ifdef __cplusplus
}
#endif

#endif

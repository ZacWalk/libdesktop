// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the vocabulary of ui, the views layer (docs/ui.md): the kinds a definition names, the edges slots and
// docked children take, the flags a control starts with and the bits ui keeps of it, alignment, transitions, where an
// event came from, the roles the snapshot gives, cursors, faces and text styles, colours, and the keys. Every other
// ui header includes this one. C17 that also compiles as C++.

#ifndef LIBDESKTOP_UI_TYPES_H
#define LIBDESKTOP_UI_TYPES_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* A window's ui: the block platform gives each native window (window.h). */
typedef struct ui_window ui_window;

/* The header of a view's block, its first member (def.h). */
typedef struct ui_view ui_view;

/* What a view hears, and the buffers it answers a query into (event.h). */
typedef struct ui_event ui_event;
typedef struct ui_reply ui_reply;

/* A view's one callback. It returns UI_DEFAULT, UI_DONE or UI_ANSWERED (event.h), and runs under the three rules:
   on the window's thread, from the loop, never inside its own call - inside another callback only to answer a query,
   and never while it answers one itself (event.h); with the view's block alive until its closed event, a view closed
   during its own callback closing after it; and with no worker touching a block or a bound record, since a worker
   posts. app is what the view was shown with. */
typedef uint32_t ui_view_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

/* A window's own callback, which hears what its views pass on (UI_DEFAULT): a command or a key none of them took, and
   the window's own life - a close asked for, a scale, a theme. Under the same rules. */
typedef uint32_t ui_window_fn(void* app, ui_window* w, const ui_event* e, ui_reply* reply);

/* ---- Kinds ---------------------------------------------------------------------------------------------------- */

/* What a row of a definition is. The enum is closed: a value from a definition becomes a ui_kind only through
   ui_kind_from_u16. Zero is no kind, so a zeroed row is caught when its view is shown. Every kind but the layout kinds
   and UI_SPACER needs a state struct in the block (controls.h names each); the layout kinds need one only where they
   are named by an id, draw a ground or a border, or move. */
typedef enum ui_kind
{
	/* Layout */
	UI_ROW = 1, /* its children side by side, from the start edge */
	UI_COLUMN,  /* its children one above another */
	UI_GRID,    /* its children in rows of `columns` cells, row by row */
	UI_DOCK,    /* each child takes the edge its `dock` names, in order; UI_FILL children share what is left */
	UI_SPLIT,   /* two children and a bar between them that the pointer drags */
	UI_SWITCH,  /* one of its children shows: its state's `shown` */
	UI_SCROLL,  /* one child, as large as it asks, scrolled within the room it is given */
	UI_REPEAT,  /* one child, its element, laid out once for each element of a bounded array in the block */
	/* Plain */
	UI_LABEL,     /* text: a literal, a string id, its buffer, or a bound text */
	UI_MARKDOWN,  /* Markdown, drawn: headings, emphasis, code, lists, quotes, links */
	UI_ICON,      /* one glyph of the icon font */
	UI_PICTURE,   /* a texture, video frame, or bound pixels, fitted to its bounds */
	UI_SEPARATOR, /* a line across its parent's main axis */
	UI_SPACER,    /* room and nothing else */
	UI_BUTTON,    /* a press: push, icon, toggle, split, menu, flat, link (controls.h) */
	UI_CHECK,     /* a box (checked, unchecked or mixed), an on/off switch or one radio button (UI_CHECK_*) */
	UI_RADIO,     /* one choice of its children, each a UI_LABEL whose id is the choice */
	UI_SLIDER,    /* a value between min and max, in steps */
	UI_PROGRESS,  /* a value between min and max, or work of unknown length */
	/* Entry */
	UI_EDIT,     /* one or more lines of text, with completion, validation, or scrolling (UI_EDIT_MULTILINE) */
	UI_NUMBER,   /* a number typed or stepped, held to min, max and step */
	UI_DROPDOWN, /* one choice of a list that drops down: its children, or a binding's records */
	UI_COLOR,    /* a colour, picked in a popup */
	/* Navigation and commands */
	UI_TABS,       /* a strip of tabs: its children, or a bounded array of ui_tab_item */
	UI_BREADCRUMB, /* a path of segments, each with its children's menu, typed into as a path */
	UI_COMMANDS,   /* buttons for a command group; what does not fit goes to "More" */
	UI_MENU_BAR,   /* the titles of a menu bar, each opening its menu */
	UI_MENU,       /* the rows of a menu or a list in a popup: ui's own popups show it */
	/* Collections, bound (bind.h) */
	UI_LIST,       /* records in rows, or in a tree that opens and closes (UI_LIST_TREE) */
	UI_TABLE,      /* records in rows of columns, sorted and sized by the user */
	UI_TILES,      /* records in tiles, in sections, with a minimap */
	UI_PROPERTIES, /* records as names and values, in groups */
	/* Documents, bound */
	UI_CODE, /* a text buffer, edited: gutters, decorations, a minimap, find, completion */
	UI_DIFF, /* two text buffers and the hunks between them */
	UI_HEX,  /* bytes as hexadecimal and text */
	/* Pictures */
	UI_VIEWER, /* a picture that zooms, pans, compares and projects panoramas */
	/* Charts, forms and the canvas */
	UI_CHART, /* bound records as a line, area, bar, candle, pie, histogram, timeline or spectrum chart */
	UI_FORM,  /* the fields of a bound struct, each checked against its range and capacity */
	UI_CANVAS /* the application's own drawing: a paint event with a recorder, its raw input, a step */
} ui_kind;

enum
{
	/* One past the last kind: a table indexed by kind has this many entries, its first unused. */
	UI_KIND_COUNT = UI_CANVAS + 1
};

/* The kind a definition's row names, or false where it names none. */
static inline bool ui_kind_from_u16(uint16_t value, ui_kind* out)
{
	if (value < (uint16_t)UI_ROW || value >= (uint16_t)UI_KIND_COUNT)
	{
		return false;
	}
	*out = (ui_kind)value;
	return true;
}

/* ---- Edges ---------------------------------------------------------------------------------------------------- */

/* The edge a slot docks to (window.h), and a child of UI_DOCK. Slots and children take their edges in the order they
   are listed, each from what those before it left; UI_FILL takes what is left at the end, and is what zero says.
   UI_OVER is for a dock's child alone: it lies over all of the dock's room and takes none of it, so showing and hiding
   it moves nothing, and it draws over, and the pointer finds it before, the children listed before it. */
typedef enum ui_dock
{
	UI_FILL = 0,
	UI_TOP,
	UI_BOTTOM,
	UI_LEFT,
	UI_RIGHT,
	UI_OVER
} ui_dock;

/* ---- Flags ---------------------------------------------------------------------------------------------------- */

/* ui_def.flags: how a control starts. ui_control.flags carries them while the view is shown: the application changes
   UI_HIDDEN, UI_DISABLED and UI_READ_ONLY (ui_show, ui_enable, or by writing them and calling ui_update); the rest are
   read from the definition. */
enum
{
	UI_HIDDEN = 0x00000001,     /* takes no room, draws nothing, hears nothing; nor does what it holds */
	UI_DISABLED = 0x00000002,   /* draws dimmed and takes no input; nor does what it holds */
	UI_FOCUSABLE = 0x00000004,  /* takes the keyboard, though its kind does not by itself: a label, a canvas */
	UI_NO_FOCUS = 0x00000008,   /* never takes the keyboard, though its kind would: a toolbar's button */
	UI_CLIP = 0x00000010,       /* what it holds is clipped to its bounds */
	UI_PANEL = 0x00000020,      /* draws the panel's ground behind it, its corners rounded */
	UI_BORDER = 0x00000040,     /* draws a border round it */
	UI_WRAP = 0x00000080,       /* a label's text wraps; a row's or a repeat's children wrap onto more lines */
	UI_SELECTABLE = 0x00000100, /* a label's text can be selected and copied */
	UI_READ_ONLY = 0x00000200,  /* an entry or a document shows, selects and copies, and never changes */
	UI_PASSWORD = 0x00000400,   /* an edit shows a dot for each character, and copies nothing */
	UI_PRIMARY = 0x00000800,    /* the view's default button: Enter presses it, and it is drawn in the accent */
	UI_CANCEL = 0x00001000,     /* Escape presses it */
	UI_DROP = 0x00002000,       /* takes what is dropped on it: the view hears UI_EV_DROP */
	UI_DRAG = 0x00004000,       /* what it holds can be dragged out: the view is asked UI_Q_DRAG */
	UI_DECORATIVE = 0x00008000, /* left out of the snapshot: neither the agent nor a screen reader sees it */
	UI_CAPTION = 0x00010000,    /* a drawn caption: dragging it moves the window, a double click maximises it */
	UI_TOOLTIP = 0x00020000,    /* the view is asked UI_Q_TOOLTIP when the pointer rests on it */
	UI_REQUIRED = 0x00040000,   /* an entry or a form field that may not be left empty */
	UI_POINTER =
		0x00080000, /* tiles report item hover; a view's root row hears UI_EV_POINTER (id 0) as the pointer moves over it, leaves it,
	                  or turns the wheel unhandled */
	UI_CHROME = 0x00100000,            /* a layout box fills its bounds with the theme's bar colour */
	UI_TILE_CAPTIONS = 0x00200000,     /* UI_TILES draws its titles over picture-only templates, on demand for photos */
	UI_SPLIT_RATIO = 0x00400000,       /* UI_SPLIT keeps its position as a fraction of the room between both panes */
	UI_EDIT_LIGHT = 0x00800000,        /* UI_EDIT uses the light palette even on a dark toolbar */
	UI_BUTTON_ICON_ONLY = 0x01000000,  /* a button presents just its icon but keeps its accessible name */
	UI_SCROLL_SPLIT_RAIL = 0x02000000, /* a leading scroll, list or tree shares its horizontal splitter's rail */
	UI_CHART_HIDE_AXES = 0x04000000,   /* a chart lets the plot take the room used by the axes and their labels */
	UI_TILE_TITLE_HEADINGS = 0x08000000, /* tiles use padded title headings without a count */
	UI_SCROLL_FIT =
		0x10000000, /* one child of a scrolled column gives up height to its primary siblings, down to half */
	UI_SCROLL_DETAIL =
		0x20000000, /* a sibling scrolls at its natural height without affecting the fitting child's budget */
	UI_LIST_LINKS = 0x40000000 /* a list's rows open on one click, without selecting on pointer down or right-click */
};

/* A list, tree or hex dump measures to its content and scrolls with its enclosing UI_SCROLL. */
#define UI_SCROLL_CONTENT UINT32_C(0x80000000)

/* ui_control.live: what ui keeps of a control as it is used. Written by ui alone. */
enum
{
	UI_HOT = 0x0001,      /* the pointer is over it */
	UI_PRESSED = 0x0002,  /* a press began on it and holds the pointer */
	UI_FOCUSED = 0x0004,  /* it has the keyboard */
	UI_OPEN = 0x0008,     /* a popup it owns is open: a menu, a list, a picker */
	UI_DIRTY = 0x0010,    /* it is to be drawn again */
	UI_RELAYOUT = 0x0020, /* its size may have changed: its view is laid out again */
	UI_SHOWN = 0x0040,    /* it was laid out and shows */
	UI_INVALID = 0x0080,  /* the view refused its value (UI_Q_VALIDATE) */
	UI_MOVING = 0x0100    /* a transition of it is running */
};

/* ---- Alignment ------------------------------------------------------------------------------------------------ */

/* ui_def.align: where a control lies across its parent's axis (the low four bits), and, for a layout kind, where its
   children lie along its own axis, or, for a label, where its text lies (the next four). */
enum
{
	UI_ALIGN_AUTO = 0x00, /* its parent's: stretched across a column, centred across a row */
	UI_ALIGN_START = 0x01,
	UI_ALIGN_CENTRE = 0x02,
	UI_ALIGN_END = 0x03,
	UI_ALIGN_STRETCH = 0x04,
	UI_ALIGN_MASK = 0x0F,
	UI_JUSTIFY_START = 0x00,
	UI_JUSTIFY_CENTRE = 0x10,
	UI_JUSTIFY_END = 0x20,
	UI_JUSTIFY_BETWEEN = 0x30, /* the room left goes between its children */
	UI_JUSTIFY_MASK = 0xF0
};

/* ---- Transitions ---------------------------------------------------------------------------------------------- */

/* ui_def.motion and ui_slot.motion: what animates, and by which curve, when a control or a slot's view is shown or
   hidden, when a view is swapped into a slot, and when a control's bounds change. Its duration is ui_def.duration, or
   the theme's where that is 0. A window not yet ticked has no clock, and takes every end at once. */
enum
{
	UI_MOTION_FADE = 0x0001,  /* opacity, from 0 as it shows and to 0 as it hides; views swapped cross-fade */
	UI_MOTION_SLIDE = 0x0002, /* slides in from, and out to, the edge it lies against */
	UI_MOTION_MOVE = 0x0004,  /* glides to where layout moves it */
	UI_MOTION_SIZE = 0x0008,  /* grows and shrinks to the size layout gives it */
	UI_MOTION_PROPERTIES = 0x00FF,
	UI_CURVE_EASE_OUT = 0x0000, /* fast, then slower: what comes into view; the default */
	UI_CURVE_LINEAR = 0x0100,
	UI_CURVE_EASE_IN = 0x0200,
	UI_CURVE_EASE_IN_OUT = 0x0300,
	UI_CURVE_MASK = 0x0F00
};

/* ---- Where an event came from --------------------------------------------------------------------------------- */

/* ui_event.via, ui_input.via and ui_action.via. */
typedef enum ui_via
{
	UI_VIA_NONE = 0, /* ui itself: a view's life, a timer, a query */
	UI_VIA_POINTER,  /* a mouse or a touchpad */
	UI_VIA_KEY,      /* the keyboard: a key, a chord, a mnemonic */
	UI_VIA_TOUCH,    /* a finger or a pen */
	UI_VIA_AGENT,    /* the agent's tools (agent.h) */
	UI_VIA_ACCESS,   /* a screen reader, through the platform's accessibility provider */
	UI_VIA_TEST      /* a test, through ui_window_act */
} ui_via;

/* ---- Roles ---------------------------------------------------------------------------------------------------- */

/* What a node of the snapshot is to the agent and a screen reader. A kind gives its control's role; a style may refine
   it (a toggle button, a menu button). */
typedef enum ui_role
{
	UI_ROLE_NONE = 0,
	UI_ROLE_WINDOW,
	UI_ROLE_PANE, /* a view */
	UI_ROLE_GROUP,
	UI_ROLE_TEXT,
	UI_ROLE_HEADING,
	UI_ROLE_LINK,
	UI_ROLE_IMAGE,
	UI_ROLE_SEPARATOR,
	UI_ROLE_BUTTON,
	UI_ROLE_TOGGLE_BUTTON,
	UI_ROLE_SPLIT_BUTTON,
	UI_ROLE_MENU_BUTTON,
	UI_ROLE_CHECK_BOX,
	UI_ROLE_RADIO_GROUP,
	UI_ROLE_RADIO,
	UI_ROLE_SWITCH,
	UI_ROLE_SLIDER,
	UI_ROLE_PROGRESS,
	UI_ROLE_EDIT,
	UI_ROLE_SPIN_BOX,
	UI_ROLE_COMBO_BOX,
	UI_ROLE_COLOR_WELL,
	UI_ROLE_TAB_LIST,
	UI_ROLE_TAB,
	UI_ROLE_BREADCRUMB,
	UI_ROLE_TOOLBAR,
	UI_ROLE_MENU_BAR,
	UI_ROLE_MENU,
	UI_ROLE_MENU_ITEM,
	UI_ROLE_LIST,
	UI_ROLE_LIST_ITEM,
	UI_ROLE_TABLE,
	UI_ROLE_ROW,
	UI_ROLE_CELL,
	UI_ROLE_COLUMN_HEADER,
	UI_ROLE_TREE,
	UI_ROLE_TREE_ITEM,
	UI_ROLE_SECTION,
	UI_ROLE_DOCUMENT,
	UI_ROLE_SCROLL_PANE,
	UI_ROLE_SPLITTER,
	UI_ROLE_DIALOG,
	UI_ROLE_TOOLTIP,
	UI_ROLE_CHART,
	UI_ROLE_FORM,
	UI_ROLE_VIDEO,
	UI_ROLE_CANVAS,
	UI_ROLE_CAPTION
} ui_role;

enum
{
	UI_ROLE_COUNT = UI_ROLE_CAPTION + 1
};

/* ---- Cursors -------------------------------------------------------------------------------------------------- */

/* The pointer's shape, which ui asks the host for (host.h). */
typedef enum ui_cursor
{
	UI_CURSOR_ARROW = 0,
	UI_CURSOR_NONE, /* hidden */
	UI_CURSOR_LINK, /* the pointing hand */
	UI_CURSOR_TEXT, /* the I-beam */
	UI_CURSOR_CROSS,
	UI_CURSOR_MOVE,     /* four arrows */
	UI_CURSOR_SIZE_H,   /* left and right: a column's or a vertical splitter's edge */
	UI_CURSOR_SIZE_V,   /* up and down */
	UI_CURSOR_GRAB,     /* an open hand: it can be dragged */
	UI_CURSOR_GRABBING, /* a closed hand: it is being dragged */
	UI_CURSOR_ZOOM_IN,
	UI_CURSOR_ZOOM_OUT,
	UI_CURSOR_WAIT,
	UI_CURSOR_NO /* what is dragged cannot land here */
} ui_cursor;

enum
{
	UI_CURSOR_COUNT = UI_CURSOR_NO + 1
};

/* ---- Faces and text styles ------------------------------------------------------------------------------------ */

/* The fonts a window sets its text in, which the host makes at the window's scale (host.h). */
typedef enum ui_face
{
	UI_FACE_BODY = 0,
	UI_FACE_SMALL,
	UI_FACE_TITLE,       /* a heading */
	UI_FACE_MEGA,        /* the largest */
	UI_FACE_CODE,        /* fixed pitch */
	UI_FACE_ICONS,       /* the icon font, at the body's size */
	UI_FACE_SMALL_ICONS, /* the icon font, smaller */
	UI_FACE_HEADING_1,   /* Markdown's headings */
	UI_FACE_HEADING_2,
	UI_FACE_HEADING_3
} ui_face;

enum
{
	UI_FACE_COUNT = UI_FACE_HEADING_3 + 1
};

/* A label's style (ui_def.style of UI_LABEL): its face and its colour. */
typedef enum ui_text_style
{
	UI_TEXT_BODY = 0,
	UI_TEXT_MUTED,   /* the body face in the muted colour */
	UI_TEXT_SMALL,   /* the small face, muted */
	UI_TEXT_HEADING, /* the title face */
	UI_TEXT_MEGA,
	UI_TEXT_CODE,
	UI_TEXT_STRONG, /* the body face in the text colour, bold where the host has it */
	UI_TEXT_LINK,   /* the link colour: a press is UI_EV_PRESS */
	UI_TEXT_ERROR,  /* the error colour */
	UI_TEXT_BADGE   /* small, on the badge's ground: a count, a tag */
} ui_text_style;

enum
{
	UI_TEXT_STYLE_COUNT = UI_TEXT_BADGE + 1
};

enum
{
	UI_ICON_RECORD = 1 /* in a template, use the record's optional rating (repeat) and colour */
};

enum
{
	UI_PICTURE_ICON_FALLBACK = 1, /* template UI_PICTURE: use the icon supplied in its picture reply when needed */
	UI_PICTURE_STACK = 2,         /* template UI_PICTURE: field is a count (up to three), height is the square side */
	UI_PICTURE_VIDEO = 3          /* UI_PICTURE: video surface with UI_ROLE_VIDEO, no UI_Q_PICTURE query */
};

enum
{
	UI_LIST_ROUNDED = 1,    /* UI_LIST style: inset, rounded row selection, hover and focus */
	UI_LIST_DISCLOSURE = 2, /* UI_USE_HAS_CHILDREN rows: the template icon expands or collapses the row */
	UI_LIST_TREE = 4        /* UI_LIST style: tree mode (with UI_USE_PARENT / UI_USE_DEPTH) */
};

/* ---- Colour --------------------------------------------------------------------------------------------------- */

/* A colour packed as 0xAABBGGRR, red in the low byte, as draw_color_from_color32 reads it. In a theme and in a
   template, zero is "the default". */
typedef uint32_t ui_color;

/* ---- Keys ----------------------------------------------------------------------------------------------------- */

/* A key is a letter's or a digit's upper-case ASCII code - 'O', '7' - or one of these; a chord is a key with
   modifiers, UI_MOD_CTRL | 'O', in 16 bits. The platform reports keys so, whatever the keyboard's layout. */
enum
{
	UI_KEY_NONE = 0,
	UI_KEY_BACKSPACE = 0x08,
	UI_KEY_TAB = 0x09,
	UI_KEY_ENTER = 0x0D,
	UI_KEY_SHIFT = 0x10,
	UI_KEY_CONTROL = 0x11,
	UI_KEY_ALT = 0x12,
	UI_KEY_PAUSE = 0x13,
	UI_KEY_CAPS_LOCK = 0x14,
	UI_KEY_ESCAPE = 0x1B,
	UI_KEY_SPACE = 0x20,
	UI_KEY_PAGE_UP = 0x21,
	UI_KEY_PAGE_DOWN = 0x22,
	UI_KEY_END = 0x23,
	UI_KEY_HOME = 0x24,
	UI_KEY_LEFT = 0x25,
	UI_KEY_UP = 0x26,
	UI_KEY_RIGHT = 0x27,
	UI_KEY_DOWN = 0x28,
	UI_KEY_INSERT = 0x2D,
	UI_KEY_DELETE = 0x2E,
	UI_KEY_APPS = 0x5D,     /* the menu key */
	UI_KEY_NUMPAD_0 = 0x60, /* the keypad's 0 to 9 are 0x60 to 0x69 */
	UI_KEY_MULTIPLY = 0x6A,
	UI_KEY_ADD = 0x6B,
	UI_KEY_SUBTRACT = 0x6D,
	UI_KEY_DECIMAL = 0x6E,
	UI_KEY_DIVIDE = 0x6F,
	UI_KEY_F1 = 0x70, /* F1 to F12 are 0x70 to 0x7B */
	UI_KEY_F12 = 0x7B,
	UI_KEY_NUM_LOCK = 0x90,
	UI_KEY_SCROLL_LOCK = 0x91,
	UI_KEY_SEMICOLON = 0xBA,
	UI_KEY_EQUALS = 0xBB,
	UI_KEY_COMMA = 0xBC,
	UI_KEY_MINUS = 0xBD,
	UI_KEY_PERIOD = 0xBE,
	UI_KEY_SLASH = 0xBF,
	UI_KEY_GRAVE = 0xC0,
	UI_KEY_LEFT_BRACKET = 0xDB,
	UI_KEY_BACKSLASH = 0xDC,
	UI_KEY_RIGHT_BRACKET = 0xDD,
	UI_KEY_QUOTE = 0xDE,
	UI_KEY_MASK = 0x00FF,

	/* Modifiers, above the key so that a chord is one number: one enumeration with the keys, so that a chord is
	   written UI_MOD_CTRL | 'O' or UI_MOD_SHIFT | UI_KEY_DELETE without mixing two. */
	UI_MOD_SHIFT = 0x0100,
	UI_MOD_CTRL = 0x0200,
	UI_MOD_ALT = 0x0400,
	UI_MOD_META = 0x0800,   /* Command on macOS, the Windows key elsewhere */
	UI_MOD_REPEAT = 0x1000, /* the key was held, and the keyboard repeated it */
	UI_MOD_ALTGR = 0x2000,  /* the key types a character through the layout's AltGr: text, not a chord */
	UI_MOD_MASK = 0x0F00    /* the modifiers a chord compares */
};

#ifdef __cplusplus
}
#endif

#endif

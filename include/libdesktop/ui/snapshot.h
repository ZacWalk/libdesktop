// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the semantic snapshot, and acting on what it names. Everything is derived from the definitions: a control's
// kind gives its role, its label its name, its state its value; a collection's rows are read through its field table,
// and commands from the command table. The snapshot is one packed block (dd.h), which UI Automation, the agent and
// tests read; ui_window_act presses, sets, selects and scrolls what a node names, through the same events as input.
// C17 that also compiles as C++.

#ifndef LIBDESKTOP_UI_SNAPSHOT_H
#define LIBDESKTOP_UI_SNAPSHOT_H

#include "libdesktop/ui/window.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ui_snapshot_node.state: what a node is now. */
enum
{
	UI_STATE_DISABLED = 0x0001,
	UI_STATE_FOCUSABLE = 0x0002,
	UI_STATE_FOCUSED = 0x0004,
	UI_STATE_CHECKABLE = 0x0008,
	UI_STATE_CHECKED = 0x0010,
	UI_STATE_MIXED = 0x0020,
	UI_STATE_SELECTED = 0x0040,
	UI_STATE_EXPANDABLE = 0x0080,
	UI_STATE_EXPANDED = 0x0100,
	UI_STATE_READ_ONLY = 0x0200,
	UI_STATE_REQUIRED = 0x0400,
	UI_STATE_INVALID = 0x0800,
	UI_STATE_BUSY = 0x1000,        /* work of unknown length: an indeterminate progress */
	UI_STATE_MODAL = 0x2000,       /* a modal dialog */
	UI_STATE_BLOCKED = 0x4000,     /* under a modal dialog: it takes no input */
	UI_STATE_PRIMARY = 0x8000,     /* the view's default button */
	UI_STATE_SCROLLABLE = 0x10000, /* it holds more than it shows */
	UI_STATE_OFFSCREEN = 0x20000,  /* a record listed, but scrolled out of view */
	UI_STATE_PASSWORD = 0x40000,
	UI_STATE_MULTILINE = 0x80000
};

/* ui_snapshot_node.actions: what ui_window_act may do to it. */
enum
{
	UI_CAN_PRESS = 0x0001,
	UI_CAN_TOGGLE = 0x0002,
	UI_CAN_FOCUS = 0x0004,
	UI_CAN_SET_TEXT = 0x0008,
	UI_CAN_SET_VALUE = 0x0010,
	UI_CAN_SELECT = 0x0020,
	UI_CAN_EXPAND = 0x0040,
	UI_CAN_COLLAPSE = 0x0080,
	UI_CAN_SCROLL = 0x0100,
	UI_CAN_OPEN = 0x0200,
	UI_CAN_RENAME = 0x0400,
	UI_CAN_DISMISS = 0x0800, /* a popup, a dialog, a tab */
	UI_CAN_CONTEXT = 0x1000  /* it has a context menu */
};

/* One node: a view, a control, a record a collection shows, a row of a menu, a part of a canvas. A record of a packed
   block: fixed-width fields, largest first. */
typedef struct ui_snapshot_node
{
	uint64_t key;     /* a record's key in its control, a menu row's item; 0 */
	uint64_t state;   /* UI_STATE_* */
	uint64_t actions; /* UI_CAN_* */
	double value;     /* a number it holds: a slider's, a progress's, a check's 0, 1 or 2 */
	double min;       /* the range of value, where it has one; both 0 otherwise */
	double max;
	dd_ref name; /* what it is called: its label, a record's title */
	dd_ref text; /* the text it holds or shows as its value: an edit's, a label's, a document's lines in view */
	dd_ref hint; /* what is said after its name: its keys, its tooltip, why it is disabled */
	int32_t x;   /* its bounds in its surface's pixels, clipped to what shows */
	int32_t y;
	int32_t width;
	int32_t height;
	uint32_t parent;   /* its parent node's index; UINT32_MAX for a root */
	uint32_t children; /* the nodes below it: its subtree is the next `children` nodes */
	uint32_t role;     /* ui_role */
	uint32_t kind;     /* ui_kind; 0 for a view, a record, a row */
	uint32_t view;     /* the view's number in the window (ui_view.index), which ui_action names */
	uint32_t id;       /* the control's id in its view; 0 for the view itself */
	uint32_t command;  /* the command it runs; 0 */
	uint32_t surface;  /* 0: the window; else its popup */
} ui_snapshot_node;

enum
{
	UI_SNAPSHOT_MAGIC = 0x50414E53, /* "SNAP" */
	UI_SNAPSHOT_VERSION = 1
};

/* A window's snapshot: its nodes in tree order, which is Tab order for those that take the keyboard. */
typedef struct ui_snapshot
{
	dd_block block;
	dd_span nodes;   /* ui_snapshot_node */
	dd_ref title;    /* the window's: its tables' name */
	uint32_t focus;  /* the index of the node with the keyboard; UINT32_MAX: none */
	uint32_t views;  /* views shown */
	uint64_t serial; /* the frame it describes */
} ui_snapshot;

/* The window's snapshot, packed through pack (dd.h): the caller's buffer, then its allocator. A collection's records
   are its records that show and those about them, with their count in its node's value; a canvas's parts are its
   answer to UI_Q_SNAPSHOT. The window's scratch arena holds the draft. DD_TOO_SMALL, with pack->needed, where the pack
   has no allocator and the buffer is short; DD_NO_MEMORY where the allocator or the scratch refused. */
dd_status ui_window_snapshot(ui_window* w, dd_pack* pack, const ui_snapshot** out);

/* A snapshot's nodes, in tree order: its array of them and how many. */
typedef struct ui_snapshot_node_list
{
	const ui_snapshot_node* p;
	size_t len;
} ui_snapshot_node_list;

/* The nodes of a snapshot, valid as long as it is; empty for a null snapshot or a block that holds none. */
ui_snapshot_node_list ui_snapshot_nodes(const ui_snapshot* snapshot);

/* A node's text, valid as long as the snapshot is; empty for a ref outside it. */
dd_string ui_snapshot_string(const ui_snapshot* snapshot, dd_ref ref);

/* A role's name, as the agent's tools and the tests print it: lower case, one word ("button", "menu_item"). Static.
   Empty for a number that is no role. */
dd_string ui_role_name(uint32_t role);

/* ---- Acting on a node ----------------------------------------------------------------------------------------- */

typedef enum ui_action_kind
{
	UI_DO_PRESS = 1, /* a button's press, a link's, a command's (command), a menu row's */
	UI_DO_TOGGLE,    /* a check's, a switch's, a toggle button's: number, or the other state where it is negative */
	UI_DO_FOCUS,
	UI_DO_SET_TEXT,  /* an entry's text: text, then committed as Enter would */
	UI_DO_SET_VALUE, /* a slider's, a number's, a progress's: number, held to its range and step */
	UI_DO_SELECT,    /* a choice by its id (number), a tab, a record by key - added to the selection with extend */
	UI_DO_EXPAND,    /* a branch, a dropdown, a menu; an edit's completions, listed for the text it holds */
	UI_DO_COLLAPSE,
	UI_DO_SCROLL,  /* by delta, in dips; to a record with key */
	UI_DO_OPEN,    /* a record, as a double click opens it */
	UI_DO_RENAME,  /* a record, to text */
	UI_DO_DISMISS, /* a popup, a dialog (its UI_CANCEL), a tab (UI_EV_CLOSE) */
	UI_DO_CONTEXT  /* a control's or a record's context menu, as the menu key asks for it */
} ui_action_kind;

/* What ui_window_act does to the node it names: a control by its view's number and its id, a record of it by key. */
typedef struct ui_action
{
	uint32_t kind; /* ui_action_kind */
	uint32_t via;  /* UI_VIA_AGENT, UI_VIA_ACCESS or UI_VIA_TEST: what the events it makes carry */
	uint32_t view; /* ui_view.index, as the snapshot gives it */
	uint32_t id;   /* the control; 0: the view */
	uint64_t key;  /* a record, a line; 0 */
	double number;
	dd_string text; /* valid for the call */
	ld_pointf delta;
	uint32_t command; /* UI_DO_PRESS of a command, where id is 0 */
	uint32_t extend;  /* UI_DO_SELECT: 1 adds to the selection, rather than replacing it */
} ui_action;

/* Does an action, through the same events as input: the view hears what the control means, via the action's via.
   DD_NOT_FOUND for no such view, control or record; DD_ACCESS_DENIED for one that is disabled, hidden or blocked by a
   modal dialog; DD_UNSUPPORTED for an action its kind does not take; DD_INVALID_ARGUMENT for a value it refuses. */
dd_status ui_window_act(ui_window* w, const ui_action* action);

#ifdef __cplusplus
}
#endif

#endif

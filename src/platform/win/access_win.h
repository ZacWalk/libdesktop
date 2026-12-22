// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the UI Automation provider's internals, shared by access_win.c (a window's tree: the generations made from
// its ui's snapshots, the events between them and the window's attachment) and uia_provider_win.c (the COM objects
// clients read the tree through). Internal to the Windows backend; C17.

#ifndef LIBDESKTOP_PLATFORM_WIN_ACCESS_WIN_H
#define LIBDESKTOP_PLATFORM_WIN_ACCESS_WIN_H

#include "win_internal.h"

#include <oleauto.h>

typedef struct uia_tree uia_tree;
typedef struct uia_el uia_el;

/* A node's id: its surface, its view's number, its control's id and its record's key, mixed, so that it names the same
   node from one snapshot to the next. Never 0, which is the root's. */
typedef uint64_t uia_id;

/* A node of a generation: what its snapshot record says, its strings in the snapshot the generation holds, its bounds
   in the window's client pixels, and its neighbours by id, 0 for none. */
typedef struct uia_node
{
	uia_id id;
	uia_id parent;
	uia_id first_child;
	uia_id last_child;
	uia_id next;
	uia_id prev;
	uint32_t role;    /* ui_role */
	uint64_t state;   /* UI_STATE_* */
	uint64_t actions; /* UI_CAN_* */
	uint32_t view;    /* what ui_action names it by */
	uint32_t control;
	uint64_t key;
	uint32_t command;
	ld_rect bounds;
	dd_string name;
	dd_string value; /* the text it holds */
	dd_string hint;
	double number;
	double number_min;
	double number_max;
} uia_node;

/* The tree's lock. Its generation, its root and whether it is attached are read and changed under it; the lookups below
   are for a caller that holds it. */
void uia_lock(uia_tree* t);
void uia_unlock(uia_tree* t);
/* A reference is the window's for as long as it is attached, and each element holds one for as long as it lives. */
void uia_retain(uia_tree* t);
void uia_release(uia_tree* t);
/* The window the tree is attached to; it never changes. */
HWND uia_window(const uia_tree* t);
/* Asks the window's ui to do an action, from any thread: pf_access_post copies it. */
dd_status uia_post(const uia_tree* t, const ui_action* action);
/* The root element, made on the first ask and kept by the tree while it is attached: returns an owned reference that
   the caller releases, or null once detached. */
uia_el* uia_root_el(uia_tree* t);

bool uia_alive(const uia_tree* t);
const uia_node* uia_find(const uia_tree* t, uia_id id);
uia_id uia_root_child(const uia_tree* t, bool last);
/* The node under a point in the window's client pixels: the deepest, the last in tree order; 0 for none. */
uia_id uia_hit(const uia_tree* t, ld_point at);
uia_id uia_focused(const uia_tree* t);
/* The generations the windows' trees have made, to which a snapshot that changes nothing a client sees adds none: a
   test's count. The loop's thread. */
uint32_t win_access_generations(void);
/* Whether a node has the keyboard. */
bool uia_has_focus(const uia_tree* t, const uia_node* n);

/* What a role is to UI Automation: whether it holds a value, and whether it holds a range. */
bool uia_has_value(uint32_t role);
bool uia_has_range(uint32_t role);
/* A runtime id as UI Automation takes one: its first count parts; a count of 0 is none. */
typedef struct uia_runtime
{
	int part[3];
	int count;
} uia_runtime;

/* The runtime id of a node: UI Automation's append marker, then the id's two halves. */
uia_runtime uia_runtime_id(uia_id id);
/* A BSTR of UTF-8 text; null where none can be had. */
BSTR uia_bstr(dd_string text);

/* UI Automation's identifiers - patterns, events, properties and control types - by the numbers it documents.
   UIAutomationClient.h defines its own as const objects, which in C have external linkage, so a program may include it
   in one translation unit only; that is the application's to choose, and the backend includes it nowhere. */
enum
{
	ACCESS_PATTERN_INVOKE = 10000,
	ACCESS_PATTERN_VALUE = 10002,
	ACCESS_PATTERN_RANGE_VALUE = 10003,
	ACCESS_PATTERN_TOGGLE = 10015,
	ACCESS_EVENT_AUTOMATION_FOCUS_CHANGED = 20005,
	ACCESS_PROP_CONTROL_TYPE = 30003,
	ACCESS_PROP_NAME = 30005,
	ACCESS_PROP_HAS_KEYBOARD_FOCUS = 30008,
	ACCESS_PROP_IS_KEYBOARD_FOCUSABLE = 30009,
	ACCESS_PROP_IS_ENABLED = 30010,
	ACCESS_PROP_HELP_TEXT = 30013,
	ACCESS_PROP_IS_CONTROL_ELEMENT = 30016,
	ACCESS_PROP_IS_CONTENT_ELEMENT = 30017,
	ACCESS_PROP_IS_PASSWORD = 30019,
	ACCESS_PROP_VALUE_VALUE = 30045,
	ACCESS_PROP_RANGE_VALUE_VALUE = 30047,
	ACCESS_PROP_TOGGLE_TOGGLE_STATE = 30086,
	ACCESS_CONTROL_BUTTON = 50000,
	ACCESS_CONTROL_CHECK_BOX = 50002,
	ACCESS_CONTROL_COMBO_BOX = 50003,
	ACCESS_CONTROL_EDIT = 50004,
	ACCESS_CONTROL_HYPERLINK = 50005,
	ACCESS_CONTROL_IMAGE = 50006,
	ACCESS_CONTROL_LIST_ITEM = 50007,
	ACCESS_CONTROL_LIST = 50008,
	ACCESS_CONTROL_MENU = 50009,
	ACCESS_CONTROL_MENU_BAR = 50010,
	ACCESS_CONTROL_MENU_ITEM = 50011,
	ACCESS_CONTROL_PROGRESS_BAR = 50012,
	ACCESS_CONTROL_RADIO_BUTTON = 50013,
	ACCESS_CONTROL_SLIDER = 50015,
	ACCESS_CONTROL_SPINNER = 50016,
	ACCESS_CONTROL_TAB = 50018,
	ACCESS_CONTROL_TAB_ITEM = 50019,
	ACCESS_CONTROL_TEXT = 50020,
	ACCESS_CONTROL_TOOL_BAR = 50021,
	ACCESS_CONTROL_TOOL_TIP = 50022,
	ACCESS_CONTROL_TREE = 50023,
	ACCESS_CONTROL_TREE_ITEM = 50024,
	ACCESS_CONTROL_GROUP = 50026,
	ACCESS_CONTROL_DATA_ITEM = 50029,
	ACCESS_CONTROL_DOCUMENT = 50030,
	ACCESS_CONTROL_SPLIT_BUTTON = 50031,
	ACCESS_CONTROL_WINDOW = 50032,
	ACCESS_CONTROL_PANE = 50033,
	ACCESS_CONTROL_HEADER_ITEM = 50035,
	ACCESS_CONTROL_TABLE = 50036,
	ACCESS_CONTROL_TITLE_BAR = 50037,
	ACCESS_CONTROL_SEPARATOR = 50038
};

/* What a structure event says of its node, as the tree raises it. */
typedef enum access_structure
{
	ACCESS_CHILD_ADDED = 1,
	ACCESS_CHILD_REMOVED,
	ACCESS_CHILDREN_INVALIDATED
} access_structure;

/* The COM side, in uia_provider_win.c: the only file that calls UI Automation. An element is a node of a tree, or its
   root, and it holds a reference to its tree. Elements and trees are the process heap's: a client decides when they go,
   which may be after the run. */
uia_el* uia_el_new(uia_tree* t, uia_id id, bool root);
void uia_el_addref(uia_el* e);
void uia_el_release(uia_el* e);
bool uia_listening(void);
bool uia_is_root_object(LPARAM lparam);
LRESULT uia_el_return(HWND hwnd, WPARAM wparam, LPARAM lparam, uia_el* root);
void uia_el_disconnect(uia_el* root);
/* UI Automation's raised-event map holds the providers of a window that raised events; this tells it to drop them, as a
   destroyed window must, so that a window made later at the same handle is not answered by them. */
void uia_forget(HWND hwnd);
void uia_el_raise_structure(uia_el* e, access_structure change, uia_runtime runtime);
void uia_el_raise_property(uia_el* e, int32_t property, VARIANT old_value, VARIANT new_value);
/* The keyboard moved to the element. */
void uia_el_raise_focus(uia_el* e);
/* Memory for what a client's threads hold: the process heap's. */
void* uia_heap_alloc(size_t size);
void uia_heap_free(void* p);

#endif

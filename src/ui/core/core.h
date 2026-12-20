// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the core's own: the window's block and what it holds - slots, popups, views shown, timers, the parts whose
// commands damage compares, the reply - the phase contexts the kinds are handed, and the functions the core's files
// share. Nothing outside src/ui/core includes it.

#ifndef LIBDESKTOP_UI_CORE_H
#define LIBDESKTOP_UI_CORE_H

#include "ui_internal.h"

#include <math.h>

enum
{
	UI_WINDOW_MAGIC = 0x57444E57, /* "WNDW" */
	UI_MAX_DEPTH = 32,            /* the deepest a definition nests */
	UI_DEFERRED = 32,             /* life events waiting for a callback to return */
	UI_RELEASED = 64,             /* layers released since the last frame */
	UI_POPUP_ROWS = 96,           /* the rows a list popup holds */
	UI_POPUP_TEXT = 4096,         /* their text */
	UI_BUILTIN_TEXT = 512,        /* a tooltip's heading text */
	UI_BUILTIN_DETAIL = 4096,     /* a tooltip's detail, which can include a breakdown */
	UI_FIRST_LAYER = 1,
	UI_CHORD_NONE = 0
};

/* ---- The window's parts --------------------------------------------------------------------------------------- */

/* A slot of the arrangement, as the window keeps it. */
typedef struct ui_slot_rt
{
	const ui_slot* def; /* in the application's table; null: unused */
	ui_view* view;
	ld_rectf bounds;    /* in the window's dips */
	ld_rectf bar;       /* its splitter's bar, in dips; empty: none */
	double changed_at;  /* when it was shown, hidden or its view swapped: its transition's start */
	float size;         /* its size along its dock's axis, in dips: the splitter's place; 0: as its view asks */
	float grab;         /* where a press took the bar */
	float drag_start;   /* the requested size before this drag */
	uint32_t old_layer; /* the layer of the view it swapped out, fading out; 0: none */
	ld_rect old_bounds; /* where that layer lay */
	uint32_t bar_layer;
	ld_size bar_pixels;
	ui_color bar_line;
	ui_color bar_ink;
	uint8_t shown;
	uint8_t bar_hot;
	uint8_t dragging;
	uint8_t hiding; /* hidden, its layer fading out */
} ui_slot_rt;

/* The view ui shows in a popup of its own: a menu's or a list's rows, or a tooltip. */
typedef struct ui_builtin
{
	ui_view view;
	ui_menu_state menu;
	ui_box_state box;
	ui_label_state heading;
	ui_label_state detail;
	ui_picture_state picture;
	char heading_text[UI_BUILTIN_TEXT];
	char detail_text[UI_BUILTIN_DETAIL];
} ui_builtin;

/* A popup surface. */
typedef struct ui_popup_rt
{
	uint32_t used;    /* open, or opening */
	uint32_t closing; /* to close once the operation in hand is done */
	uint32_t kind;    /* ui_popup_kind */
	uint32_t number;  /* its surface: its index + 1 */
	uint32_t flags;   /* UI_POPUP_* */
	uint32_t order;   /* when it opened: the later in front */
	ld_rect bounds;   /* in the owner window's client pixels */
	ui_view* view;    /* what it shows: an application's dialog or bubble, or &builtin.view */
	ui_builtin builtin;
	ui_view* owner_view; /* the view whose control opened it, or that asked for it */
	uint32_t owner_row;  /* that control's row, or UINT32_MAX for none */
	uint32_t owner_element;
	uint32_t parent; /* the popup it is a submenu of; 0: none */
	uint32_t menu;   /* the menu it shows; 0 */
	uint32_t source; /* UI_MENU_FROM_* */
	uint32_t row_count;
	uint32_t text_used;
	uint32_t anchor_view; /* a bubble's anchor: the view's index and the control's id */
	uint32_t anchor_id;
	uint64_t item;
	uint32_t opened;      /* the host made its window */
	uint32_t placed;      /* placed where its rows ask; 0: to be placed again */
	uint32_t chosen;      /* a row was chosen, and its owner has heard it */
	uint32_t quiet;       /* closed by its owner, who hears nothing of it */
	uint32_t custom;      /* its owner's kind draws it and takes its pointer (ui_popup_custom) */
	ld_sizef custom_size; /* then its size, in dips */
	ld_rect anchor;       /* what it opened from, in the window's client pixels */
	bool tooltip_beside;
	bool tooltip_above;
	uint8_t bubble_side;
	ui_view* prev_focus; /* a dialog's: the view that had the keyboard before it */
	ui_choice rows[UI_POPUP_ROWS];
	uint8_t text[UI_POPUP_TEXT];
	char title[128];
} ui_popup_rt;

/* A view's timer. */
typedef struct ui_timer_rt
{
	ui_view* view; /* null: free */
	uint32_t timer;
	uint32_t interval_ms;
	double next;
	uint64_t count;
} ui_timer_rt;

/* What a part last drew: by its view's layer, its control's row and element, and its key. */
typedef struct ui_part_rt
{
	uint64_t part;
	uint64_t hash;
	ld_rect drawn;
	uint32_t layer;
	uint32_t row;
	uint32_t element;
	uint32_t reserved;
} ui_part_rt;

enum
{
	UI_DEFERRED_TEXT = 256 /* the text a deferred event keeps */
};

/* An event waiting for the callback running to return: a life event, or what an action of the application's made while
   its callback ran. Its text is kept here; an event with any other borrowed payload is not deferred. */
typedef struct ui_deferred
{
	ui_view* view;  /* null: the window's own callback */
	ui_view_fn* fn; /* what the view was shown with, kept for a closed event */
	void* app;
	uint64_t generation;
	ui_event event;
	uint32_t text_len;
	uint32_t reserved;
	uint8_t text[UI_DEFERRED_TEXT];
} ui_deferred;

/* The answer to a query, in the window's block. */
struct ui_reply
{
	uint32_t type;
	uint32_t has; /* UI_HAS_* */
	dd_slice_u8 text;
	size_t text_at;
	size_t text_len;
	size_t detail_at;
	size_t detail_len;
	size_t used; /* bytes of text taken by the text, the detail, the choices' and paths' copies */
	draw_texture_ref picture;
	ld_size picture_size;
	ld_rectf tooltip_anchor;
	bool yes;
	uint32_t effects_or_picture_icon; /* mutually exclusive query kinds */
	txt_selection code_link;
	ui_choice* choices;
	size_t choice_count;
	dd_string* paths;
	size_t path_count;
	ui_access_node* nodes;
	size_t node_count;
	size_t rows; /* the room for choices, paths and nodes, each */
};

enum
{
	UI_HAS_TEXT = 0x01,
	UI_HAS_DETAIL = 0x02,
	UI_HAS_PICTURE = 0x04,
	UI_HAS_PENDING = 0x08,
	UI_HAS_BOOL = 0x10,
	UI_HAS_EFFECT = 0x20,
	UI_HAS_CODE_LINK = 0x40
};

/* ui_window.flags */
enum
{
	UI_WIN_LAYOUT = 0x0001, /* the slots are to be laid out again */
	UI_WIN_ACTIVE = 0x0002, /* it has the keyboard */
	UI_WIN_STILL = 0x0004,  /* transitions take their end at once */
	UI_WIN_CLOCK = 0x0008,  /* it has been given a clock */
	UI_WIN_CLOSED = 0x0010
};

/* The core's own bits of ui_view.flags, above those def.h names. */
enum
{
	UI_VIEW_RESIZED = 0x0100, /* its size changed: it hears UI_EV_RESIZED once layout is done */
	UI_VIEW_NO_TOOLTIPS = 0x0200
};

/* The core's own bits of ui_control.live, above those types.h names. */
enum
{
	UI_LIVE_TICK = 0x1000,        /* the control asked to be ticked (ui_ctx_wake) */
	UI_LIVE_DISABLED_UP = 0x2000, /* what holds it is disabled */
	UI_LIVE_PAINTED = 0x4000,     /* it was painted in the frame being made */
	UI_LIVE_WANT = 0x8000         /* it asked to be drawn again at a time (ui_paint_want): its tick marks it dirty */
};

struct ui_window
{
	uint32_t magic;
	uint32_t flags;
	size_t size;
	ui_window_config config;
	ui_theme theme; /* resolved */
	ld_size pixels; /* the client area */
	float scale;
	uint32_t next_layer;
	double now;
	uint64_t serial;        /* frames made */
	uint64_t paints;        /* frames drawn */
	bool caption_maximised; /* the state seen by the last frame */
	uint32_t op_depth;      /* the window's own operations running: deferred work runs when it returns to 0 */
	uint32_t call_depth;    /* the application's callbacks running */
	uint32_t order;         /* popups opened */
	/* Fonts at the window's scale. */
	draw_font fonts[UI_FACE_COUNT];
	float font_scale;
	/* The arrangement */
	const ui_slot* slot_defs;
	uint32_t slot_count;
	ui_slot_rt* slots;
	/* Popups */
	ui_popup_rt* popups;
	/* Views shown, by their number: slots' first, then popups' */
	ui_view** views;
	uint32_t view_cap;
	/* Timers */
	ui_timer_rt* timers;
	/* Parts: what each part drew in the last frame, sorted, and what this frame draws */
	ui_part_rt* parts_prev;
	ui_part_rt* parts_cur;
	uint32_t parts_prev_count;
	uint32_t parts_cur_count;
	/* The reply: a query's answer, valid until the next query; and what a notification may answer - a drop's effect -
	   which has no room for text or rows, so that what is told never takes the answer a control is still reading */
	ui_reply reply;
	ui_reply notice;
	uint8_t notice_text[8];
	/* Input */
	ui_view* focus;        /* the view with the keyboard; each view keeps the row of its own control with it, + 1,
	                          in ui_view.reserved, and a repeat its element in its state's focus */
	ui_view* hot;          /* the view under the pointer */
	ui_view* pointer_view; /* the view last heard pointer movement over */
	ui_view* capture;      /* the view a press holds */
	uint32_t pointer_surface;
	ld_pointf pointer; /* in that surface's pixels */
	ld_pointf press_at;
	uint32_t press_button;
	uint32_t press_taken;  /* a control took the press: its release brings no context menu of the core's */
	uint32_t slot_drag;    /* the slot whose bar a press holds + 1 */
	uint16_t chord;        /* the first key of a chord begun */
	int16_t tooltip_delay; /* dwell of the current control or one of its parts */
	double hover_since;    /* when the pointer came to rest on what it is over */
	uint32_t tooltip;      /* the tooltip's popup number; 0 */
	uint32_t tooltip_view; /* what it is for: the view's number + 1 and the control's row */
	uint32_t tooltip_row;
	uint32_t tooltip_element;
	uint32_t drag_view; /* a drag from outside over a view: its number + 1, the control's row */
	uint32_t drag_row;
	/* Deferred life events */
	ui_deferred deferred[UI_DEFERRED];
	uint32_t deferred_count;
	/* Layers released since the last frame */
	uint32_t released[UI_RELEASED];
	uint32_t released_count;
	double wake_at; /* the earliest tick asked of the host; 0: none */
	/* The fixed step */
	uint64_t steps;
	double step_at;
	/* More of the input's */
	uint32_t hot_element; /* the element of the control under the pointer, in a repeat: its index + 1 */
	uint32_t capture_element;
	uint32_t cursor;       /* the pointer's shape the host was last asked for */
	uint32_t cursor_asked; /* what the controls asked during the input in hand */
	uint32_t ime_on;
	uint32_t drag_element;
	uint32_t drag_effect;   /* what a drag from outside may do where it is; after its drop, what the drop did */
	uint32_t drag_allowed;  /* the effects its source allows, from its UI_IN_DRAG_ENTER */
	uint32_t agent_tiers;   /* the tiers an agent's session grants, a bit each (ui_window_set_agent_tiers) */
	uint32_t agent_refused; /* the command last refused for them; 0 */
	uint32_t drag_source_row;
	uint32_t drag_source_element;
	uint32_t reserved2;
	ui_view* drag_source;     /* the view a drag out began in */
	ui_view* drag_over;       /* the view a drag from outside is over */
	double press_time;        /* when the last press came */
	uint32_t hot_row;         /* the row of the control under the pointer, in w->hot */
	uint32_t capture_row;     /* the row of the control a press holds, in w->capture */
	uint32_t capture_popup;   /* the custom popup the press began in, whose input its owner's kind takes; 0 */
	uint32_t tooltip_subject; /* the control under the pointer said what its tooltip is of (ui_input_tooltip) */
	uint32_t tooltip_said;    /* it said so during the move in hand */
	uint64_t tooltip_item;
	int64_t tooltip_value; /* 0 for ordinary parts, UI_TOOLTIP_MINIMAP_SECTION for minimap sections */
	ld_rectf tooltip_area; /* in the hot view's dips */
};

/* ---- The phase contexts --------------------------------------------------------------------------------------- */

struct ui_layout
{
	ui_ctx base;
	ui_window* w;
	uint32_t depth;
	ld_rectf slot_rail;
	struct
	{
		uint32_t row;
		float height;
	} scroll_fit;
};

/* What a frame records for a control, or a part, whose commands it hashes. */
typedef struct ui_paint_rec
{
	uint64_t hash;
	uint64_t part; /* a part's key; 0 for the control itself */
	ui_control* control;
	ld_rect pixels; /* its bounds in the layer */
	uint32_t row;
	uint32_t element;
	uint32_t control_rec; /* a part's control's record */
	uint32_t painted;
} ui_paint_rec;

struct ui_paint
{
	ui_ctx base;
	ui_window* w;
	draw_recorder rec;
	uint32_t layer;
	uint32_t clip_depth;
	ui_paint_rec* recs; /* in the frame's arena */
	uint32_t rec_count;
	uint32_t rec_cap;
	uint32_t current; /* the record being painted: its control's, or its part's */
	uint32_t control; /* the control's record */
	double want_at;
	bool failed;
};

struct ui_input_ctx
{
	ui_ctx base;
	ui_window* w;
	uint32_t surface;
	bool took_focus;
	bool pointer_press;
};

/* A node of the snapshot's draft. */
typedef struct ui_snap_node
{
	ui_snapshot_entry entry;
	uint32_t parent;
	uint32_t children;
	uint32_t view;
	uint32_t id;
	uint32_t kind;
	uint32_t surface;
	ld_rect pixels;
} ui_snap_node;

struct ui_snapshot_ctx
{
	ui_ctx base;
	ui_window* w;
	ui_snap_node* nodes;
	uint32_t count;
	uint32_t cap;
	uint32_t stack[UI_MAX_DEPTH + 8];
	uint32_t depth;
	uint32_t focus;
	ld_rect origin; /* the view's layer in its surface's pixels */
	bool failed;
	ld_rect clip;      /* what shows of the control being read, in its surface's pixels */
	uint32_t id;       /* that control's id, which the nodes its kind adds carry */
	uint32_t last;     /* the node added last, which a push makes the parent; UINT32_MAX: none */
	uint32_t overflow; /* pushes past the stack, which their pops undo first */
};

/* ---- Rows and blocks (kinds.c) -------------------------------------------------------------------------------- */

/* Checks view's definition against its block, and stops the program on any mismatch. slot is the number of the slot
   that is to show it, UI_NO_SLOT for a popup: what the message calls a view with no name. */
void ui_core_check_view(const ui_view* view, uint32_t slot);

/* Sets every control's header from its row and calls its kind's init: the view is being shown. */
void ui_core_init_view(ui_window* w, ui_view* view);

/* A context for row of view, its offsets from base: the block, or the block moved on to a repeat's element. */
void ui_core_ctx(ui_window* w, ui_view* view, uint32_t row, dd_slice_u8 base, uint32_t element, ui_ctx* out);

/* The row of id in view, or the count where it has none. */
uint32_t ui_core_find(const ui_view* view, uint32_t id);

/* The repeat row whose element subtree holds row, or UINT32_MAX for a row outside every repeat. */
uint32_t ui_core_repeat_of(const ui_view* view, uint32_t row);

/* The number of elements a repeat's array holds, and the base of element i. */
uint32_t ui_core_repeat_capacity(const ui_def* d);
uint8_t* ui_core_repeat_base(uint8_t* base, const ui_def* d, uint32_t element);
/* The bytes of view's block from base - its start, or the block moved on to an element - to the block's end; the
   whole block; and base moved on to element i of a repeat, as ui_core_repeat_base moves it. */
dd_slice_u8 ui_core_block_at(ui_view* view, uint8_t* base);
dd_slice_u8 ui_core_block(ui_view* view);
dd_slice_u8 ui_core_repeat_block(dd_slice_u8 base, const ui_def* d, uint32_t element);

/* The state of a row at base, or null; and its control. */
void* ui_core_state(uint8_t* base, const ui_def* d);
ui_control* ui_core_control(uint8_t* base, const ui_def* d);

/* Whether a row's kind reads its children as choices, so they are never laid out, painted or hit. */
bool ui_core_choices(const ui_def* d);

/* Calls fn for every control of view - each row with a state, in each element of each repeat - with its base. */
typedef void ui_core_each_fn(void* ctx, ui_view* view, uint32_t row, dd_slice_u8 base, uint32_t element);
void ui_core_each(ui_view* view, ui_core_each_fn* fn, void* ctx);

/* ---- Views and windows (window.c) ----------------------------------------------------------------------------- */

/* Begins and ends one of the window's own operations; the end of the outermost delivers what was deferred: life
   events, closings of views and popups. */
void ui_core_begin(ui_window* w);
void ui_core_end(ui_window* w);

/* Shows view in w, numbered and with a layer: the checks, the init, UI_EV_OPENED (deferred where a callback runs). */
void ui_core_show_view(ui_window* w, ui_view* view, ui_view_fn* fn, void* app, uint32_t surface, uint32_t slot);
/* Takes view out of w: it hears UI_EV_CLOSED, its layer is released and its block is the application's again. */
void ui_core_hide_view(ui_window* w, ui_view* view);

/* The view numbered index, or null. */
ui_view* ui_core_view(const ui_window* w, uint32_t index);

/* Marks view to be drawn again, and laid out again. */
void ui_core_dirty(ui_window* w, ui_view* view);
void ui_core_relayout(ui_window* w, ui_view* view);

/* The host is to tick the window at `at`. */
void ui_core_wake(ui_window* w, double at);

/* The rectangle of view's layer in its surface's pixels. */
ld_rect ui_core_layer_rect(const ui_view* view);

/* ---- Events (events.c) ---------------------------------------------------------------------------------------- */

/* Delivers e to view's callback under the rules: deferred, where a life event comes while a callback runs; dropped,
   for a query, which cannot wait. The callback's answer. reply may be null for what is not a query. */
uint32_t ui_core_call(ui_window* w, ui_view* view, const ui_event* e, ui_reply* reply);
/* The same for the window's own callback. */
uint32_t ui_core_call_window(ui_window* w, const ui_event* e, ui_reply* reply);
/* Defers a life event of view until the callback running returns. */
void ui_core_defer(ui_window* w, ui_view* view, uint16_t type);
/* Queues a notification for view, heard once the operation in hand is done: what layout and paint, which may not call
   a view, have to tell it. One for the same view, type and control replaces an earlier one still queued. Its payload
   is copied whole, so it may borrow nothing. */
void ui_core_post(ui_window* w, ui_view* view, const ui_event* e);
/* Delivers what was deferred. */
void ui_core_run_deferred(ui_window* w);

/* The reply, emptied for a query of type. */
ui_reply* ui_core_reply(ui_window* w, uint16_t type);

/* Runs command for view, its control at row (UINT32_MAX: none) and record item: ui's own commands first by the
   control with the keyboard; then UI_EV_COMMAND to view, and the window's callback where view leaves it and window
   says so. */
void ui_core_command(ui_window* w, ui_view* view, uint32_t from_id, uint32_t command, uint64_t item, uint16_t via,
                     bool window);

/* ---- Layout (layout.c) ---------------------------------------------------------------------------------------- */

/* Lays out the slots and every view that needs it. */
void ui_core_layout(ui_window* w);
bool ui_core_window_maximised(ui_window* w);
bool ui_core_scroll_split_rail(const ui_def* d);
ld_rectf ui_core_scroll_track_area(const ui_def* d, ld_rectf bounds);
ld_rectf ui_core_slot_resize_bar(const ui_slot_rt* slot);
ld_rectf ui_core_split_resize_bar(const ui_view* view, const ui_def* d, const ui_split_state* s, const uint8_t* base);
bool ui_core_slot_scroll_rail(const ui_slot_rt* slot);
const ui_slot_rt* ui_core_content_rail_slot(const ui_view* view);
void ui_core_paint_rail(ui_paint* p, ld_rectf bar, ld_rectf grip_area, bool horizontal, bool hot);
bool ui_core_popup_bubble(const ui_popup_rt* p);
ld_rectf ui_core_popup_body(const ui_window* w, const ui_view* view);
/* Lays out one view within its bounds. */
void ui_core_layout_view(ui_window* w, ui_view* view);
/* Scrolls every UI_SCROLL that holds row of view (in element, + 1, inside a repeat) so that the control shows. */
void ui_core_reveal_control(ui_window* w, ui_view* view, uint32_t row, uint32_t element);
/* The size view asks within avail, in dips. */
ld_sizef ui_core_measure_view(ui_window* w, ui_view* view, ld_sizef avail);

/* ---- Painting (paint.c) --------------------------------------------------------------------------------------- */

/* The hash of a span's commands, field by field. */
uint64_t ui_core_hash_span(uint64_t seed, const draw_list* list, draw_span span);

/* ---- Input (input.c) ------------------------------------------------------------------------------------------ */

/* A context for an input to row of view. */
void ui_core_input_ctx(ui_window* w, ui_view* view, uint32_t row, dd_slice_u8 base, uint32_t element, uint16_t via,
                       ui_input_ctx* out);
/* Gives view's control at row the keyboard: the one losing it hears UI_IN_FOCUS 0, this one UI_IN_FOCUS 1. */
void ui_core_focus(ui_window* w, ui_view* view, uint32_t row, uint32_t element);
/* A view shown in a slot takes the window's keyboard where no view has it - so that the keys and commands of a window
   just opened reach a view - its controls left without it. */
void ui_core_default_focus(ui_window* w, ui_view* view);
/* Takes the keyboard from whatever has it in view. */
void ui_core_blur(ui_window* w, ui_view* view);
/* The control that has view's keyboard: its row and element; false where none has. */
bool ui_core_focused(const ui_window* w, ui_view* view, uint32_t* row, uint32_t* element, uint8_t** base);
/* Hit testing: the topmost control of view at a point in its dips, deepest first; false where none. */
bool ui_core_hit(ui_window* w, ui_view* view, ld_pointf at, uint32_t* row, uint32_t* element, uint8_t** base);
/* Hands an input, its point in the view's dips, to row's kind; whether it took it. */
bool ui_core_give(ui_window* w, ui_view* view, uint32_t row, uint32_t element, uint8_t* base, const ui_input* in,
                  uint16_t via);
/* Whether row's control can take the keyboard now: its kind or its flags say it does, and it shows, enabled. */
bool ui_core_focusable(const ui_window* w, const ui_view* view, uint32_t row, uint8_t* base);
/* The base of row's element: the block, or element (+ 1) of the repeat that holds it. */
uint8_t* ui_core_base_of(ui_view* view, uint32_t row, uint32_t element);

/* ---- Popups (popups.c) ---------------------------------------------------------------------------------------- */

/* The callback of the views ui shows in its own popups - a menu's or a list's rows, a tooltip - whose app is the popup:
   it answers the rows' queries and carries out what the rows mean. It is the core's, not the application's, so a
   call to it is no callback in the rules' sense. */
uint32_t ui_core_popup_fn(void* app, ui_view* view, const ui_event* e, ui_reply* reply);

/* The popup numbered n, or null. */
ui_popup_rt* ui_core_popup(const ui_window* w, uint32_t n);
/* Closes popup n and every popup opened from it, as soon as the operation in hand is done. */
void ui_core_popup_close(ui_window* w, uint32_t n);
/* Closes every popup of the window but its dialogs, at once: a press outside them. */
void ui_core_popups_dismiss(ui_window* w);
/* Closes what was marked closing. */
void ui_core_popups_reap(ui_window* w);
/* The topmost popup that takes the keyboard - a menu - or 0. */
uint32_t ui_core_popup_top(const ui_window* w);
/* Whether a modal dialog holds the window. */
bool ui_core_modal(const ui_window* w);
/* The tooltip: shown for the control the pointer rests on, or hidden. */
void ui_core_tooltip_tick(ui_window* w);
void ui_core_tooltip_hide(ui_window* w);
/* The popups are laid out at their bounds. */
void ui_core_popups_layout(ui_window* w);
/* The custom popup of a control, open, or null; and its content drawn again. */
ui_popup_rt* ui_core_popup_custom_of(const ui_window* w, const ui_view* view, uint32_t row, uint32_t element);
/* Hands an input of a custom popup's surface, its point in the popup's dips, to its owner's kind. */
bool ui_core_custom_give(ui_window* w, ui_popup_rt* p, const ui_input* in, uint16_t via);

/* ---- Bindings (bind.c) ---------------------------------------------------------------------------------------- */

/* Hands a binding of control id in view to its kind. */
dd_status ui_core_bind(ui_view* view, uint32_t id, const ui_bound* bound);

/* ---- The tables (tables.c) ------------------------------------------------------------------------------------ */

/* The keys a command is run by: the tables', or the standard ones of ui's own commands the tables leave unkeyed. */
const uint16_t* ui_core_command_keys(const ui_app_def* tables, uint32_t id);
/* The command a chord runs - the application's first, then ui's own - or 0. With pending the first key of a chord
   begun, only the commands it begins; *first is set where chord is itself such a first key. */
uint32_t ui_core_command_for_key(const ui_app_def* tables, uint16_t chord, uint16_t pending, bool* first);
/* A key's name (ui_key_text's), into storage of at least 16 bytes; and the key a name names. */
dd_string ui_core_key_name(uint16_t key, dd_slice_u8 storage);
bool ui_core_key_from_name(dd_string name, uint16_t* key);
/* Whether one of ui's own commands can run now: the control with the window's keyboard can. */
bool ui_core_can_run(ui_window* w, uint32_t command);

/* ---- The agent's actions (snapshot.c) ------------------------------------------------------------------------- */

/* The rows of a kind's default action, where its kind has none of its own: a press of a button, a focus. */
dd_status ui_core_act_default(ui_input_ctx* c, const ui_def* d, void* state, const ui_action* action);

#endif

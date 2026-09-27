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
#include "../ui_frame.h"

#include <math.h>

enum
{
	UI_WINDOW_MAGIC = 0x57444E57, /* "WNDW" */
	UI_MAX_DEPTH = 32,            /* the deepest a definition nests */
	UI_DEFERRED = 32,             /* the notices that wait for a callback to return; life events have room beyond */
	UI_DEFERRED_LIFE = 4,         /* the life events room is kept for, per view the window can show */
	UI_BLURS = 8,                 /* controls whose loss of the keyboard waits for a callback to return */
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
	/* What its view asked for along its axis, measured in avail: kept until the view is laid out again */
	const ui_view* asked_view; /* null: nothing kept */
	ld_sizef asked_avail;
	float asked;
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
	union
	{
		struct
		{
			ui_menu_state menu;
			ui_choice rows[UI_POPUP_ROWS];
			uint8_t text[UI_POPUP_TEXT];
		} list;
		struct
		{
			ui_box_state box;
			ui_label_state heading;
			ui_label_state detail;
			ui_picture_state picture;
			char heading_text[UI_BUILTIN_TEXT];
			char detail_text[UI_BUILTIN_DETAIL];
		} tip;
	} as;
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
	uint64_t bubble_hash; /* last painted bubble chrome hash for damage tracking */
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

/* An event waiting for the callback running to return: a life event, or what an action of the application's made while
   its callback ran. Its text is kept in the window's room for deferred text; an event with any other borrowed payload
   is not deferred. */
typedef struct ui_deferred
{
	ui_view* view;  /* null: the window's own callback */
	ui_view_fn* fn; /* what the view was shown with, kept for a closed event */
	void* app;
	uint64_t generation;
	ui_event event;
	uint32_t text_at; /* its text, in ui_window.deferred_text */
	uint32_t text_len;
	uint32_t has_text;
	uint32_t window_too; /* a command its view may leave to the window */
} ui_deferred;

/* A control that lost the keyboard while its view could not be asked whether its text is valid: it hears UI_IN_FOCUS 0
   once the callback running returns. */
typedef struct ui_blur_rt
{
	ui_view* view;
	uint64_t generation;
	uint32_t row;
	uint32_t element;
} ui_blur_rt;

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
	UI_VIEW_NO_TOOLTIPS = 0x0200,
	UI_VIEW_PARTIAL =
		0x0400, /* a control of it changed and kept its size, as far as is known: that control is arranged again */
	UI_VIEW_REPAINT = 0x0800 /* every control of it is hashed again as it is drawn, not only those marked UI_DIRTY */
};

/* The core's own bits of ui_control.live, above those types.h names. */
enum
{
	UI_LIVE_TICK = 0x1000,        /* the control asked to be ticked (ui_ctx_wake) */
	UI_LIVE_DISABLED_UP = 0x2000, /* what holds it is disabled */
	UI_LIVE_PAINTED = 0x4000,     /* it was painted in the frame being made */
	UI_LIVE_WANT = 0x8000         /* it asked to be drawn again at a time (ui_paint_want): its tick marks it dirty */
};

enum
{
	UI_FONT_CACHE = 8 /* cached zoomed/scaled font + cell metrics lookups */
};

enum
{
	UI_MEASURES = 16,      /* the controls whose measures are kept, so that a change to one may not lay out its view */
	UI_MEASURE_AVAILS = 4, /* the ways one control was measured in a layout */
	UI_ORDERS_CHECKED = 8, /* the orders of bindings checked last, which a binding again need not check again */
	UI_ANIMATING = 32,     /* the controls a tick visits by name; more, and it walks every control */
	UI_REPEATS = 16        /* the repeats whose elements' bounds are kept, so that a hit test may pass one by */
};

/* A control with a transition, a time to be drawn at or a tick of its kind's: what ui_window_tick visits. */
typedef struct ui_animating_rt
{
	ui_view* view;
	uint32_t row;
	uint32_t element;
	uint32_t offset; /* its base, from the view's block */
	uint32_t reserved;
} ui_animating_rt;

/* Where a repeat's elements lie, as its last arrangement put them: every control of every element within united, in
   its view's dips. A point outside it hits none of them. */
typedef struct ui_repeat_rt
{
	const ui_view* view; /* null: unused */
	uint32_t row;
	uint32_t offset; /* its base, from the view's block */
	uint32_t shown;  /* the elements it arranged: those after them hold no bounds */
	uint32_t reserved;
	ld_rectf united;
} ui_repeat_rt;

/* A binding's order checked whole: the same order, as long, over as many records, under the same tag, is not checked
   again. */
typedef struct ui_order_checked
{
	const uint32_t* order; /* null: unused */
	const uint32_t* tag_at;
	uint32_t tag;
	uint32_t order_count;
	uint32_t count;
	uint32_t reserved;
} ui_order_checked;

/* A control ui_update or a binding changed, outside any repeat, and how the last layout of its view measured it: if it
   measures the same each way again, nothing else in its view moves. */
typedef struct ui_measure_rt
{
	ui_view* view; /* null: unused */
	uint32_t row;
	uint32_t avails; /* the ways it was measured; UINT32_MAX: more ways than are kept, or in a scroll's fit */
	ld_sizef avail[UI_MEASURE_AVAILS];
	ld_sizef size[UI_MEASURE_AVAILS];
	uint64_t used;   /* when it was last asked for: the least recent goes first */
	uint8_t pending; /* changed since its view was laid out */
	uint8_t reserved[7];
} ui_measure_rt;

typedef struct ui_font_cache_entry
{
	draw_font font;
	float scale;
	uint32_t face;
	uint32_t zoom;
	ui_cell_metrics cell;
	bool has_cell;
} ui_font_cache_entry;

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
	float line_heights[UI_FACE_COUNT];
	float font_scale;
	ui_font_cache_entry font_cache[UI_FONT_CACHE];
	uint32_t font_cache_next;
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
	/* Controls changed one at a time, and how they measured */
	ui_measure_rt measures[UI_MEASURES];
	uint64_t measure_stamp;
	ui_order_checked orders_checked[UI_ORDERS_CHECKED];
	uint32_t orders_checked_next;
	/* Controls that animate; past UI_ANIMATING, the next tick walks every control of every view */
	ui_animating_rt animating[UI_ANIMATING];
	uint32_t animating_count;
	bool animating_over;
	/* Where repeats' elements lie */
	ui_repeat_rt repeats[UI_REPEATS];
	uint32_t repeats_next;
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
	                          in ui_view.focus_row, and a repeat its element in its state's focus */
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
	/* What waits for the callback running to return: events, in order - life events never dropped, at most UI_DEFERRED
	   notices - and their text; controls' losses of the keyboard; a close asked for */
	ui_deferred* deferred;
	uint32_t deferred_cap;
	uint32_t deferred_count;
	uint32_t deferred_notices;
	uint32_t deferred_text_cap;
	uint32_t deferred_text_used;
	uint8_t* deferred_text;
	uint64_t deferred_dropped; /* notices dropped for want of room, or their text cut */
	ui_blur_rt blurs[UI_BLURS];
	uint32_t blur_count;
	uint32_t close_pending;
	uint32_t query_depth;  /* queries being answered: the window has one reply */
	uint32_t window_depth; /* the window's own callback running */
	bool layers_released;  /* a layer was released since the last frame: the frame's list differs */
	double wake_at;        /* the earliest tick asked of the host; 0: none */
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
	uint32_t draining_deferred;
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
	uint32_t kept; /* the controls of its view whose measures this layout keeps (ui_measure_rt) */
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
	bool kept; /* drawn as it was: its hash is the last frame's, its commands not hashed again */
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
	uint32_t current;       /* the record being painted: its control's, or its part's */
	uint32_t control;       /* the control's record */
	ld_pointf slide_offset; /* cumulative pixel translation from active UI_MOTION_SLIDE layers */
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
	ld_rect clip;          /* what shows of the control being read, in its surface's pixels */
	uint32_t id;           /* that control's id, which the nodes its kind adds carry */
	uint32_t last;         /* the node added last, which a push makes the parent; UINT32_MAX: none */
	uint32_t overflow;     /* pushes past the stack, which their pops undo first */
	const ui_def* caption; /* the label or check box an unnamed box after it takes its name from; NULL: none */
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
/* view is to be drawn again, and only its controls marked UI_DIRTY look different: what draws only itself, its own
   transition or time, a picture's new pixels. */
void ui_core_dirty_alone(ui_window* w, ui_view* view);
/* The control at row of view, at base in element, animates: the next tick visits it. */
void ui_core_animate(ui_window* w, ui_view* view, uint32_t row, const uint8_t* base, uint32_t element);
/* Whether a change to row of view is pixels it alone draws - a picture's, a video's frame, a canvas drawn again -
   which nothing else of the view, nor a reader of the window, depends on. */
bool ui_core_draws_alone(const ui_view* view, uint32_t row);
void ui_core_relayout(ui_window* w, ui_view* view);
/* Marks one control of view, at row, to be measured and arranged again: alone, where it measures as it did in its
   view's last layout; otherwise its view is laid out again. */
void ui_core_relayout_control(ui_window* w, ui_view* view, uint32_t row);
/* Tells the host what assistive technology reads of view changed: UI_ACCESS_*, of its control id or of the view. */
void ui_core_access(ui_window* w, const ui_view* view, uint32_t change, uint32_t id);

/* The host is to tick the window at `at`. */
void ui_core_wake(ui_window* w, double at);

/* The rectangle of view's layer in its surface's pixels. */
ld_rect ui_core_layer_rect(const ui_view* view);

/* ---- Events (events.c) ---------------------------------------------------------------------------------------- */

/* Delivers e to view's callback under the rules. While a callback runs, a query is asked where ui_core_may_ask says
   so and is otherwise not asked; what is told waits for the callback to return. An event for a view shown in another
   window, or in none, is dropped, but for its closed event. The callback's answer. reply may be null for what is not a
   query. */
uint32_t ui_core_call(ui_window* w, ui_view* view, const ui_event* e, ui_reply* reply);
/* The same for the window's own callback. */
uint32_t ui_core_call_window(ui_window* w, const ui_event* e, ui_reply* reply);
/* Whether a query may be asked of view now: at any time where no callback runs; while one runs, of a view whose own
   callback is not running, where no other query is being answered - the window has one reply. Null view: the window's
   own callback. */
bool ui_core_may_ask(const ui_window* w, const ui_view* view);
/* Defers a life event of view until the callback running returns. */
void ui_core_defer(ui_window* w, ui_view* view, uint16_t type);
/* Queues a notification for view, heard once the operation in hand is done: what layout and paint, which may not call
   a view, have to tell it. One for the same view, type and control replaces an earlier one still queued. Its payload
   is copied whole, so it may borrow nothing. */
void ui_core_post(ui_window* w, ui_view* view, const ui_event* e);
/* Whether anything waits for the callbacks to return; and delivers it. */
bool ui_core_has_deferred(const ui_window* w);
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
/* Pixels on each side of the rail's single centre pixel. */
static inline int32_t ui_rail_half_width(const ui_ctx* c, float width)
{
	return (int32_t)ui_maxf(1.0f, ui_px(c, width) * 0.5f);
}

const ui_slot_rt* ui_core_content_rail_slot(const ui_view* view);
bool ui_core_popup_bubble(const ui_popup_rt* p);
ld_rectf ui_core_popup_body(const ui_window* w, const ui_view* view);
/* Lays out one view within its bounds. */
void ui_core_layout_view(ui_window* w, ui_view* view);
/* Scrolls every UI_SCROLL that holds row of view (in element, + 1, inside a repeat) so that the control shows. */
void ui_core_reveal_control(ui_window* w, ui_view* view, uint32_t row, uint32_t element);
/* Where the elements of the repeat at row lie, its base offset bytes into view's block; null where it is not known. */
const ld_rectf* ui_core_repeat_united(const ui_window* w, const ui_view* view, uint32_t row, size_t offset);
/* Forgets what view asked of the slot that shows it: it is to be laid out again, or goes. */
void ui_core_forget_extent(ui_window* w, const ui_view* view);
/* The size view asks within avail, in dips. */
ld_sizef ui_core_measure_view(ui_window* w, ui_view* view, ld_sizef avail);

/* ---- Painting (paint.c) --------------------------------------------------------------------------------------- */

/* Mixes eight bytes into a hash at once: for a given h, distinct v give distinct results. */
static inline uint64_t ui_core_mix(uint64_t h, uint64_t v)
{
	h = (h ^ v) * UINT64_C(0x9E3779B97F4A7C15);
	return h ^ (h >> 32);
}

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
/* Whether a modal dialog blocks input and actions to view. */
bool ui_core_view_blocked(const ui_window* w, const ui_view* view);
/* Releases pointer capture if it is currently held by a control in [row, end) of view. */
void ui_core_release_capture_in(ui_window* w, ui_view* view, uint32_t row, uint32_t end);
/* Delivers the losses of the keyboard that waited for a callback to return. */
void ui_core_run_blurs(ui_window* w);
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
/* A key pressed while a list is open whose owner has not the keyboard, as one opened by its button or by an agent: the
   keys that work a list work it and Escape closes it, both returning true; any other key closes it and goes on. */
bool ui_core_list_key(ui_window* w, const ui_input* in, uint16_t via);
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

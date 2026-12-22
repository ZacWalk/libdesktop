// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the kind interface, and everything the kinds share. A kind is a table of operations (ui_kind_ops) its family
// file in src/ui/controls exports through a function; the core (src/ui/core) owns the dispatch over every kind,
// windows, slots, layout, events, focus, popups, drawing and damage, the snapshot and the agent, and every helper
// below. A kind reads and writes its own state, calls the helpers, and never reaches into the window: what it needs
// that is not here is asked of the core's owner, who adds it here. Coordinates are a view's dips unless a declaration
// says pixels.

#ifndef LIBDESKTOP_UI_INTERNAL_H
#define LIBDESKTOP_UI_INTERNAL_H

#include "libdesktop/ui.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/text.h"
#include "libdesktop/text/utf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* ---- Small arithmetic ----------------------------------------------------------------------------------------- */

static inline float ui_minf(float a, float b)
{
	return a < b ? a : b;
}

static inline float ui_maxf(float a, float b)
{
	return a > b ? a : b;
}

static inline float ui_clampf(float v, float lo, float hi)
{
	if (!(v > lo))
	{
		return lo;
	}
	if (v >= hi)
	{
		return hi;
	}
	return v;
}

static inline double ui_clampd(double v, double lo, double hi)
{
	if (!(v > lo))
	{
		return lo;
	}
	if (v >= hi)
	{
		return hi;
	}
	return v;
}

static inline ld_rectf ui_rectf(float x, float y, float width, float height)
{
	ld_rectf r;
	r.x = x;
	r.y = y;
	r.width = width;
	r.height = height;
	return r;
}

static inline ld_pointf ui_pointf(float x, float y)
{
	ld_pointf p;
	p.x = x;
	p.y = y;
	return p;
}

static inline ld_sizef ui_sizef(float width, float height)
{
	ld_sizef s;
	s.width = width;
	s.height = height;
	return s;
}

/* r with each side moved in by by (out where it is negative), never to a negative extent. */
static inline ld_rectf ui_rectf_inset(ld_rectf r, float by)
{
	ld_rectf o;
	o.x = r.x + by;
	o.y = r.y + by;
	o.width = ui_maxf(0.0f, r.width - 2.0f * by);
	o.height = ui_maxf(0.0f, r.height - 2.0f * by);
	return o;
}

/* A hash of bytes, FNV-1a in 64 bits, continuing from seed (0 starts one): what the kinds use to name parts. */
uint64_t ui_hash_bytes(uint64_t seed, dd_view_u8 bytes);
uint64_t ui_hash_u64(uint64_t seed, uint64_t value);

/* ---- The context every operation is given --------------------------------------------------------------------- */

/* What an operation acts in. The kinds read these fields and write none; the core fills them for each call. The
   phase-specific contexts below each hold one, which ui_layout_base and its kin give. */
typedef struct ui_ctx
{
	ui_window* window;
	ui_view* view;
	const ui_def* defs;    /* the view's definition */
	uint32_t count;        /* its rows */
	uint32_t row;          /* the control's row */
	uint8_t* base;         /* where the control's offsets are from: the block, or its repeat element */
	size_t base_size;      /* the bytes from base to the block's end */
	void* state;           /* the control's state; null for a kind without */
	const ui_theme* theme; /* the window's, every zero resolved */
	ui_color backdrop;     /* painted by the nearest enclosing panel, bar or surface */
	const ui_host* host;
	const ui_app_def* tables;
	dd_arena* scratch; /* working memory, which the core restores when the operation returns */
	float scale;       /* the view's pixels per dip */
	uint32_t element;  /* in a repeat: the element's index + 1; 0 outside one */
	double now;        /* the window's clock, in seconds */
	uint16_t via;      /* where the input or the action being handled came from: ui_via */
	uint16_t reserved[3];
} ui_ctx;

/* The phase-specific contexts, each the core's. */
typedef struct ui_layout ui_layout;
typedef struct ui_paint ui_paint;
typedef struct ui_input_ctx ui_input_ctx;
typedef struct ui_snapshot_ctx ui_snapshot_ctx;

ui_ctx* ui_layout_base(ui_layout* l);
ui_ctx* ui_paint_base(ui_paint* p);
ui_ctx* ui_input_base(ui_input_ctx* c);
ui_ctx* ui_snapshot_base(ui_snapshot_ctx* s);

/* What a kind's check reads: the row it checks and the block its offsets must lie inside. */
typedef struct ui_check
{
	const ui_def* defs;
	uint32_t count;
	uint32_t row;
	size_t base_size; /* the block's bytes, or the repeat element's */
	bool in_template; /* the row is a template's: it names fields, and has no state */
	bool in_repeat;
} ui_check;

/* What ui_bind and its kin hand a kind: one of the bindings of bind.h, or none (ui_unbind). */
typedef enum ui_bound_kind
{
	UI_BOUND_NONE = 0,
	UI_BOUND_RECORDS,
	UI_BOUND_TEXT,
	UI_BOUND_DOCUMENT,
	UI_BOUND_DIFF,
	UI_BOUND_BYTES,
	UI_BOUND_CELLS,
	UI_BOUND_PIXELS,
	UI_BOUND_FORM
} ui_bound_kind;

typedef struct ui_bound
{
	ui_bound_kind kind;
	uint32_t generation; /* UI_BOUND_TEXT's */
	union
	{
		ui_binding records;
		dd_string text;
		ui_document document;
		ui_diff diff;
		ui_bytes bytes;
		ui_cells cells;
		ui_pixels pixels;
		ui_form form;
	} as;
} ui_bound;

/* A snapshot node as a kind fills it in, before it is packed: the core has written role, name, bounds, id, kind and
   the state its flags give (disabled, focused, focusable); the kind adds its value, text, state and actions. */
typedef struct ui_snapshot_entry
{
	uint64_t key;
	uint64_t state;   /* UI_STATE_* */
	uint64_t actions; /* UI_CAN_* */
	double value;
	double min;
	double max;
	dd_string name; /* copied when the entry is added: valid for the call that adds it */
	dd_string text;
	dd_string hint;
	ld_rectf bounds; /* in the view's dips */
	uint32_t role;   /* ui_role */
	uint32_t command;
} ui_snapshot_entry;

/* What a control's popup tells it (ui_kind_ops.popup). */
typedef enum ui_popup_news
{
	UI_POPUP_CHOSEN = 1, /* a row was chosen: the row, its choice */
	UI_POPUP_HOT,        /* the row under the pointer or the keyboard moved: a completion's preview */
	UI_POPUP_DISMISSED   /* it closed with nothing chosen: a press outside it, Escape */
} ui_popup_news;

/* ---- The kind interface --------------------------------------------------------------------------------------- */

/* ui_kind_ops.flags */
enum
{
	UI_KIND_FOCUSABLE = 0x0001,  /* takes the keyboard unless its row says UI_NO_FOCUS */
	UI_KIND_CONTAINER = 0x0002,  /* its children are laid out by the core: the layout kinds */
	UI_KIND_CHOICES = 0x0004,    /* its children are choices it reads, never laid out: radio, dropdown, tabs */
	UI_KIND_STATE = 0x0008,      /* a row of it without a state stops the program */
	UI_KIND_BUFFER = 0x0010,     /* a row of it without a buffer stops the program */
	UI_KIND_HOVER = 0x0020,      /* drawn again when the pointer comes and goes */
	UI_KIND_PRESS = 0x0040,      /* drawn again when pressed and released */
	UI_KIND_TEMPLATE = 0x0080,   /* allowed in a template, where it shows a field and has no state */
	UI_KIND_WHEEL = 0x0100,      /* takes the wheel: it scrolls or zooms */
	UI_KIND_BINDS = 0x0200,      /* takes a ui_bind of some kind: its bind operation says which */
	UI_KIND_TEXT_INPUT = 0x0400, /* takes typed text and the IME while it has the keyboard */
	UI_KIND_ALL_KEYS = 0x0800    /* while it has the keyboard every key, down and up, is its, and what it does not take
	                                goes to its view as UI_EV_KEY: no Tab, default buttons, menu bar, mnemonics or
	                                commands' keys - an emulator's screen. A canvas whose wants hold UI_CANVAS_KEYS
	                                is taken as one, but a key its view leaves can reach the menu bar and commands */
};

/* A kind: what it needs of its row and its block, and what it does in each phase. Every operation may be null, and is
   then the core's default: nothing to check, init or update; measure 0 by 0 (or the definition's width and height);
   arrange nothing; paint nothing; input and act not taken; the snapshot node as the core filled it. */
typedef struct ui_kind_ops
{
	uint32_t kind;        /* the ui_kind it is, which the core checks against the kind it is asked for */
	uint32_t state_size;  /* sizeof its state struct; 0: it has none */
	uint32_t state_align; /* the state's alignment */
	uint32_t flags;       /* UI_KIND_* */
	uint32_t role;        /* the ui_role of its node in the snapshot */
	uint32_t reserved;

	/* Its checks of a row beyond the core's - which has checked the kind, the id's uniqueness, the children's counts,
	   the state's size and alignment inside the block, and the buffer and extra buffer inside it: what it reads of
	   min, max, step, style, children, capacity. Null, or a static string saying what is wrong, which stops the
	   program as LD_CHECK does. */
	const char* (*check)(const ui_check* k);

	/* The view is shown: the state's own fields from the row - a value held to its range, a text's length read from
	   its buffer. The core has set control.flags from the row. */
	void (*init)(ui_ctx* c, const ui_def* d, void* state);

	/* The application wrote the state or the buffer and called ui_update: read them again. */
	void (*update)(ui_ctx* c, const ui_def* d, void* state);

	/* The size it asks within avail (a side of avail may be INFINITY: as large as it likes), in dips. The core
	   applies the row's width, height and their limits around it. */
	void (*measure)(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out);

	/* It was given bounds, which the core has written into control.bounds: lay out what is inside it - the
	   records that show, the lines of a document - and say what shows (UI_EV_RANGE). */
	void (*arrange)(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds);

	/* Records its commands: the core has opened its owner's span and pushed a clip to its bounds, so a focus ring is
	   drawn inside them. It may ask the view for pictures and remember that it asked. */
	void (*paint)(ui_paint* p, const ui_def* d, void* state);

	/* An input, its point in the view's dips: the pointer over it or held by its press, a key or text while it has
	   the keyboard. True: taken, and nothing else hears it. */
	bool (*input)(ui_input_ctx* c, const ui_def* d, void* state, const ui_input* in);

	/* A command while it has the keyboard - UI_CMD_COPY in an edit, UI_CMD_FIND in a document. With run false,
	   whether it can run it now, for a menu row's state; with run true, runs it. True: it can, or it did. */
	bool (*command)(ui_input_ctx* c, const ui_def* d, void* state, uint32_t command, bool run);

	/* Its popup's news: a row chosen, the hot row moved, the popup dismissed. */
	void (*popup)(ui_input_ctx* c, const ui_def* d, void* state, uint32_t news, uint32_t row, const ui_choice* choice);

	/* Time passed: a caret's blink, a knob's travel, a smooth scroll. True: it is still moving, and wants another
	   tick. */
	bool (*tick)(ui_ctx* c, const ui_def* d, void* state, double now);

	/* A binding for it, which the core has checked generally (ui_binding_check for records); kept in its state.
	   DD_INVALID_ARGUMENT for one it does not take - a kind it does not bind, a field it needs and lacks. */
	dd_status (*bind)(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound);

	/* One record changed, or every one (key 0): draw it again. */
	void (*changed)(ui_ctx* c, const ui_def* d, void* state, uint64_t key);

	/* Scroll so that the record of this key, or the line of this number, shows. */
	void (*reveal)(ui_ctx* c, const ui_def* d, void* state, uint64_t key);

	/* Its node in the snapshot, which the core has begun: its value, text, state and actions; and the nodes of what
	   shows within it - its records, its rows - through ui_snapshot_add. */
	void (*snapshot)(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node);

	/* Does an action of the agent's or a screen reader's to it, through the events input would make. DD_UNSUPPORTED
	   for one it does not take; DD_NOT_FOUND for a key it does not hold; DD_INVALID_ARGUMENT for a value it refuses. */
	dd_status (*act)(ui_input_ctx* c, const ui_def* d, void* state, const ui_action* action);

	/* The view is closing: let go of what it asked the host for - a texture, a popup. */
	void (*close)(ui_ctx* c, const ui_def* d, void* state);

	/* The application changed which records are selected (ui_changed_selection): read the state bytes' selection
	   again, and nothing else. Null: ui_changed with key 0 stands for it. */
	void (*selection)(ui_ctx* c, const ui_def* d, void* state);

	/* Its own popup's content (ui_popup_custom), in the popup's dips from its top-left: drawn with the helpers into the
	   popup's layer, and the pointer's input there - its keys stay with the control's input. The context is the
	   control's own; size is the popup's. */
	void (*popup_paint)(ui_paint* p, const ui_def* d, void* state, ld_sizef size);
	bool (*popup_input)(ui_input_ctx* c, const ui_def* d, void* state, const ui_input* in);
} ui_kind_ops;

/* The operations of a kind: the core's switch over every ui_kind, held complete by the compiler. */
const ui_kind_ops* ui_kind_ops_of(ui_kind kind);

/* Each family's kinds. A file-scope object is static (dd's docs/c.md), so each family exports its tables through
   functions. The core's own, src/ui/core/layout.c: */
const ui_kind_ops* ui_ops_box(void); /* UI_ROW, UI_COLUMN, UI_GRID, UI_DOCK: the table's kind is UI_ROW */
const ui_kind_ops* ui_ops_split(void);
const ui_kind_ops* ui_ops_switch(void);
const ui_kind_ops* ui_ops_scroll(void);
const ui_kind_ops* ui_ops_repeat(void);
/* Plain, entry and navigation: src/ui/controls/plain.c, buttons.c, entry.c, navigation.c, menu.c */
const ui_kind_ops* ui_ops_label(void);
const ui_kind_ops* ui_ops_icon(void);
const ui_kind_ops* ui_ops_picture(void);
const ui_kind_ops* ui_ops_separator(void);
const ui_kind_ops* ui_ops_spacer(void);
const ui_kind_ops* ui_ops_progress(void);
const ui_kind_ops* ui_ops_button(void);
const ui_kind_ops* ui_ops_check(void);
const ui_kind_ops* ui_ops_radio(void);
const ui_kind_ops* ui_ops_onoff(void);
const ui_kind_ops* ui_ops_slider(void);
const ui_kind_ops* ui_ops_edit(void);
const ui_kind_ops* ui_ops_number(void);
const ui_kind_ops* ui_ops_dropdown(void);
const ui_kind_ops* ui_ops_color(void);
const ui_kind_ops* ui_ops_tabs(void);
const ui_kind_ops* ui_ops_breadcrumb(void);
const ui_kind_ops* ui_ops_commands(void);
const ui_kind_ops* ui_ops_menu_bar(void);
const ui_kind_ops* ui_ops_menu(void);
/* Collections and bindings: src/ui/controls/items.c, list.c, tiles.c, transcript.c, templates.c */
const ui_kind_ops* ui_ops_list(void);
const ui_kind_ops* ui_ops_table(void);
const ui_kind_ops* ui_ops_tiles(void);
const ui_kind_ops* ui_ops_tree(void);
const ui_kind_ops* ui_ops_properties(void);
const ui_kind_ops* ui_ops_transcript(void);
/* Documents: src/ui/controls/markdown.c, text_area.c, code.c, diff.c, hex.c, cells.c */
const ui_kind_ops* ui_ops_markdown(void);
const ui_kind_ops* ui_ops_text_area(void);
const ui_kind_ops* ui_ops_code(void);
const ui_kind_ops* ui_ops_diff(void);
const ui_kind_ops* ui_ops_hex(void);
const ui_kind_ops* ui_ops_cells(void);
/* Pictures, charts, forms and the canvas: src/ui/controls/viewer.c, video.c, chart.c, form.c, canvas.c */
const ui_kind_ops* ui_ops_viewer(void);
const ui_kind_ops* ui_ops_video(void);
const ui_kind_ops* ui_ops_framebuffer(void);
const ui_kind_ops* ui_ops_chart(void);
const ui_kind_ops* ui_ops_form(void);
const ui_kind_ops* ui_ops_canvas(void);

/* ---- Rows and their block ------------------------------------------------------------------------------------- */

/* A definition's rows - a view's, or a template's - for the helpers that walk them. */
typedef struct ui_def_list
{
	const ui_def* p;
	size_t len;
} ui_def_list;

static inline ui_def_list ui_def_list_make(const ui_def* p, size_t len)
{
	ui_def_list l;
	LD_CHECK(p != NULL || len == 0);
	l.p = p;
	l.len = len;
	return l;
}

/* The row after row's subtree: its next sibling's, or the list's length. */
uint32_t ui_def_next(ui_def_list defs, uint32_t row);

/* The row of row's n-th direct child, from 0; the list's length where it has fewer. */
uint32_t ui_def_child(ui_def_list defs, uint32_t row, uint32_t n);

/* The row with this id among row's direct children, or the list's length. */
uint32_t ui_def_choice(ui_def_list defs, uint32_t row, uint32_t id);

/* Whether a caption button is showing Restore. */
bool ui_def_restoring(const ui_ctx* c, const ui_def* d);

/* What a row says: Restore for a maximised caption button, else its label, text or command's text; empty for none.
   Valid as long as the tables and the definition are. */
dd_string ui_def_label(const ui_ctx* c, const ui_def* d);

/* The control's buffer and extra buffer in its block, as slices; empty where the row names none. */
dd_slice_u8 ui_def_buffer(const ui_ctx* c, const ui_def* d);
dd_slice_u8 ui_def_extra(const ui_ctx* c, const ui_def* d);

/* The text in the control's buffer: its bytes up to the first zero, or all of them. */
dd_string ui_def_text(const ui_ctx* c, const ui_def* d);
bool ui_is_tooltip_detail(const ui_def* d);

/* What a row shows as its text: its bound text where it has one, else its buffer's, else its label (ui_def_label). */
dd_string ui_def_shown_text(const ui_ctx* c, const ui_def* d, dd_string bound);

/* The state of another row of the view (its offsets from the same base), or null where it has none. */
void* ui_def_state(const ui_ctx* c, uint32_t row);

/* The control of the current row, the head of its state; and whether it shows, has the keyboard, is under the
   pointer, is pressed, is disabled - itself or anything holding it. */
ui_control* ui_ctx_control(const ui_ctx* c);
bool ui_ctx_focused(const ui_ctx* c);
bool ui_ctx_hot(const ui_ctx* c);
bool ui_ctx_cursor_is(const ui_ctx* c, ui_cursor cursor);
bool ui_ctx_pressed(const ui_ctx* c);
bool ui_ctx_disabled(const ui_ctx* c);

/* Whether the window has the keyboard: a focus ring and a caret show only then. */
bool ui_ctx_window_active(const ui_ctx* c);

/* Whether a point of the view, in dips, lies in the control's bounds. */
bool ui_ctx_contains(const ui_ctx* c, ld_pointf at);
ld_rectf ui_ctx_scrollport(const ui_ctx* c);
bool ui_ctx_reveal_in_scrolls(ui_ctx* c, ld_rectf target);

/* The control, or its view, is to be drawn again; laid out again. Any phase. */
void ui_ctx_dirty(ui_ctx* c);
void ui_ctx_relayout(ui_ctx* c);

/* The core is to tick the control at the clock's `at`: an animation's next step, a caret's blink, a held spin. */
void ui_ctx_wake(ui_ctx* c, double at);

/* From a phase that may not call the view - a tick, layout, paint - an event from the control: its id and via filled
   from the context where they are 0, and its item the element's index in a repeat where it is 0, heard once the
   operation in hand is done. One of the same type from the same control replaces an earlier one still waiting; a text
   an entry carries (UI_EV_CHANGE, UI_EV_COMMIT) is copied, up to 256 bytes. */
void ui_ctx_post(ui_ctx* c, const ui_event* e);

/* ---- The application's tables --------------------------------------------------------------------------------- */

/* String id of the tables (ui_app_string). */
dd_string ui_ctx_string(const ui_ctx* c, uint32_t id);

/* Command id of the tables, or null; its state byte; its text as a menu row shows it (& still in it), its icon; and
   whether it can run now: shown, enabled, and - for ui's own commands - the control with the keyboard can. */
const ui_command* ui_ctx_command(const ui_ctx* c, uint32_t id);
uint8_t ui_ctx_command_state(const ui_ctx* c, uint32_t id);
dd_string ui_ctx_command_text(const ui_ctx* c, uint32_t id);
uint32_t ui_ctx_command_icon(const ui_ctx* c, uint32_t id);
bool ui_ctx_command_enabled(ui_ctx* c, uint32_t id);

/* Menu id of the tables, or null. */
const ui_menu* ui_ctx_menu(const ui_ctx* c, uint32_t id);

/* ---- Units ---------------------------------------------------------------------------------------------------- */

/* Dips as the view's pixels; a rectangle of dips as the pixels of its layer, its edges rounded to whole pixels so
   that adjacent rectangles meet; a point of the layer's pixels as dips. */
float ui_px(const ui_ctx* c, float dips);
ld_rect ui_px_rect(const ui_ctx* c, ld_rectf dips);
ld_pointf ui_dips(const ui_ctx* c, ld_pointf pixels);

/* ---- Text through the host ------------------------------------------------------------------------------------ */

/* The face a label's style sets its text in, and the colour it draws it in. */
ui_face ui_text_style_face(uint32_t style);
ui_color ui_text_style_color(const ui_theme* theme, uint32_t style);

/* The font of a face at the view's scale (zoom 100), or at a zoom in percent; 0 where the host has none. */
draw_font ui_font(ui_ctx* c, ui_face face);
draw_font ui_font_zoomed(ui_ctx* c, ui_face face, uint32_t zoom);

/* A line's height in a face, in dips. */
float ui_text_line_height(ui_ctx* c, ui_face face);

/* The cells of a fixed-pitch face at the view's scale and a zoom in percent (0 or 100: the face's own), in dips: a
   character's advance as a laid-out line advances it - unrounded, so a grid of columns stays under the glyphs drawn on
   it - a row's height, and the baseline's depth below a row's top: what a code view, a diff, a hex view and a
   character-cell screen lay their grids by. False, all three 0, where the host has no font for the face. */
typedef struct ui_cell_metrics
{
	float width;
	float height;
	float baseline;
} ui_cell_metrics;
bool ui_text_cell_metrics(ui_ctx* c, ui_face face, uint32_t zoom, ui_cell_metrics* out);

/* The size of text in a face, wrapped at width dips where wrap says (INFINITY: no limit), in dips. Cached by the
   host's text cache; 0 by 0 where it cannot be measured. */
ld_sizef ui_text_size(ui_ctx* c, ui_face face, dd_string text, float width, bool wrap);

/* The narrowest text wraps to: its widest word, in dips. */
float ui_text_min_width(ui_ctx* c, ui_face face, dd_string text);

/* text laid out in a face within width and height dips (0 height: no box), aligned as justify says (UI_JUSTIFY_*),
   wrapped where wrap says, in the scratch arena and in pixels. Null where it cannot be: no font, no memory. */
const draw_text_layout* ui_text_layout(ui_ctx* c, ui_face face, dd_string text, float width, float height,
                                       uint32_t justify, bool wrap);

/* The byte offset of text nearest a point of a layout, in its pixels from its origin. */
uint32_t ui_text_hit(const draw_text_layout* layout, ld_pointf pixels);

/* The x, in pixels from its line's start, and the line's top of offset in a layout; false for one past it. */
bool ui_text_caret(const draw_text_layout* layout, uint32_t offset, float* x, float* top, float* height);

/* ---- Painting ------------------------------------------------------------------------------------------------- */

/* The recorder, for what the helpers do not draw: its commands are in the layer's pixels (ui_px_rect). */
draw_recorder* ui_paint_recorder(ui_paint* p);

/* The control's bounds in the layer's pixels. */
ld_rect ui_paint_bounds(const ui_paint* p);

/* Fills, in dips: a rectangle; a rounded one (radius 0: the theme's); a ring of width inside it; a line; an ellipse;
   a soft shadow of width round a rectangle. A zero colour draws nothing. */
void ui_paint_rect(ui_paint* p, ld_rectf r, ui_color color);
void ui_paint_round(ui_paint* p, ld_rectf r, float radius, ui_color color);
void ui_core_paint_rail(ui_paint* p, ld_rectf bar, ld_rectf grip_area, bool horizontal, bool hot);
void ui_paint_border(ui_paint* p, ld_rectf r, float width, float radius, ui_color color);
void ui_paint_line(ui_paint* p, ld_pointf a, ld_pointf b, float width, ui_color color);
void ui_paint_ellipse(ui_paint* p, ld_rectf r, ui_color color);
void ui_paint_shadow(ui_paint* p, ld_rectf r, float width);

/* text in a face, laid out in box as ui_text_layout lays it out and drawn there; the layout it drew, or null where
   nothing was drawn, for a caret's or a selection's place. */
const draw_text_layout* ui_paint_text(ui_paint* p, ld_rectf box, ui_face face, dd_string text, ui_color color,
                                      uint32_t justify, bool wrap);

/* A layout at origin (dips), its highlights recoloured over it - a selection, a match. */
void ui_paint_layout(ui_paint* p, const draw_text_layout* layout, ld_pointf origin, ui_color color,
                     draw_highlight_view highlights);

/* An icon's glyph, centred in box, in a face of the icon font. */
void ui_paint_icon(ui_paint* p, ld_rectf box, uint32_t icon, ui_face face, ui_color color);

/* A texture at dst, cropped to src (its pixels; empty: whole), corners of radius dips, at alpha; fitted into box as fit
   says (UI_FIT_*) - a picture of size pixels turned by orientation. */
void ui_paint_image(ui_paint* p, draw_texture_ref texture, ld_rectf dst, ld_rect src, float radius, float alpha,
                    draw_sampler sampler);
ld_rectf ui_fit_rect(ld_size size, uint32_t orientation, ld_rectf box, uint32_t fit);

/* Clips what follows to r, until the matching pop; false, pushing nothing, where clips are nested too deep, and then
   the pop must not be made. */
bool ui_paint_clip_push(ui_paint* p, ld_rectf r);
void ui_paint_clip_pop(ui_paint* p);

/* The focus ring round r, where the control has the keyboard and the window is active. */
void ui_paint_focus_ring(ui_paint* p, ld_rectf r, float radius);

/* Shapes the kinds share: a check's tick, a chevron pointing a ui_dock's way (UI_TOP: up), a radio's dot, a close
   cross, a rating's stars (0 to 5, of five). */
void ui_paint_tick(ui_paint* p, ld_rectf box, ui_color color);
void ui_paint_chevron(ui_paint* p, ld_rectf box, uint32_t towards, ui_color color);
void ui_paint_dot(ui_paint* p, ld_rectf box, ui_color color);
void ui_paint_cross(ui_paint* p, ld_rectf box, ui_color color);
void ui_paint_stars(ui_paint* p, ld_rectf box, uint32_t rating, ui_color color);

/* What follows, up to the next part or the control's end, is part `part` of the control - a record, a row - lying in
   bounds: its commands are compared with the last frame's for that part alone, so one record that changes is all that
   is drawn again. part is the kind's, unique in the control, never 0. */
void ui_paint_part(ui_paint* p, uint64_t part, ld_rectf bounds);

/* The frame is to be drawn again at the clock's `at` though nothing is updated: a blink, an animation. */
void ui_paint_want(ui_paint* p, double at);

/* Folds value into the hash of what is being painted - the control, or its part - for what changes its pixels that
   its commands do not show: a texture whose pixels were replaced in place, a video's next frame. */
void ui_paint_salt(ui_paint* p, uint64_t value);

/* ---- Scrolling ------------------------------------------------------------------------------------------------ */

/* A scroller's content and viewport as laid out, its offset held to them. ui_scroller_extend takes a content too
   long for a float to place a row precisely. */
void ui_scroller_set(ui_scroller* s, ld_sizef content, ld_sizef viewport, uint8_t axes);
void ui_scroller_extend(ui_scroller* s, ui_scroll_size content, ld_sizef viewport, uint8_t axes);
bool ui_scroller_overflows(const ui_scroller* s, uint8_t axis);
/* Moves the offset by delta dips, held to the content; true where it moved. */
bool ui_scroller_by(ui_scroller* s, ld_pointf delta);
/* Moves the offset to at, held to the content; true where it moved. */
bool ui_scroller_to(ui_scroller* s, ui_scroll_point at);
/* Moves the offset the least that shows target, a rectangle of the content; true where it moved.
   ui_scroller_reveal_at takes its corner in double. */
bool ui_scroller_reveal(ui_scroller* s, ld_rectf target);
bool ui_scroller_reveal_at(ui_scroller* s, ui_scroll_point at, ld_sizef size);

/* The offset, as the float the view's own geometry works in. */
static inline ld_pointf ui_scroller_offset(const ui_scroller* s)
{
	ld_pointf p;
	p.x = (float)s->offset.x;
	p.y = (float)s->offset.y;
	return p;
}
/* The gaps are visual only. The two hit areas meet at the seam. */
enum
{
	UI_RAIL_SCROLL_PERCENT = 60
};

static inline float ui_rail_seam(ld_rectf rail)
{
	return rail.y + rail.height * (100 - UI_RAIL_SCROLL_PERCENT) / 100.0f;
}

static inline float ui_rail_gap(float length)
{
	return length * 0.03f;
}

/* A bar's track and thumb within bounds, for an axis; empty where it does not scroll that way. */
ld_rectf ui_scroller_track(const ui_ctx* c, const ui_scroller* s, ld_rectf bounds, uint8_t axis);
ld_rectf ui_scroller_thumb(const ui_ctx* c, const ui_scroller* s, ld_rectf bounds, uint8_t axis);
/* Draws the bars within bounds. */
void ui_scroller_paint(ui_paint* p, const ui_scroller* s, ld_rectf bounds);
/* The wheel, a press and drag on a bar, Page Up and Down, Home and End: true where it took the input and moved or
   holds the bar. */
bool ui_scroller_input(ui_input_ctx* c, ui_scroller* s, ld_rectf bounds, const ui_input* in);

/* ---- Input, focus and the pointer ----------------------------------------------------------------------------- */

/* Gives the control the keyboard, scrolling it into view (ui_ctx_focused says whether it has it). */
void ui_input_focus(ui_input_ctx* c);

/* The control holds the pointer until the release or ui_input_release: its moves and its release come to it wherever
   they are. */
void ui_input_capture(ui_input_ctx* c);
void ui_input_release(ui_input_ctx* c);
void ui_ctx_release_capture(const ui_ctx* c);
bool ui_input_captured(const ui_input_ctx* c);
/* Moves the press that from_row of view holds to to_row of the same view, whose moves and release then come to it:
   false, and nothing moved, where from_row holds no press or to_row lies in a repeat. */
bool ui_capture_hand_over(ui_window* w, ui_view* view, uint32_t from_row, uint32_t to_row);

/* The pointer's shape while it is over the control. */
void ui_input_cursor(ui_input_ctx* c, ui_cursor cursor);

/* What a hover tooltip asks the view about where the pointer is over the control - a squiggle's range, a record - as
   the control takes a pointer move: UI_Q_TOOLTIP's item, and the area of the control (dips) it holds for. Another
   item, or the pointer leaving the area, takes the tooltip down and starts the wait again. A control that says one is
   asked though its row lacks UI_TOOLTIP; area empty: nothing here asks one. */
void ui_input_tooltip(ui_input_ctx* c, uint64_t item, ld_rectf area);
void ui_input_tooltip_part(ui_input_ctx* c, uint64_t item, int64_t value, ld_rectf area);
uint64_t ui_ctx_tooltip_subject(const ui_ctx* c, int64_t value, ld_rectf* area);
void ui_ctx_tooltip_cancel(const ui_ctx* c, int64_t value);

/* Where the IME composes: the caret, in dips, while the control takes text. */
void ui_input_ime(ui_input_ctx* c, ld_rectf caret);

/* Whether a key is plain - no Ctrl, Alt or Meta - so that it types or moves rather than runs a command; AltGr counts
   as plain. A key and its modifiers as one chord. */
bool ui_key_plain(const ui_input* in);
uint16_t ui_key_chord(const ui_input* in);

/* Whether the press of this input moved from origin far enough to be a drag (the theme's drag). */
bool ui_input_dragged(const ui_input_ctx* c, ld_pointf origin, ld_pointf at);

/* The clipboard's text into the scratch arena, empty where it has none; and the clipboard set. */
dd_string ui_input_clipboard(ui_input_ctx* c);
void ui_input_clipboard_set(ui_input_ctx* c, dd_string text);

/* Begins dragging out what the view's UI_Q_DRAG answers for the control's selection; false where nothing goes. */
bool ui_input_drag_out(ui_input_ctx* c, ui_selection selection);

/* What a drag from outside may do where it is over the control, as the control takes UI_IN_DRAG_ENTER or _OVER, and
   what it did, as it takes UI_IN_DROP: a UI_EFFECT_* of those the input's effects say the source allows, 0 where it
   may not land - what the platform tells the system (ui_window_drop_effect). Where it names several, a copy is chosen
   before a move before a link; one the source does not allow is none. A control that takes the input and says nothing
   has, over it, the first the source allows of a copy, a move and a link, and at the drop what it last said. */
void ui_input_drop_effect(ui_input_ctx* c, uint32_t effects);
bool ui_input_local_drag(const ui_input_ctx* c);

/* ---- Events to the view --------------------------------------------------------------------------------------- */

/* Tells the view what the control means: an event of type from the control (id is its id, via the input's), with item
   and one of a value, a number or a text. The answer the view gave: UI_DEFAULT, UI_DONE. Never called from paint or
   layout; the core delivers it after the operation returns where a callback is running. */
uint32_t ui_emit(ui_input_ctx* c, uint16_t type, uint64_t item);
uint32_t ui_emit_value(ui_input_ctx* c, uint16_t type, uint64_t item, int64_t value);
uint32_t ui_emit_number(ui_input_ctx* c, uint16_t type, uint64_t item, double number);
uint32_t ui_emit_text(ui_input_ctx* c, uint16_t type, uint64_t item, dd_string text);
/* A whole event, its id and via filled from the context where they are 0. */
uint32_t ui_emit_event(ui_input_ctx* c, const ui_event* e);
bool ui_query_code_link(ui_ctx* c, txt_location at, uint32_t style, txt_selection* span, bool* passive);

/* From layout, which may not call the view: the records the control shows now - after a resize, a binding, a scroll
   layout made - heard as UI_EV_RANGE once the operation in hand is done. A later call for the same control before
   then replaces an earlier one. */
void ui_layout_range(ui_layout* l, ui_range range);

/* Runs a command from the control - a button's, a menu row's - as UI_EV_COMMAND to the view with the keyboard and
   then the window, unless the control with the keyboard runs it itself (ui's own commands). */
void ui_emit_command(ui_input_ctx* c, uint32_t command, uint64_t item);

/* ---- Queries -------------------------------------------------------------------------------------------------- */

/* Asks the view a question from the control: q's id and via are filled where they are 0. The answer is in *answer,
   valid until the next query; the view's code: UI_ANSWERED, or UI_DEFAULT where it said nothing. Any phase. */
uint32_t ui_query(ui_ctx* c, const ui_event* q, const ui_reply** answer);

/* What an answer holds. */
dd_string ui_answer_text(const ui_reply* r);
dd_string ui_answer_detail(const ui_reply* r);
bool ui_answer_picture(const ui_reply* r, draw_texture_ref* texture, ld_size* size); /* false: none, or pending */
bool ui_answer_pending(const ui_reply* r);
bool ui_answer_bool(const ui_reply* r, bool fallback);
uint32_t ui_answer_effect(const ui_reply* r);
size_t ui_answer_choices(const ui_reply* r);
ui_choice ui_answer_choice(const ui_reply* r, size_t index);
size_t ui_answer_paths(const ui_reply* r);
dd_string ui_answer_path(const ui_reply* r, size_t index);
size_t ui_answer_nodes(const ui_reply* r);
ui_access_node ui_answer_node(const ui_reply* r, size_t index);

/* The picture the view has for item, wanting pixels: UI_PICTURE_SHOWN with *texture and *size, UI_PICTURE_PENDING
   while it loads, UI_PICTURE_NONE where it has none. */
enum
{
	UI_PICTURE_NONE = 0,
	UI_PICTURE_SHOWN,
	UI_PICTURE_PENDING
};
uint32_t ui_query_picture(ui_ctx* c, uint64_t item, ld_size pixels, draw_texture_ref* texture, ld_size* size,
                          uint32_t* fallback_icon);

/* A query answered by text - UI_Q_TOOLTIP, UI_Q_LINE, UI_Q_CELL, UI_Q_WHY - for item and value: the text, valid until
   the next query, and whether the view answered. */
bool ui_query_text(ui_ctx* c, uint16_t type, uint64_t item, int64_t value, dd_string* out);

/* ---- The control's popup -------------------------------------------------------------------------------------- */

enum
{
	UI_POPUP_ROWS = 96,  /* the rows a list popup holds */
	UI_POPUP_TEXT = 4096 /* their text */
};

/* A list popup below anchor (dips in the view), owned by the control: a dropdown's choices, an edit's completions, a
   breadcrumb's children, the keyboard on row selected - 1 (0: none). Its rows are added after it is opened,
   copied; its news come to the control's popup operation. DD_LIMIT where the window's popups are all open. */
dd_status ui_popup_list(ui_input_ctx* c, ld_rectf anchor, uint32_t selected);
dd_status ui_popup_add(ui_input_ctx* c, const ui_choice* choice);

/* A menu of the tables below anchor, owned by the control: a menu button's, a split button's, the menu bar's titles.
   Its commands run as UI_EV_COMMAND with item. */
dd_status ui_popup_menu(ui_input_ctx* c, uint32_t menu, ld_rectf anchor, uint64_t item);

/* Moves the keyboard's row in the control's open popup by delta, or chooses it - the keys that work a list stay with
   its owner, an edit. True where a popup is open. */
bool ui_popup_step(ui_input_ctx* c, int32_t delta);
bool ui_popup_choose(ui_input_ctx* c);

/* Closes the control's popup, if it has one open; and whether it has. */
void ui_popup_close(ui_ctx* c);
bool ui_popup_is_open(const ui_ctx* c);

/* A popup of the control's own, of size dips, below anchor (dips in the view): a picker its kind draws and works
   through its popup_paint and popup_input operations. The keyboard stays with the control; a dismissal comes to its
   popup operation, and it closes with ui_popup_close. DD_LIMIT where the window's popups are all open. */
dd_status ui_popup_custom(ui_input_ctx* c, ld_rectf anchor, ld_sizef size);

/* ---- Bindings ------------------------------------------------------------------------------------------------- */

/* Whether records are bound as bind.h says they must be: every field inside the stride, the order's indices below
   count, the sections covering the order in turn, a key field. */
dd_status ui_binding_check(const ui_binding* b);

/* Whether every tagged word still holds the value it held when bound: nothing the binding points at was freed or
   moved. The readers below stop the program for a binding that is not. */
bool ui_binding_live(const ui_binding* b);

/* The positions a binding shows (its order's, or every record's), and the record at a position. */
uint32_t ui_binding_count(const ui_binding* b);
uint32_t ui_binding_record(const ui_binding* b, uint32_t position);

/* A record's bytes, by its index (the ring's first applied). */
uint8_t* ui_binding_at(const ui_binding* b, uint32_t record);

/* The n-th field of a use, from 0, or null; and a field's index in the table. */
const ui_field* ui_binding_field(const ui_binding* b, uint32_t use, uint32_t n);
uint32_t ui_binding_field_index(const ui_binding* b, const ui_field* f);

/* A record's key, and its state byte, read and written; 0 where it has no state field. */
uint64_t ui_record_key(const ui_binding* b, const uint8_t* record);
uint8_t ui_record_state(const ui_binding* b, const uint8_t* record);
void ui_record_set_state(const ui_binding* b, uint8_t* record, uint8_t state);

/* A field of a record as a number - a WH32 its width, its height in the high 32 bits - and as text - REF, STRING,
   CHARS and TEXT_ID - resolved through the base and the tables; numbers are 0 and texts empty for a type that is
   neither. */
uint64_t ui_field_u64(const ui_field* f, const uint8_t* record);
int64_t ui_field_i64(const ui_field* f, const uint8_t* record);
double ui_field_f64(const ui_field* f, const uint8_t* record);
dd_string ui_field_string(const ui_ctx* c, const ui_binding* b, const ui_field* f, const uint8_t* record);

/* A field as a person reads it - a size, a time in the user's zone, 4000 x 3000, a number to its digits, the view's
   answer for UI_TYPE_QUERY - added to out. */
void ui_field_format(ui_ctx* c, const ui_binding* b, const ui_field* f, const uint8_t* record, uint64_t key,
                     ld_string_buf* out);

/* The position of the record of key, looked for outward from hint (a position it was at), or UINT32_MAX. */
uint32_t ui_binding_find(const ui_binding* b, uint64_t key, uint32_t hint);

/* A binding read in a loop over its records: checked live once, when made, and its key and state fields looked up
   once, so that a walk of 100k records pays for neither per record. Valid until the binding is bound again. */
typedef struct ui_binding_reader
{
	const ui_binding* binding;
	const ui_field* key;   /* null: none */
	const ui_field* state; /* null: the records have no state byte */
	uint32_t positions;    /* the positions it shows */
	uint32_t count;        /* its records, the order's or not */
} ui_binding_reader;

ui_binding_reader ui_binding_read(const ui_binding* b);

/* The record at a position, and by its index; null past the end. */
uint8_t* ui_reader_at(const ui_binding_reader* r, uint32_t position);
uint8_t* ui_reader_record(const ui_binding_reader* r, uint32_t record);

/* A record's key, and its state byte read and written, through the fields the reader found. */
uint64_t ui_reader_key(const ui_binding_reader* r, const uint8_t* record);
uint8_t ui_reader_state(const ui_binding_reader* r, const uint8_t* record);
void ui_reader_set_state(const ui_binding_reader* r, uint8_t* record, uint8_t state);

/* The section a position is in, or UINT32_MAX for a binding with none. */
uint32_t ui_binding_section(const ui_binding* b, uint32_t position);

/* ---- Editing a line of text (src/ui/core/line.c) -------------------------------------------------------------- */

/* What ui_line_input and ui_line_command did. */
enum
{
	UI_LINE_TAKEN = 0x01,   /* it took the input */
	UI_LINE_CHANGED = 0x02, /* the text changed: the view hears UI_EV_CHANGE from the caller */
	UI_LINE_MOVED = 0x04,   /* the caret or the selection moved */
	UI_LINE_COMMIT = 0x08,  /* Enter: the caller commits */
	UI_LINE_CANCEL = 0x10   /* Escape */
};

/* ui_line_input's and ui_line_paint's flags. */
enum
{
	UI_LINE_MULTILINE = 0x01, /* Enter is a new line, and Up and Down move between lines */
	UI_LINE_PASSWORD = 0x02,  /* shown as dots; nothing is copied */
	UI_LINE_READ_ONLY = 0x04, /* selected and copied, never changed */
	UI_LINE_NUMERIC = 0x08    /* takes digits, a sign, a point and an exponent only */
};

/* The line's text from its buffer: its bytes up to len. */
dd_string ui_line_text(const ui_line* line, dd_slice_u8 buffer);

/* Takes the buffer's text, its bytes up to the first zero, as the line's whole text: the caret at its end, the
   history cleared. */
void ui_line_reset(ui_line* line, dd_slice_u8 buffer);

/* Replaces the whole text with text, cut to the buffer at a character's boundary, as one step of the history. */
void ui_line_set(ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, dd_string text);

/* Keys, typed text, the IME's composition, a press and its drag (box is where the text lies, in dips, as painted):
   moving, selecting, typing, deleting, the clipboard's keys and undo's. UI_LINE_* of what it did. */
uint32_t ui_line_input(ui_input_ctx* c, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, ld_rectf box, ui_face face,
                       uint32_t flags, const ui_input* in);

/* ui's own commands on the line: UI_CMD_CUT, COPY, PASTE, DELETE, SELECT_ALL, UNDO, REDO. With run false, whether it
   can; with run true, UI_LINE_* of what it did. */
uint32_t ui_line_command(ui_input_ctx* c, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, uint32_t flags,
                         uint32_t command, bool run);

/* Draws the line's text in box - its selection, its composition underlined, its caret where it has the keyboard and
   the blink shows it - scrolled to keep the caret in view; cue, in the placeholder's colour, where it is empty. */
void ui_line_paint(ui_paint* p, ui_line* line, dd_slice_u8 buffer, ld_rectf box, ui_face face, uint32_t flags,
                   ui_color color, dd_string cue);

/* The size the text asks in a face, in dips: one line's height, and its lines' with UI_LINE_MULTILINE at width. */
ld_sizef ui_line_measure(ui_ctx* c, const ui_line* line, dd_slice_u8 buffer, ui_face face, uint32_t flags, float width);

/* Puts the IME at the line's caret, its text in box as ui_line_paint lays it out: an inline edit box a control draws
   itself, a rename in place. ui_line_input does it as the keyboard comes and after each input it takes; call this
   where the box moves, the edit begins, or the control takes its focus before the line sees it. */
void ui_line_ime(ui_input_ctx* c, const ui_line* line, dd_slice_u8 buffer, ld_rectf box, ui_face face, uint32_t flags);

/* ---- Markdown, drawn (src/ui/controls/markdown.c, for UI_MARKDOWN, UI_TRANSCRIPT and tooltips) ---------------- */

/* The size Markdown source asks at width, in dips. */
ld_sizef ui_md_measure(ui_ctx* c, dd_string source, float width);

/* Draws source in box, its link hot_link (+ 1; 0: none) underlined and its selection [anchor, caret) - byte offsets
   of the source - highlighted. */
void ui_md_paint(ui_paint* p, dd_string source, ld_rectf box, uint32_t hot_link, uint32_t anchor, uint32_t caret);

/* What lies at a point of source laid out in box: its byte offset, and the link there + 1 with its target, 0 where
   none. */
uint32_t ui_md_hit(ui_ctx* c, dd_string source, ld_rectf box, ld_pointf at, uint32_t* link, dd_string* target);

/* ---- Templates (src/ui/controls/templates.c, for the collections) --------------------------------------------- */

enum
{
	UI_TEMPLATE_ROWS = 64
};

/* The size a template asks for one record at width, in dips; and draws the record in box, its state byte saying how
   (selected, focused, cut). The template's UI_PICTURE asks the view for the record's picture. */
ld_sizef ui_template_measure(ui_ctx* c, const ui_template* t, const ui_binding* b, const uint8_t* record, float width);
void ui_template_paint(ui_paint* p, const ui_template* t, const ui_binding* b, const uint8_t* record, uint64_t key,
                       ld_rectf box, uint8_t state);

/* ---- The snapshot --------------------------------------------------------------------------------------------- */

/* Adds a node below the control's - a record, a row - with entry's fields, copied. False where the snapshot's scratch
   refused it. */
bool ui_snapshot_add(ui_snapshot_ctx* s, const ui_snapshot_entry* entry);

/* The nodes added after push go below the node added last, until the matching pop. */
void ui_snapshot_push(ui_snapshot_ctx* s);
void ui_snapshot_pop(ui_snapshot_ctx* s);

/* ---- Transitions ---------------------------------------------------------------------------------------------- */

/* A curve (UI_CURVE_*) at t, from 0 to 1 along the transition: 0 at 0 and 1 at 1, held between. */
float ui_curve(uint32_t curve, float t);

/* How far a transition that began at start and lasts duration seconds is at now, from 0 to 1, through its curve;
   1 where duration is 0 or the window keeps still. */
float ui_transition_at(const ui_ctx* c, double start, double duration, uint32_t curve);

/* ---- Formatting ----------------------------------------------------------------------------------------------- */

/* A size as a person reads it - 1.2 MB, 512 bytes; a duration of milliseconds as 1:02:03; a number to digits
   decimals - added to out. */
void ui_format_bytes(uint64_t bytes, ld_string_buf* out);
void ui_format_duration(int64_t ms, ld_string_buf* out);
void ui_format_number(double value, uint32_t digits, ld_string_buf* out);

/* A time in the user's zone and locale, through the host, added to out. */
void ui_format_time(ui_ctx* c, int64_t seconds, uint32_t style, ld_string_buf* out);

#endif

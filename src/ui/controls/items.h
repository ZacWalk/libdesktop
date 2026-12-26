// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the collection engine the bound kinds share - UI_LIST (including trees), UI_TABLE, UI_TILES, and
// UI_PROPERTIES - private to their family (items.c, list.c, tiles.c, templates.c). Records are read in
// place through the binding's field table, and a collection's control state is a byte in each record: the selection,
// the keyboard's cursor, a tree's open records, what a drag is over. Where records lie is a geometry the kind describes
// for each call: a grid of cells under the binding's section headings (tiles, and lists whose rows are one height), or
// a flow of lines of their own heights (trees, properties, transcripts, lists of templates of several heights). Only
// what shows is visited, so a hundred thousand records lay out and scroll as a few dozen do. Coordinates are the view's
// dips but where a declaration says the content's: dips from the content's top-left corner, before it is scrolled.

#ifndef LIBDESKTOP_UI_CONTROLS_ITEMS_H
#define LIBDESKTOP_UI_CONTROLS_ITEMS_H

#include "ui_internal.h"

/* ---- Where records lie ---------------------------------------------------------------------------------------- */

/* How a collection lays its positions out. */
typedef enum ui_items_mode
{
	UI_ITEMS_GRID = 0, /* cells of one size in rows of `columns`, each section's under its heading */
	UI_ITEMS_FLOW = 1, /* a line a position, each of the height the kind's line function gives it */
	UI_ITEMS_ROWS = 2  /* positions in justified rows, each row's first/count/height and each cell's x/width */
} ui_items_mode;

/* One justified row (UI_ITEMS_ROWS). */
typedef struct ui_items_row
{
	uint32_t first;   /* first position in this row */
	uint32_t count;   /* number of positions in this row */
	uint32_t section; /* section index (0-based), or UINT32_MAX if no sections */
	float y;          /* row's top in content dips */
	float height;     /* row's height in content dips */
} ui_items_row;

/* One cell in a justified row (UI_ITEMS_ROWS), indexed by position. */
typedef struct ui_items_cell
{
	float x;      /* cell's left in content dips */
	float width;  /* cell's width in content dips */
	float aspect; /* record's cached aspect ratio (width / height), or 0 when none */
} ui_items_cell;

/* One section in UI_ITEMS_ROWS. */
typedef struct ui_items_row_section
{
	uint32_t first_row; /* index of first row in rows[] */
	uint32_t row_count; /* number of rows in this section (0 if collapsed or empty) */
	float top;          /* heading's top in content dips */
	float bottom;       /* where the next section's heading starts */
	size_t detail_fit;  /* index into fitted column widths, or SIZE_MAX */
} ui_items_row_section;

/* What a flow's kind says of one position, as a walk comes to it. */
typedef struct ui_items_line
{
	float heading;  /* the height of a heading before its line - a group's, a section's - or 0 for none */
	float height;   /* its line's height; 0: it does not show (under a closed record, in a closed group) */
	uint32_t group; /* the section or group it is in, from 0; UINT32_MAX for none */
	uint32_t depth; /* a tree's depth, from 0 */
} ui_items_line;

/* A flow's kind, asked about each position in turn by a walk that goes forward from position 0, or from an anchor the
   walk has passed before. walk is the kind's own state, carried from one position to the next: on entry, what the
   call for the position before left (the geometry's `walk` at position 0), and the call writes what the next is to
   find. It writes *out whole. */
typedef void ui_items_line_fn(void* ctx, uint32_t position, uint32_t* walk, ui_items_line* out);

/* A collection's geometry for one call, built by its kind from its state and bounds. */
typedef struct ui_items_geo
{
	const ui_binding* binding;
	ui_items* items;  /* where a flow's walks keep their anchor */
	ld_rectf area;    /* where records show, in the view's dips: the viewport, which the scroller scrolls */
	ld_pointf offset; /* the content's point at the area's top-left corner: the scroller's offset */
	float width;      /* the content's width, in dips */
	float pad;        /* room above the first line and below the last */
	uint32_t mode;    /* ui_items_mode */
	/* A grid's */
	uint32_t columns; /* cells in a row, at least 1 */
	float inset;      /* room at a row's left, before its first cell */
	float cell_width;
	float cell_height;
	float gap_x;         /* between cells across */
	float gap_y;         /* between rows of cells */
	float heading;       /* a section heading's height; 0: sections are not headed */
	float section_gap;   /* room below each section but the last */
	bool centered_strip; /* one unsectioned row; inset is the left edge of center_column */
	uint32_t center_column;
	/* A flow's */
	ui_items_line_fn* line;
	void* line_ctx;
	uint32_t walk; /* the walk's state at position 0 */
	bool trailing_heading;
	/* What a line's height depends on besides its record and the width - theme, fonts, row height - folded to a
	   number; 0: the kind does not say, and every layout walks every line. Else the lines' heights are kept between
	   layouts, and a record's change (ui_items_changed) walks only from it. */
	uint64_t metrics;
	bool forward; /* a line depends on its record and those before it alone: closing one hides only lines after it */
	/* Rows' (UI_ITEMS_ROWS) */
	const ui_items_row* rows;
	uint32_t row_count;
	uint32_t row_section_count;
	const ui_items_cell* row_cells;
	const ui_items_row_section* row_sections;
	const float* detail_fits;
	float rows_extent;
} ui_items_geo;

/* What lies at a place of the content: a record, or a heading. */
typedef enum ui_items_spot_kind
{
	UI_ITEMS_SPOT_NONE = 0,
	UI_ITEMS_SPOT_RECORD,
	UI_ITEMS_SPOT_HEADING
} ui_items_spot_kind;

typedef struct ui_items_spot
{
	uint32_t kind;     /* ui_items_spot_kind */
	uint32_t position; /* a record's position; a heading's, the first position under it */
	uint32_t section;  /* the section or group it is in, from 0; UINT32_MAX for none */
	uint32_t depth;    /* a tree's record's depth */
	ld_rectf rect;     /* in the content's dips */
} ui_items_spot;

/* Called for each spot a visit finds, in order; false stops the visit. */
typedef bool ui_items_visit_fn(void* ctx, const ui_items_spot* spot);

/* The content's height: every section's rows, or every line of a flow - which walks them all, and starts its anchor
   again at position 0. */
float ui_items_extent(ui_items_geo* g);

/* Visits every heading and every record whose rectangle meets content, a rectangle of the content, in order. A flow
   walks from its anchor, or from position 0 where the rectangle lies above it, and leaves its anchor at the last
   position it passed before the rectangle's top. */
void ui_items_visit(ui_items_geo* g, ld_rectf content, ui_items_visit_fn* fn, void* ctx);

/* Visits every record from position `from` to `to`, both included, in order, that shows. */
void ui_items_each(ui_items_geo* g, uint32_t from, uint32_t to, ui_items_visit_fn* fn, void* ctx);

/* The rectangle of the record at position, in the content's dips; false where it does not show. */
bool ui_items_rect(ui_items_geo* g, uint32_t position, ld_rectf* out);

/* What lies at a point of the content. */
ui_items_spot ui_items_hit(ui_items_geo* g, ld_pointf content);

/* The position that shows nearest a point of the content, or UINT32_MAX where none shows. */
uint32_t ui_items_nearest(ui_items_geo* g, ld_pointf content);

/* The position the keyboard moves to from position: columns across (a grid's left and right; a flow's are none) and
   rows down, negative up; held to what shows. UINT32_MAX where none shows. */
uint32_t ui_items_step(ui_items_geo* g, uint32_t position, int32_t across, int32_t down);

/* The first or the last position that shows; UINT32_MAX where none does. */
uint32_t ui_items_end(ui_items_geo* g, bool last);

/* A rectangle of the content in the view's dips, and a point of the view in the content's. */
ld_rectf ui_items_to_view(const ui_items_geo* g, ld_rectf content);
ld_pointf ui_items_to_content(const ui_items_geo* g, ld_pointf view);

/* Starts a flow's walks at position 0 again: after a binding, an expand, a change of width. */
void ui_items_flow_reset(ui_items* items);

/* The record of key changed: its line is taken again and compared with what the last layout kept. False: its line is
   as it was, and only drawing is due; true: the flow changed - its walks begin again where they must - and a layout is
   due. key 0, or a kind that names no metrics: every line, true. */
bool ui_items_changed(ui_items_geo* g, uint64_t key);

/* ---- A call ----------------------------------------------------------------------------------------------------- */

typedef struct ui_items_call ui_items_call;

/* Where a record's title lies in its cell, both in the view's dips: what a rename edits in place, and a slow second
   click lands on to begin one. */
typedef ld_rectf ui_items_title_fn(const ui_items_call* k, uint32_t position, ld_rectf cell);

/* A heading, as its kind describes it: a section's or a group's. */
typedef struct ui_items_heading
{
	dd_string title;
	uint64_t key;   /* what its events carry: a section's key; 0 for none */
	uint32_t count; /* the records under it */
	uint32_t icon;
	bool closable; /* it opens and closes */
	bool closed;
} ui_items_heading;

/* The heading at a spot; text is room the kind may write its title into. Null: the binding's section's. */
typedef void ui_items_heading_fn(const ui_items_call* k, const ui_items_spot* spot, ld_string_buf* text,
                                 ui_items_heading* out);

/* What the kind adds to a record's entry in the snapshot - a tree's open state - after the engine's. */
typedef void ui_items_entry_fn(const ui_items_call* k, uint32_t position, ui_snapshot_entry* entry);
typedef void ui_items_section_snapshot_fn(const ui_items_call* k, ui_snapshot_ctx* sc, const ui_items_spot* spot);
typedef bool ui_items_headings_visit_fn(const ui_items_call* k, const ui_items_spot* spot, ui_items_visit_fn* fn,
                                        void* ctx);

/* What an engine call works on, built by the kind for each operation. */
struct ui_items_call
{
	ui_ctx* c;
	ui_input_ctx* input; /* the context events go through: an input's, an action's; null in other phases */
	ui_layout* layout;   /* arrange's: what the range goes through where there is no input; null elsewhere */
	const ui_def* d;
	ui_control* control;
	ui_items* items;
	ui_items_geo geo;
	float track_inset;            /* a shared scrollbar starts below the top of its viewport */
	uint32_t kind;                /* the ui_kind */
	uint32_t role;                /* the ui_role of its records in the snapshot */
	ui_items_title_fn* title;     /* null: a title lies across the whole cell */
	ui_items_heading_fn* heading; /* null: the binding's sections */
	ui_items_entry_fn* entry;     /* null: nothing more */
	ui_items_section_snapshot_fn* section_snapshot;
	ui_items_headings_visit_fn* link_headings; /* optional: splits stacked decorative headings */
	void* self;                                /* the kind's state, for its functions */
	bool no_bar; /* the scroller draws no bar - the tiles' minimap stands in for it - so a press is
	                never the bar's; the wheel still scrolls */
	bool parent_scroll;
	bool gallery_selection;
	bool stop_at_ends;
	uint64_t selection_pin;
};

ld_rectf ui_items_viewport(const ui_items_call* k);

static inline uint64_t ui_items_section_heading_key(const ui_items_call* k, const ui_section* s)
{
	return k->kind == UI_TILES && (s->flags & UI_SECTION_STATIC_HEADING) != 0 ? 0 : s->key;
}

/* The heading at a spot: the kind's, or the binding's section's. */
ui_items_heading ui_items_heading_at(const ui_items_call* k, const ui_items_spot* spot, ld_string_buf* text);

/* ---- Records, their keys and their state ---------------------------------------------------------------------- */

/* The record at a position, its bytes, its key, its state byte (0 without a state field). */
uint8_t* ui_items_record(const ui_binding* b, uint32_t position);
uint64_t ui_items_key(const ui_binding* b, uint32_t position);
uint8_t ui_items_state(const ui_binding* b, uint32_t position);

/* Whether the record of key is selected: its state byte's bit, or - without a state field - it is the focus. */
bool ui_items_selected(const ui_items* items, const ui_binding* b, uint32_t position);

/* The position of key: by an index of the keys where the binding is long, else the focus's hint tried first;
   UINT32_MAX where it is not bound. */
uint32_t ui_items_find(const ui_items* items, uint64_t key);

/* The index of keys is built again at the next find: a record's key changed in place. */
void ui_items_forget(ui_items* items);

/* Frees the engine's blocks - the key index, the selection's keys, a flow's marks, the kind's block: the kind's
   close. */
void ui_items_close(ui_items* items);

/* A block of size bytes the kind keeps between calls, from the engine's allocator, freed at ui_items_close; null where
   the collection has no blocks or the allocator refuses. *fresh: its bytes are not what the kind last left in them -
   it was just made, at another size, or ui_items_forget or ui_items_kind_stale let it go - and are to be filled. */
void* ui_items_kind_block(ui_items* items, size_t size, bool* fresh);

/* What the kind keeps in its block is out of date: a record it measured changed. */
void ui_items_kind_stale(ui_items* items);

/* A record's title as text - its title field's, through the base and the tables - and its other fields as a person
   reads them, joined, into out. */
dd_string ui_items_title(ui_ctx* c, const ui_binding* b, uint32_t position);
void ui_items_describe(ui_ctx* c, const ui_binding* b, uint32_t position, ld_string_buf* out);

/* Whether the binding's title is renamed in place: its field says so, and the row has a buffer for the text. */
bool ui_items_can_rename(const ui_items_call* k);

/* Stops the program where the bound base block's tag is not the binding's generation: the block was freed or replaced
   without a binding again. */
void ui_items_check_base(const ui_binding* b);

/* ---- The engine's operations ---------------------------------------------------------------------------------- */

/* The view is shown: what a zeroed state starts as. */
void ui_items_init(ui_items_call* k);

/* A binding, which the core has checked, or none: kept in items, its focus, anchor and selection held to the keys
   still bound, a rename of a key no longer bound ended. DD_INVALID_ARGUMENT for a binding that is not of records. It
   takes no call, so no kind lays out over the binding it replaces, whose records may be freed already. */
dd_status ui_items_bind(ui_ctx* c, ui_items* items, bool gallery_selection, const ui_bound* bound);

/* The selection, as UI_EV_SELECT carries it. */
ui_selection ui_items_selection(const ui_items* items);

/* Counts the selection again from the records' bits - the application wrote them - and holds the cursor's bit. */
void ui_items_sync_selection(ui_items* items);

/* Pointer, keys, text, drags and drops, after the kind has taken what is its own: a heading's press, a chevron, a
   column's edge. True: taken. */
bool ui_items_input(ui_items_call* k, const ui_input* in);
ld_rectf ui_items_scroll_bounds(const ui_items_call* k);

/* The commands a collection runs: select all, rename, the context menu, and the line's while a rename is open. */
bool ui_items_command(ui_items_call* k, uint32_t command, bool run);

/* A slow second click's rename, once the double click's time has passed. True: still waiting. */
bool ui_items_tick(ui_items_call* k, double now);

/* Scrolls so that the record of key shows. */
void ui_items_reveal(ui_items_call* k, uint64_t key);

/* Scrolls so that the record at position shows; true where the offset moved. */
bool ui_items_reveal_position(ui_items_call* k, uint32_t position);

/* What items->due holds: what waits for a context to be told through. */
enum
{
	UI_ITEMS_DUE_RANGE = 0x01, /* the range, to the view: at the next input or layout */
	UI_ITEMS_DUE_IME = 0x02    /* the IME, to the rename's caret: at the next input */
};

/* The first position that shows and how many records show, written into items->first and items->shown; and, where
   they changed or the records were bound again, UI_EV_RANGE to the view - from the first record that shows to the
   last - through the input's context or the layout's, and where there is neither at the next layout, which it asks
   for. A rename's IME follows its box. */
void ui_items_range(ui_items_call* k);

/* The records the snapshot holds, below the control's node: those that show and those about them, the focus among
   them, with the count in the node's value. */
void ui_items_snapshot(ui_items_call* k, ui_snapshot_ctx* s, ui_snapshot_entry* node);

/* The agent's and a screen reader's actions on a collection and its records. */
dd_status ui_items_act(ui_items_call* k, const ui_action* action);

/* Selects the record at position as a click with these modifiers would, moves the keyboard's cursor to it, shows it,
   and tells the view. */
void ui_items_click(ui_items_call* k, uint32_t position, uint16_t mods);

/* Opens a rename of the record of key in place: its title in the row's buffer, its name before the extension
   selected. False where it cannot be renamed. */
bool ui_items_rename_begin(ui_items_call* k, uint64_t key);

/* Ends the rename: committed - the view hears UI_EV_RENAME where the text changed - or cancelled (UI_EV_CANCEL). */
void ui_items_rename_end(ui_items_call* k, bool commit);

/* ---- Painting ------------------------------------------------------------------------------------------------- */

/* The colours a record is drawn in, from its state byte and whether it is under the pointer. */
typedef struct ui_items_look
{
	ui_color ground; /* 0: none */
	ui_color text;
	ui_color muted;
	ui_color border; /* a drop target's ring; 0: none */
	float alpha;     /* a cut record's pictures */
	bool focused;    /* the keyboard's cursor is on it, and the control has the keyboard */
	bool selected;
} ui_items_look;

ui_items_look ui_items_look_of(const ui_items_call* k, uint8_t state, uint64_t key);

/* A record's ground, ring and focus ring in rect (view dips), as its look says. */
void ui_items_paint_ground(ui_paint* p, const ui_items_call* k, const ui_items_look* look, ld_rectf rect, float radius);

/* A section's or a group's heading across rect (view dips): its title, its count, a chevron where it opens and
   closes. */
void ui_items_paint_heading(ui_paint* p, const ui_items_call* k, ld_rectf rect, const ui_items_heading* h);

/* The rename's line over the record of position, whose cell lies at rect (view dips), at its title's place. */
void ui_items_paint_rename(ui_paint* p, const ui_items_call* k, uint32_t position, ld_rectf rect);

/* The band a drag selects by, over the area. */
void ui_items_paint_band(ui_paint* p, const ui_items_call* k);

/* One line of text in a face, centred down box (view dips), as justify lays it across. */
void ui_items_paint_line(ui_paint* p, ld_rectf box, ui_face face, dd_string text, ui_color color, uint32_t justify);

/* A field's header label (resolved label text ID or literal text). */
dd_string ui_items_field_label(ui_ctx* c, const ui_field* f);

/* A field's display text: direct string when text-typed, else formatted into room. */
dd_string ui_items_field_text(ui_ctx* c, const ui_binding* b, const ui_field* f, const uint8_t* record, uint64_t key,
                              ld_string_buf* room);

/* A column header cell: padded label and optional sort chevron (UI_TABLE and UI_TILES detail headers). */
void ui_items_paint_column_header(ui_paint* p, ld_rectf cell, float pad, dd_string label, bool right, bool sorted,
                                  bool descending);

/* A colour at a share of its alpha. */
ui_color ui_items_fade(ui_color color, float share);
ui_color ui_tiles_title_color(const ui_theme* theme, const ui_binding* b, const uint8_t* record, ui_color fallback);

/* A part's number for the damage of a record, a heading, a column, a bar: unique in the control, never 0. */
uint64_t ui_items_part(uint32_t what, uint64_t value);

enum
{
	UI_ITEMS_PART_RECORD = 1,
	UI_ITEMS_PART_HEADING,
	UI_ITEMS_PART_HEADER,   /* a table's headings */
	UI_ITEMS_PART_MAP,      /* the tiles' minimap */
	UI_ITEMS_PART_MAP_VIEW, /* the tiles' minimap viewport indicator */
	UI_ITEMS_PART_BAR,      /* the scroll bar */
	UI_ITEMS_PART_BAND      /* the band a drag selects by */
};

/* ---- Templates (templates.c) ---------------------------------------------------------------------------------- */

/* A built-in template's rows name the binding's fields by use rather than by index: `field` is UI_TEMPLATE_BY_USE
   + 256 times which of the fields of that use, from 0, + the use. A row whose field the binding lacks takes no
   room. */
enum
{
	UI_TEMPLATE_BY_USE = 0x8000
};

/* The built-in templates: a tile - its picture over its title; a detail row - its icon, its title over its subtitle,
   its badge and its first two columns; a tree row - its icon, its title and its badge. */
const ui_template* ui_template_tile(void);
const ui_template* ui_template_detail(void);
const ui_template* ui_template_tree(void);

/* The template that draws the record at position: the binding's that the record's template field chooses (the first
   where it has none, or names one past them), or builtin where the binding has none. */
const ui_template* ui_template_choose(const ui_binding* b, uint32_t position, const ui_template* builtin);

/* Whether a template's rows check: at most UI_TEMPLATE_ROWS, their children consistent, kinds a template allows, and
   each field inside the binding's table. */
bool ui_template_valid(const ui_template* t, const ui_binding* b);

/* Where the row of a template that shows a field of use lies when the record is drawn in box (view dips); false where
   no row shows one. */
bool ui_template_find(ui_ctx* c, const ui_template* t, const ui_binding* b, const uint8_t* record, ld_rectf box,
                      uint32_t use, ld_rectf* out);

typedef struct ui_template_columns
{
	const ui_tiles_details* spec;
	const float* widths; /* root's inner width partitioned by columns; 0-width columns are hidden */
} ui_template_columns;

void ui_template_fit_columns(ui_ctx* c, const ui_template* t, const ui_binding* b, const uint8_t* record,
                             const ui_tiles_details* spec, float* widths);
void ui_template_paint_columns(ui_paint* p, const ui_template* t, const ui_binding* b, const uint8_t* record,
                               uint64_t key, ld_rectf box, uint8_t state, const ui_template_columns* columns);
bool ui_template_find_columns(ui_ctx* c, const ui_template* t, const ui_binding* b, const uint8_t* record, ld_rectf box,
                              uint32_t use, const ui_template_columns* columns, ld_rectf* out);

#endif

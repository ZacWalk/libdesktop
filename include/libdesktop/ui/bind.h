// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: variable data, bound rather than copied or drawn. The application binds its records through a static table
// of their fields; a collection or a chart reads them in place, lays out only what shows, draws each from a template.
// Documents bind a text buffer and arrays of ranges and marks; a hex view binds bytes, a character grid its cells, a
// framebuffer its pixels, a form a struct. Nothing is allocated per record: a control's state for a record is a byte in
// the record, and ui holds what is bound until it is bound again or unbound; a binding refused leaves it unbound.
// C17 that also compiles as C++.

#ifndef LIBDESKTOP_UI_BIND_H
#define LIBDESKTOP_UI_BIND_H

#include "libdesktop/ui/def.h"
#include "libdesktop/text/buffer.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- Fields --------------------------------------------------------------------------------------------------- */

/* What a field means to the control that reads it. */
typedef enum ui_field_use
{
	UI_USE_KEY = 1,      /* the record's identity, unique in the binding, never 0: what events carry as item */
	UI_USE_TITLE,        /* its name: a row's text, a tile's caption, a tree's label, a property's name */
	UI_USE_SUBTITLE,     /* a second line */
	UI_USE_BODY,         /* a transcript's message, Markdown; a property's value */
	UI_USE_ICON,         /* a code point of the icon font */
	UI_USE_ASPECT,       /* its picture's width and height (UI_TYPE_WH32): a tile's shape before the picture comes */
	UI_USE_STATE,        /* the control's own byte in the record (UI_TYPE_U8): UI_ITEM_* */
	UI_USE_COLUMN,       /* a table's column, a list's detail, a property's value */
	UI_USE_PARENT,       /* a tree's, a table's tree: its parent's index (UI_TYPE_U32), UINT32_MAX for a root */
	UI_USE_DEPTH,        /* a tree's, a table's tree: its depth from 0, where records are in depth-first order */
	UI_USE_HAS_CHILDREN, /* a tree's, a table's tree: it opens, though its children may not be bound (UI_TYPE_BOOL) */
	UI_USE_TEMPLATE,     /* which of the binding's templates draws it (UI_TYPE_U8 or U32) */
	UI_USE_VALUE,        /* a chart's value - each value field a series - a histogram's count, a pie's share */
	UI_USE_TIME,         /* a chart's x where it is time, a transcript's time (UI_TYPE_TIME) */
	UI_USE_OPEN,         /* a candle's */
	UI_USE_HIGH,
	UI_USE_LOW,
	UI_USE_CLOSE,
	UI_USE_VOLUME,
	UI_USE_GROUP,  /* a property's group, a transcript's speaker, a timeline's lane */
	UI_USE_RATING, /* stars, 0 to 5 */
	UI_USE_BADGE,  /* a small tag: a count, a kind */
	UI_USE_COLOR,  /* a swatch, a timeline's or a pie's colour (UI_TYPE_COLOR) */
	UI_USE_CHECK,  /* a check the user toggles (UI_TYPE_BOOL): the view hears UI_EV_TOGGLE with the key */
	UI_USE_LINK,   /* an inline property's value is a link (UI_TYPE_BOOL): a press emits UI_EV_OPEN with the key */
	UI_USE_TREND   /* a signed number whose sign colours a table's UI_FIELD_TREND cells */
} ui_field_use;

/* How a field is stored in the record, and how it is shown. */
typedef enum ui_field_type
{
	UI_TYPE_U8 = 1,
	UI_TYPE_U16,
	UI_TYPE_U32,
	UI_TYPE_U64,
	UI_TYPE_I32,
	UI_TYPE_I64,
	UI_TYPE_F32,
	UI_TYPE_F64,
	UI_TYPE_BOOL,     /* a uint8_t, 0 or 1 */
	UI_TYPE_REF,      /* a dd_ref into the binding's base block */
	UI_TYPE_STRING,   /* a dd_string, whose bytes are the application's and live as long as the binding */
	UI_TYPE_CHARS,    /* a char array of `size` bytes, its text up to its first zero */
	UI_TYPE_WH32,     /* two uint32_t, width then height, shown as 4000 x 3000 */
	UI_TYPE_TIME,     /* an int64_t, seconds since 1970 UTC, shown in the user's time zone (ui_host.format_time) */
	UI_TYPE_BYTES,    /* a uint64_t, shown as a size: 1.2 MB */
	UI_TYPE_DURATION, /* an int64_t of milliseconds, shown as 1:02:03 */
	UI_TYPE_TEXT_ID,  /* a uint32_t, a string id of the application's table */
	UI_TYPE_COLOR,    /* a uint32_t, a ui_color */
	UI_TYPE_QUERY     /* nothing in the record: the view answers UI_Q_CELL with its text */
} ui_field_type;

/* ui_field.flags */
enum
{
	UI_FIELD_RIGHT = 0x0001,   /* a column's text lies at its right: numbers, sizes */
	UI_FIELD_HIDDEN = 0x0002,  /* a column the user has not asked for */
	UI_FIELD_SORT = 0x0004,    /* its heading sorts: a press is UI_EV_SORT */
	UI_FIELD_EDIT = 0x0008,    /* a title renamed in place (F2, or a slow second click): UI_EV_RENAME */
	UI_FIELD_PERCENT = 0x0010, /* a number from 0 to 1, shown as a percentage */
	UI_FIELD_BAR = 0x0020,     /* a number from 0 to 1, shown as a bar in its cell */
	UI_FIELD_TREND = 0x0040    /* a table cell takes the theme's up/down colour from the record's UI_USE_TREND */
};

/* One field of a record. A table of them is static data that outlives every binding that names it. */
typedef struct ui_field
{
	uint16_t use;    /* ui_field_use */
	uint16_t type;   /* ui_field_type */
	uint32_t at;     /* its offset in the record: offsetof(dfx_item, name) */
	uint32_t label;  /* a column's heading, a series' name: a string id; 0: text */
	dd_string text;  /* a literal */
	uint16_t width;  /* a column's width in dips; 0: what its content asks */
	uint16_t flags;  /* UI_FIELD_* */
	uint16_t size;   /* UI_TYPE_CHARS: the array's bytes */
	uint16_t digits; /* a float's decimals */
	ui_color color;  /* a series' colour; 0: the theme's next */
} ui_field;

/* ---- Records -------------------------------------------------------------------------------------------------- */

/* The bits of a record's state byte (UI_USE_STATE). The control writes them, but for UI_ITEM_CUT, which the application
   sets; the selection survives a sort, since it is in the record. */
enum
{
	UI_ITEM_SELECTED = 0x01,
	UI_ITEM_FOCUSED = 0x02,  /* the keyboard's cursor: one record at most */
	UI_ITEM_EXPANDED = 0x04, /* a tree's record that is open */
	UI_ITEM_CUT = 0x08,      /* drawn dimmed: cut to the clipboard, or hidden from the user */
	UI_ITEM_DROP = 0x10,     /* what a drag is over */
	UI_ITEM_LOADED = 0x20,   /* a tree's record whose children have been bound */
	UI_ITEM_TRANSIENT =
		0x80 /* the control's own, for the moment: a Ctrl-band drag marks with it, and always clears it */
};

typedef struct ui_section_action
{
	uint64_t key;   /* unique among the collection's records, sections and actions; 0: unused slot */
	dd_string name; /* accessible name; the heading text where icon is 0 */
	uint32_t icon;  /* 0: the title is the action instead of a trailing icon button */
	uint32_t flags; /* UI_SECTION_ACTION_* */
} ui_section_action;

enum
{
	UI_SECTION_ACTIONS = 4,
	UI_SECTION_ACTION_DISABLED = 0x01,
	UI_SECTION_ACTION_CHECKABLE = 0x02,
	UI_SECTION_ACTION_CHECKED = 0x04
};

enum
{
	UI_TILES_DETAIL_SORT = 0x01,
	UI_TILES_DETAIL_FIRST_DESCENDING = 0x02,
	UI_TILES_DETAIL_RESIZE = 0x04,
	UI_TILES_DETAIL_FILL = 0x08 /* the name column takes the remaining room; never resized directly */
};

typedef struct ui_tiles_detail_column
{
	uint64_t key;       /* unique among the binding's records, sections, actions and other columns */
	uint32_t field;     /* one-based binding field: heading label and alignment */
	uint16_t children;  /* consecutive direct children in the detail template's root UI_ROW, from the left */
	uint16_t min_width; /* DIP minimum, or the width needed to show this column in weighted mode */
	uint16_t width;     /* manual DIP width, or 0 to fit; ignored in weighted mode */
	uint16_t weight;    /* share of the shown columns' total in weighted mode */
	uint16_t flags;     /* UI_TILES_DETAIL_* */
} ui_tiles_detail_column;

enum
{
	UI_TILES_DETAILS_PINNED = 0x01,  /* the band scrolls under its group heading, then stays above its rows */
	UI_TILES_DETAILS_WEIGHTED = 0x02 /* show the prefix that fits, and share the width by weight; no resizing */
};

typedef struct ui_tiles_details
{
	const ui_tiles_detail_column* columns; /* with the descriptor, lives as long as the binding */
	uint32_t count;
	uint32_t sort_field; /* one-based active field; 0 for no sort indicator */
	uint32_t descending;
	uint16_t height; /* band height in dips; 0: theme's row height */
	uint16_t flags;  /* UI_TILES_DETAILS_* */
} ui_tiles_details;

/* A run of the order shown under a heading. */
typedef struct ui_section
{
	uint32_t first; /* positions in the order: the section holds order[first] to order[first + count - 1] */
	uint32_t count;
	dd_string title; /* the application's bytes, which live as long as the binding */
	uint32_t icon;
	uint32_t flags;           /* UI_SECTION_* */
	uint64_t key;             /* section key for expand/collapse events and minimap tooltip queries */
	uint32_t detail_template; /* justified tiles only: one-based template for full-width rows; 0 keeps tiles */
	ui_section_action actions[UI_SECTION_ACTIONS]; /* UI_TILES heading presses carry the action key */
	const ui_tiles_details* details; /* opt-in column band for a keyed justified Tiles section with a detail_template */
} ui_section;

enum
{
	UI_SECTION_COLLAPSED = 0x01,     /* its records do not show: the application's, answering UI_EV_COLLAPSE */
	UI_SECTION_NO_HEADING = 0x02,    /* link lists: this group has no heading or rule */
	UI_SECTION_STATIC_HEADING = 0x04 /* Tiles: heading behaves as if key is 0; minimap still uses the key */
};

/* A template: a small definition whose rows name fields instead of block offsets, drawing one record. Its rows are a
   subtree, as a view's are: layout kinds, and UI_LABEL, UI_ICON, UI_PICTURE, UI_CHECK, UI_PROGRESS, UI_SEPARATOR and
   UI_SPACER, each showing the field its `field` names, with no state. */
typedef struct ui_template
{
	const ui_def* def;
	uint32_t count;
	int16_t width; /* a tile's or a row's size, in dips; 0: the kind's */
	int16_t height;
} ui_template;

/* A word of the application's that changes whenever what a binding points at is freed or moved - an array's
   generation - and the value it held when bound. The word lives as long as the binding. */
typedef struct ui_binding_tag
{
	const uint32_t* at; /* null: unused */
	uint32_t value;
} ui_binding_tag;

enum
{
	UI_BINDING_TAGS = 3 /* one each for the records, the order and the sections */
};

/* Records bound to a collection or a chart. ui reads them in place and writes only each record's state byte; it holds
   the records, the order, the sections, the templates and the base until they are bound again or unbound. */
typedef struct ui_binding
{
	const ui_field* fields;
	uint32_t field_count;
	void* records; /* count records, stride bytes apart */
	uint32_t count;
	uint32_t stride;
	const dd_block* base;       /* what UI_TYPE_REF fields are refs into: a packed block; null: none */
	const uint32_t* order;      /* the application's sort and filter: record indices; null: every record in turn */
	uint32_t order_count;       /* positions: what shows, in the order it shows */
	const ui_section* sections; /* sections over the order, in turn, covering it; null: none */
	uint32_t section_count;
	uint32_t ring_first;          /* a ring buffer's oldest record: record i is records[(ring_first + i) % count] */
	const ui_template* templates; /* null: the kind's built-in templates */
	uint32_t template_count;
	uint32_t generation; /* the base block's tag: ui stops the program if the block's tag ever differs - it
	                        was freed or replaced without a binding again */
	ui_binding_tag tags[UI_BINDING_TAGS]; /* ui stops the program where it reads a binding whose tagged word has
	                                         changed: what it points at was freed or moved without a binding again */
} ui_binding;

/* Binds records to control id, replacing what it had, and draws what shows; its selection, focus and anchor stay with
   the keys that are still bound. DD_NOT_FOUND for no such control; DD_INVALID_ARGUMENT for a kind that binds no
   records, a tag whose word no longer holds its value, a field past the stride, an order index past count, sections
   that do not cover the order, a template whose rows do not check, or no UI_USE_KEY field. The records, order,
   sections, templates and base are held until bound again or unbound; what the control held before is never read
   again. A refused binding still replaces what the control had: it is left unbound, as every ui_bind_* leaves it,
   since what it held may be freed already. An order is walked whole when it is new to the window: bound again - the
   same array, as long, over as many records, under the same order tag - it is not walked again, so an order rewritten
   in place changes its tag. Only the control bound is laid out again, and its view only where its size changes. */
dd_status ui_bind(ui_view* view, uint32_t id, ui_binding binding);

/* Unbinds whatever control id has bound - records, text, a document, bytes, cells, pixels or a struct - so that ui
   holds nothing of the application's for it, and it shows nothing. */
void ui_unbind(ui_view* view, uint32_t id);

/* One record changed - its picture arrived, a field was written - and is drawn again where it shows. key 0: every
   record, and a collection counts its selection and finds its keys again: a record whose key changed in place needs key
   0, or ui_bind again. */
void ui_changed(ui_view* view, uint32_t id, uint64_t key);

/* The application wrote which records are selected - UI_ITEM_SELECTED in their state bytes - and nothing else: the
   collection counts its selection again and draws it, without measuring a record again. */
void ui_changed_selection(ui_view* view, uint32_t id);

/* ---- Text ----------------------------------------------------------------------------------------------------- */

/* A long text the application owns - a mail's body, a log - bound to a UI_LABEL or a UI_MARKDOWN in place of its
   buffer, and held until bound again or unbound. generation names the text: bind again with another when it changes. */
dd_status ui_bind_text(ui_view* view, uint32_t id, dd_string text, uint32_t generation);

/* ---- Documents ------------------------------------------------------------------------------------------------ */

/* What a range of a document is: drawn behind its text, under it, or as its colour. */
typedef enum ui_range_kind
{
	UI_RANGE_MATCH = 1, /* a find's match: the current one is the buffer's selection */
	UI_RANGE_ERROR,     /* a squiggle */
	UI_RANGE_WARNING,
	UI_RANGE_INFO,
	UI_RANGE_REVIEW,  /* what a review found, tinted */
	UI_RANGE_CHANGED, /* changed since a checkpoint */
	UI_RANGE_LINK,    /* a link: underlined under the pointer, a press is UI_EV_LINK with its value as item */
	UI_RANGE_ADDED,   /* a patch's added line: full-row added tint and gutter bar */
	UI_RANGE_REMOVED, /* a patch's removed line: full-row removed tint and gutter bar */
	UI_RANGE_HUNK     /* a patch's hunk header: full-row accent tint, gutter bar, and accent text */
} ui_range_kind;

typedef struct ui_text_range
{
	txt_location from;
	txt_location to;
	uint32_t kind;  /* ui_range_kind */
	uint32_t value; /* the application's: what UI_Q_TOOLTIP is asked of, as item */
} ui_text_range;

/* A mark in a document's gutter, by its line. */
typedef struct ui_gutter_mark
{
	uint32_t line;
	uint32_t icon;  /* a code point of the icon font; 0: a dot */
	ui_color color; /* 0: the theme's text */
	uint32_t value; /* the application's: a press on it is UI_EV_PRESS with it as item */
} ui_gutter_mark;

/* A row of text above a line that is no part of the document: a message about the line. */
typedef struct ui_annotation
{
	uint32_t line;
	ui_color color; /* its accent; 0: the theme's info */
	dd_string text; /* the application's bytes, held with the binding */
	uint32_t value; /* a press on it is UI_EV_PRESS with it as item */
	uint32_t reserved;
} ui_annotation;

/* ui_document.flags */
enum
{
	UI_DOC_WRAP = 0x0001,       /* long lines wrap; otherwise they scroll sideways */
	UI_DOC_NUMBERS = 0x0002,    /* line numbers in the gutter */
	UI_DOC_MINIMAP = 0x0004,    /* a rail at the right mapping the document, its view, its marks and ranges */
	UI_DOC_SPELL = 0x0008,      /* words the host does not know are underlined (ui_host.spelled) */
	UI_DOC_NAVIGATE = 0x0010,   /* read-only, with UI_RANGE_LINK ranges followed by a click or Enter */
	UI_DOC_CURRENT = 0x0020,    /* the caret's line is banded */
	UI_DOC_QUERY_LINKS = 0x0040 /* in Navigate, ask UI_Q_CODE_LINK for links not in the bound ranges */
};

/* A text buffer bound to a UI_CODE: the application's, one per open document, read and edited in place. The arrays
   are sorted - ranges by from, marks and annotations by line - and held with the binding. */
typedef struct ui_document
{
	txt_buffer* buffer;
	uint32_t language; /* txt_language: how it is highlighted */
	uint32_t flags;    /* UI_DOC_* */
	const ui_text_range* ranges;
	uint32_t range_count;
	uint32_t mark_count;
	const ui_gutter_mark* marks;
	const ui_annotation* annotations;
	uint32_t annotation_count;
	uint32_t generation; /* rises with a change the buffer's events do not report: its text set whole */
} ui_document;

dd_status ui_bind_document(ui_view* view, uint32_t id, ui_document document);

/* A run of lines of a diff. */
typedef struct ui_hunk
{
	uint32_t left_first; /* lines of the left buffer */
	uint32_t left_count;
	uint32_t right_first;
	uint32_t right_count;
	uint32_t kind; /* UI_HUNK_* */
	uint32_t reserved;
} ui_hunk;

enum
{
	UI_HUNK_SAME = 0,
	UI_HUNK_ADDED,
	UI_HUNK_REMOVED,
	UI_HUNK_CHANGED
};

/* Two buffers and the hunks between them, which cover both in order, bound to a UI_DIFF. */
typedef struct ui_diff
{
	const txt_buffer* left;
	const txt_buffer* right;
	const ui_hunk* hunks;
	uint32_t hunk_count;
	uint32_t language;
	uint32_t generation;
	uint32_t reserved;
} ui_diff;

dd_status ui_bind_diff(ui_view* view, uint32_t id, ui_diff diff);

/* Bytes bound to a UI_HEX: written in place by the user's typing where they are writable, which the view hears as
   UI_EV_CHANGE with the offset as item. */
typedef struct ui_bytes
{
	dd_slice_u8 bytes;
	uint64_t base;  /* the address the first byte is shown at */
	uint32_t row;   /* bytes a row; 0: 16 */
	uint32_t flags; /* UI_BYTES_* */
	uint32_t generation;
	uint32_t reserved;
} ui_bytes;

enum
{
	UI_BYTES_WRITABLE = 0x01
};

dd_status ui_bind_bytes(ui_view* view, uint32_t id, ui_bytes bytes);

/* A character-cell grid bound to a UI_CELLS: a PC's text screen, two bytes a cell - a character of code page 437 and
   an attribute, its foreground in the low four bits and its background in the next three, blinking in the top. */
typedef struct ui_cells
{
	dd_view_u8 cells; /* columns * rows cells, a row after another */
	uint32_t columns;
	uint32_t rows;
	dd_view_u32 palette; /* sixteen ui_colors; empty: the VGA palette */
	int32_t cursor_x;    /* -1: no cursor */
	int32_t cursor_y;
	uint32_t generation;
	uint32_t reserved;
} ui_cells;

dd_status ui_bind_cells(ui_view* view, uint32_t id, ui_cells cells);

/* Pixels bound to a UI_FRAMEBUFFER - or to a UI_VIEWER, which shows them as its picture - the application's, uploaded
   through the host when its generation changes. */
typedef struct ui_pixels
{
	dd_image_view image;
	float aspect; /* the shape a pixel is shown at, width over height; 0: square */
	uint32_t generation;
} ui_pixels;

dd_status ui_bind_pixels(ui_view* view, uint32_t id, ui_pixels pixels);

/* ---- Forms ---------------------------------------------------------------------------------------------------- */

/* One of the values a choice field holds. */
typedef struct ui_form_choice
{
	int64_t value;
	uint32_t label; /* a string id; 0: text */
	uint32_t reserved;
	dd_string text;
} ui_form_choice;

/* ui_form_field.flags */
enum
{
	UI_FORM_DISABLED = 0x0001,
	UI_FORM_READ_ONLY = 0x0002,
	UI_FORM_PASSWORD = 0x0004,
	UI_FORM_SLIDER = 0x0008,   /* a number shown as a slider */
	UI_FORM_FOLDER = 0x0010,   /* a text that is a path: its folders complete as it is typed (UI_Q_COMPLETIONS) */
	UI_FORM_MULTILINE = 0x0020 /* a text of lines */
};

/* One field of a struct a form shows: a check for UI_TYPE_BOOL, a number for the integers and floats, an edit for
   UI_TYPE_CHARS, a dropdown where it has choices, a colour for UI_TYPE_COLOR. A table of them is static data. */
typedef struct ui_form_field
{
	uint32_t label; /* a string id; 0: text */
	uint32_t group; /* a string id of the heading it begins; 0: none */
	dd_string text; /* "&Name": & marks the key Alt reaches it by */
	dd_string name; /* what the agent calls it: lower case with _ */
	dd_string cue;  /* what an empty text says it is for */
	uint16_t type;  /* ui_field_type: BOOL, U8 to F64, CHARS, COLOR */
	uint16_t flags; /* UI_FORM_* */
	uint32_t at;    /* its offset in the struct */
	uint32_t size;  /* its bytes, which is all a write touches: CHARS' capacity, a zero after the text included */
	uint32_t choice_count;
	double min; /* a number's range, where min is less than max; the type's own otherwise */
	double max;
	double step;
	const ui_form_choice* choices;
} ui_form_field;

/* A struct bound to a UI_FORM. The form writes a field into data once its value passes its checks - a number in its
   range, a text that fits its size with its zero and is UTF-8, a choice it offers - and the view hears UI_EV_CHANGE
   with the field's index as item. data and the table are held until bound again or unbound. */
typedef struct ui_form
{
	const ui_form_field* fields;
	uint32_t field_count;
	uint32_t generation; /* rises when the application writes the struct itself: the form reads it again */
	dd_slice_u8 data;
} ui_form;

dd_status ui_bind_form(ui_view* view, uint32_t id, ui_form form);

#ifdef __cplusplus
}
#endif

#endif

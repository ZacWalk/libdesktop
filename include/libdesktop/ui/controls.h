// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: each kind's state - the fixed-size struct a definition's `state` offset names in the block - and the
// variants its `style` chooses. Every state begins with ui_control: where layout put it, what it last drew, its flags
// and its transition; then the kind's own fields. The application zeroes a state and may write the fields marked as its
// own (a check's value, a label's text in its buffer) before calling ui_update; ui writes the rest. Each kind's state,
// by its ui_kind:
//
//   UI_ROW, UI_COLUMN, UI_GRID, UI_DOCK  ui_box_state         UI_TABS          ui_tabs_state (and ui_tab_item)
//   UI_SPLIT                             ui_split_state       UI_BREADCRUMB    ui_breadcrumb_state (and ui_crumb_item)
//   UI_SWITCH                            ui_switch_state      UI_COMMANDS      ui_commands_state
//   UI_SCROLL                            ui_scroll_state      UI_MENU_BAR      ui_menu_bar_state
//   UI_REPEAT                            ui_repeat_state      UI_MENU          ui_menu_state
//   UI_LABEL                             ui_label_state       UI_LIST          ui_list_state
//   UI_MARKDOWN                          ui_markdown_state    UI_TABLE         ui_table_state
//   UI_ICON                              ui_icon_state        UI_TILES         ui_tiles_state
//   UI_PICTURE                           ui_picture_state     UI_TREE          ui_tree_state
//   UI_SEPARATOR                         ui_separator_state   UI_PROPERTIES    ui_properties_state
//   UI_SPACER                            ui_spacer_state      UI_TRANSCRIPT    ui_transcript_state
//   UI_BUTTON                            ui_button_state      UI_CODE          ui_code_state
//   UI_CHECK                             ui_check_state       UI_DIFF          ui_diff_state
//   UI_RADIO                             ui_radio_state       UI_HEX           ui_hex_state
//   UI_ONOFF                             ui_onoff_state       UI_CELLS         ui_cells_state
//   UI_SLIDER                            ui_slider_state      UI_VIEWER        ui_viewer_state
//   UI_PROGRESS                          ui_progress_state    UI_VIDEO         ui_video_state
//   UI_EDIT                              ui_edit_state        UI_FRAMEBUFFER   ui_framebuffer_state
//   UI_TEXT_AREA                         ui_text_area_state   UI_CHART         ui_chart_state
//   UI_NUMBER                            ui_number_state      UI_FORM          ui_form_state
//   UI_DROPDOWN                          ui_dropdown_state    UI_CANVAS        ui_canvas_state
//   UI_COLOR                             ui_color_state
//
// Every byte of state a kind keeps is a field named here: none is kept in a reserved or padding byte, which stays 0.
// C17 that also compiles as C++.

#ifndef LIBDESKTOP_UI_CONTROLS_H
#define LIBDESKTOP_UI_CONTROLS_H

#include "libdesktop/ui/bind.h"
#include "libdesktop/draw/grade.h"
#include "libdesktop/draw/textures.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- What every state begins with --------------------------------------------------------------------------- */

/* A control, as ui keeps it. */
typedef struct ui_control
{
	ld_rectf bounds; /* where layout put it, in dips from its view's top-left corner; empty while it does not show */
	ld_rectf from;   /* where a transition of its bounds began */
	ld_rect drawn;   /* where it was last drawn, in its layer's pixels: the damage when it moves or goes */
	uint64_t hash;   /* the hash of the commands it last drew: commands that hash otherwise are damage */
	double start;    /* when its transition began, on the window's clock */
	uint64_t flags;  /* UI_HIDDEN and the rest: its definition's, as the application and ui have changed them */
	float opacity;   /* where a fade has it, from 0 to 1 */
	uint16_t live;   /* UI_HOT and the rest: ui's */
	uint16_t motion; /* what of it is moving now: UI_MOTION_* */
	uint32_t row;    /* its row in its view's definition */
} ui_control;

/* The axes a scroller scrolls. */
enum
{
	UI_AXIS_X = 1,
	UI_AXIS_Y = 2
};

/* What a control that scrolls keeps of it: a UI_SCROLL, a collection, a document, a menu. */
/* A scroller's offset and its content's extent, in double: a float cannot address a dip precisely past 16M (a large
   hex dump, a collection of a million rows). */
typedef struct ui_scroll_point
{
	double x;
	double y;
} ui_scroll_point;

typedef struct ui_scroll_size
{
	double width;
	double height;
} ui_scroll_size;

typedef struct ui_scroller
{
	ui_scroll_point offset; /* dips scrolled: the content's point at the viewport's top-left corner */
	ui_scroll_size content; /* the content's extent, in dips */
	ld_sizef viewport;      /* what shows of it */
	float grab;             /* where a press took a dragged thumb, along its track */
	uint8_t axes;           /* UI_AXIS_X | UI_AXIS_Y: what it scrolls */
	uint8_t hot;            /* the bar the pointer is over: UI_AXIS_X or UI_AXIS_Y; 0: none */
	uint8_t dragging;       /* the bar being dragged */
	uint8_t reserved;
} ui_scroller;

/* Text being edited in a buffer: an edit's, a number's, a rename's, a path's, a form's field, a find bar's, a text
   area's. The text is the buffer's bytes up to len, with a zero after them; its undo, where it has a buffer for one,
   is a run of steps in it (ui_line_* in ui_internal.h does the editing). */
typedef struct ui_line
{
	uint32_t len;   /* the text's bytes */
	uint32_t caret; /* byte offsets, on code point boundaries: the selection runs from anchor to caret */
	uint32_t anchor;
	uint32_t compose; /* an IME composition: where it starts, and its bytes; 0 bytes: none */
	uint32_t compose_len;
	uint32_t undo_len; /* the bytes of undo its undo buffer holds */
	uint32_t undo_at;  /* where undo and redo stand in them */
	uint32_t revision; /* rises with each change */
	float scroll;      /* dips the text is scrolled by to keep the caret in view; a text area's is its scroller's */
	float preferred_x; /* the caret's x that moving up and down keeps */
	double blink;      /* when the caret last moved: it shows steadily from then */
	uint8_t selecting; /* a press is extending the selection */
	uint8_t modified;  /* changed since it was last committed */
	uint8_t reserved[6];
} ui_line;

/* ui_items.drag */
enum
{
	UI_DRAG_NONE = 0,
	UI_DRAG_PENDING, /* pressed, not yet moved far enough to be a drag */
	UI_DRAG_BAND,    /* selecting by a rectangle */
	UI_DRAG_ITEMS,   /* the selection is being dragged out */
	UI_DRAG_OVER     /* a drag from outside is over it */
};

enum
{
	UI_TYPED_LETTERS = 32 /* the letters type-ahead keeps */
};

/* The collection engine's own blocks: opaque. */
typedef struct ui_items_cache ui_items_cache;
typedef struct ui_code_cache ui_code_cache;

/* What every collection keeps: its binding, its scroll, and its selection's cursor and anchor by key - the selection
   itself is a bit in each record's state byte, so it survives a sort. */
typedef struct ui_items
{
	ui_binding binding; /* what is bound (bind.h) */
	ui_scroller scroll;
	ui_line rename;      /* an in-place rename's text, in the definition's buffer */
	uint64_t focus;      /* the key of the record with the keyboard's cursor; 0: none */
	uint64_t anchor;     /* the key a range of the selection extends from */
	uint64_t hot;        /* the key under the pointer */
	uint64_t renaming;   /* the key being renamed; 0: none */
	uint64_t drop;       /* the key a drag is over */
	double typed_at;     /* when type-ahead last took a letter */
	ld_pointf drag_from; /* where a band or a drag began, in the content's dips */
	ld_pointf drag_to;
	uint32_t focus_at; /* the position of focus in the order: a hint, checked against its key */
	uint32_t first;    /* the first position that shows */
	uint32_t shown;    /* how many show */
	uint32_t selected; /* how many records that show are selected */
	uint32_t typed_len;
	uint8_t drag; /* UI_DRAG_* */
	uint8_t typed[UI_TYPED_LETTERS];
	/* The collection engine's own (src/ui/controls/items.c) */
	uint64_t pressed;         /* the key a press began on; 0: none, or the room between records */
	double rename_at;         /* when the rename a slow second click asked for begins; 0: none waits */
	float anchor_y;           /* where a flow's walks start: the top of position anchor_at's block, in the content's
	                             dips */
	uint32_t anchor_at;       /* that position; 0: the content's top */
	uint32_t anchor_walk;     /* the kind's walk state there */
	uint16_t pressed_mods;    /* the modifiers the press was made with */
	uint8_t pressed_on;       /* what of a record the press fell on, and what it waits for */
	uint8_t stale;            /* the content's extent is to be measured again */
	uint8_t due;              /* what waits for a context to be told through: the range, the IME (UI_ITEMS_DUE_*) */
	uint32_t span;            /* the positions from first to the last that shows, as UI_EV_RANGE last told them */
	uint32_t hidden_selected; /* how many records the order leaves out are selected: a filter hides them */
	ui_items_cache* cache;    /* the engine's blocks - its key index, its selection's keys, a flow's marks -
	                                    from the window's allocator, let go when the view closes; null: none yet */
} ui_items;

/* ---- Layout --------------------------------------------------------------------------------------------------- */

/* UI_ROW, UI_COLUMN, UI_GRID and UI_DOCK, where they have a state: named by an id, a ground, a border, a transition. */
typedef struct ui_box_state
{
	ui_control control;
} ui_box_state;

/* UI_SPLIT's style: its panes side by side, or one above the other. */
enum
{
	UI_SPLIT_ROW = 0,
	UI_SPLIT_COLUMN = 1
};

typedef struct ui_split_state
{
	ui_control control;
	float position; /* first pane's size in dips, or its fraction of room with UI_SPLIT_RATIO; 0: default */
	float grab;     /* where a press took the bar */
	uint8_t dragging;
	uint8_t hot; /* the pointer is over the bar */
	uint8_t reserved[2];
	float start; /* position when drag began, restored on capture loss */
} ui_split_state;

typedef struct ui_switch_state
{
	ui_control control;
	uint32_t shown;    /* the child that shows, from 0: the application's */
	uint32_t previous; /* the one it replaced, while a transition between them runs */
} ui_switch_state;

/* UI_SCROLL's style: the axes it scrolls. */
enum
{
	UI_SCROLL_VERTICAL = 0,
	UI_SCROLL_HORIZONTAL = 1,
	UI_SCROLL_BOTH = 2
};

typedef struct ui_scroll_state
{
	ui_control control;
	ui_scroller scroll;
} ui_scroll_state;

/* UI_REPEAT's style: its elements one above another, or side by side (wrapping with UI_WRAP). */
enum
{
	UI_REPEAT_COLUMN = 0,
	UI_REPEAT_ROW = 1
};

typedef struct ui_repeat_state
{
	ui_control control;
	uint32_t count; /* the elements of its array that show, from the first: the application's */
	uint32_t hot;   /* the element under the pointer + 1 */
	uint32_t focus; /* the element with the keyboard + 1 */
	uint32_t reserved;
} ui_repeat_state;

/* ---- Plain ---------------------------------------------------------------------------------------------------- */

/* UI_LABEL: its style is a ui_text_style, its text from label, text, its buffer, or a text bound to it. */
typedef struct ui_label_state
{
	ui_control control;
	dd_string bound;     /* a text bound with ui_bind_text, which replaces its buffer's; empty: none */
	uint32_t generation; /* the bound text's */
	uint32_t anchor;     /* UI_SELECTABLE: the selection, byte offsets */
	uint32_t caret;
	uint32_t hot_link; /* the link under the pointer + 1 */
	uint8_t selecting;
	uint8_t links;  /* ui's: whether its text has links, as found since it last changed: 0 unknown, 1 none, 2 some */
	ui_color color; /* set at run time, as a status shows how a value stands; 0: its style's */
} ui_label_state;

typedef struct ui_markdown_state
{
	ui_control control;
	dd_string bound; /* a text bound with ui_bind_text; empty: its buffer's */
	uint32_t generation;
	uint32_t anchor; /* the selection, byte offsets of its source */
	uint32_t caret;
	uint32_t hot_link; /* the link under the pointer + 1 */
	float width;       /* the width it was last laid out at, and the height that gave */
	float height;
	uint8_t selecting;
	uint8_t reserved[7];
	ld_pointf press_at;    /* where a press began, in the view's dips */
	uint32_t pressed_link; /* the link a press began on + 1: released there without a drag, it is followed */
	uint32_t padding;
} ui_markdown_state;

typedef struct ui_icon_state
{
	ui_control control;
	uint32_t icon;  /* the application's: a code point that replaces its definition's; 0: the definition's */
	ui_color color; /* the application's; 0: the text's */
} ui_icon_state;

/* How a picture, a video and a framebuffer fit their bounds. */
enum
{
	UI_FIT_CONTAIN = 0, /* as large as fits whole, its shape kept */
	UI_FIT_COVER,       /* as small as covers, its shape kept, cropped */
	UI_FIT_STRETCH,
	UI_FIT_INTEGER /* as large as fits by a whole multiple: an emulator's pixels */
};

typedef struct ui_picture_state
{
	ui_control control;
	draw_texture_ref texture; /* the application's; generation 0: asked for by UI_Q_PICTURE */
	ld_size size;             /* its pixels */
	uint32_t fit;             /* UI_FIT_* */
	float radius;             /* its corners, in dips */
	uint8_t pending;          /* the view answered pending: its ground shows until ui_changed */
	uint8_t asked;
	uint8_t reserved[6];
} ui_picture_state;

typedef struct ui_separator_state
{
	ui_control control;
} ui_separator_state;

typedef struct ui_spacer_state
{
	ui_control control;
} ui_spacer_state;

/* UI_BUTTON's style. */
enum
{
	UI_BUTTON_PUSH = 0,
	UI_BUTTON_ICON,   /* its icon alone, flat until the pointer is over it */
	UI_BUTTON_TOGGLE, /* down while checked: a press is UI_EV_TOGGLE */
	UI_BUTTON_SPLIT,  /* a press runs it; its arrow opens the menu `group` names */
	UI_BUTTON_MENU,   /* a press opens the menu `group` names */
	UI_BUTTON_FLAT,   /* a toolbar's: no ground until the pointer is over it */
	UI_BUTTON_LINK    /* text in the link colour */
};

typedef struct ui_button_state
{
	ui_control control;
	uint8_t checked; /* UI_BUTTON_TOGGLE: down - the application's, and ui's when pressed */
	uint8_t arrow;   /* UI_BUTTON_SPLIT: the pointer is over its arrow */
	uint8_t reserved[6];
	uint32_t icon; /* the application's icon override; zero uses the definition or command */
} ui_button_state;

/* A check's value. */
enum
{
	UI_CHECK_OFF = 0,
	UI_CHECK_ON = 1,
	UI_CHECK_MIXED = 2
};

typedef struct ui_check_state
{
	ui_control control;
	uint8_t value; /* UI_CHECK_*: the application's, and ui's when toggled */
	uint8_t reserved[7];
} ui_check_state;

/* UI_RADIO's style: its choices one above another, or side by side. */
enum
{
	UI_RADIO_COLUMN = 0,
	UI_RADIO_ROW = 1
};

typedef struct ui_radio_state
{
	ui_control control;
	uint32_t value; /* the id of the choice chosen; 0: none - the application's, and ui's when chosen */
	uint32_t hot;   /* the choice under the pointer */
	uint32_t focus; /* the choice the keyboard's ring is on */
	uint32_t reserved;
} ui_radio_state;

typedef struct ui_onoff_state
{
	ui_control control;
	uint8_t value; /* 0 or 1: the application's, and ui's when toggled */
	uint8_t reserved[3];
	float knob;      /* where the knob is drawn, from 0 to 1, as it moves */
	double moved_at; /* when value last changed, on the window's clock: the knob travels from then; 0: it is there */
} ui_onoff_state;

/* UI_SLIDER's style. */
enum
{
	UI_SLIDER_HORIZONTAL = 0,
	UI_SLIDER_VERTICAL = 1,
	UI_SLIDER_TIMELINE = 2
};

typedef struct ui_slider_state
{
	ui_control control;
	double value;      /* from min to max, on a step: the application's, and ui's when dragged */
	double grab_value; /* value where a drag began */
	float grab;        /* where it began */
	uint8_t dragging;
	uint8_t reserved[3];
	double wheel_step;       /* timeline wheel increment; 0 uses the slider step */
	float track_fraction[2]; /* fractions of the common duration, or both zero for one full track */
	float pointer_at;        /* timeline hover in view coordinates */
} ui_slider_state;

/* UI_PROGRESS's style. */
enum
{
	UI_PROGRESS_BAR = 0,
	UI_PROGRESS_RING = 1
};

typedef struct ui_progress_state
{
	ui_control control;
	double value;          /* from min to max: the application's */
	float phase;           /* an indeterminate bar's animation */
	uint8_t indeterminate; /* the application's: work of unknown length */
	uint8_t paused;        /* the application's: drawn in the warning colour */
	uint8_t failed;        /* the application's: drawn in the error colour */
	uint8_t reserved;
} ui_progress_state;

/* ---- Entry ---------------------------------------------------------------------------------------------------- */

/* UI_EDIT's style. */
enum
{
	UI_EDIT_PLAIN = 0,
	UI_EDIT_SEARCH, /* a magnifier and a button that clears it */
	UI_EDIT_PATH    /* completions asked for as it is typed */
};

/* UI_EDIT: its text in its buffer, its undo in its extra buffer (none: no undo). */
typedef struct ui_edit_state
{
	ui_control control;
	ui_line line;
	uint32_t completion; /* the completion row the keyboard is on + 1 */
	uint32_t text_hash;  /* ui's: the hash of its text as it last held it, which an update compares */
	double asked_at;     /* when completions were last asked for */
} ui_edit_state;

/* UI_TEXT_AREA: lines of text in its buffer, separated by LF; its undo in its extra buffer. */
typedef struct ui_text_area_state
{
	ui_control control;
	ui_line line;
	ui_scroller scroll;
	uint32_t lines;     /* as last laid out */
	float laid_content; /* the text's height at laid_width, as last measured */
	uint64_t text_hash; /* the hash of its text as it last held it: an update that finds another reads the
	                       buffer again, caret and history reset */
	uint64_t laid_key;  /* what the text was last measured for - its text, its bounds, its face; 0: not yet */
	float laid_width;   /* the width the text was last wrapped at, in dips */
} ui_text_area_state;

/* UI_NUMBER's style. */
enum
{
	UI_NUMBER_SPIN = 0, /* with buttons that step it */
	UI_NUMBER_PLAIN = 1
};

enum
{
	UI_NUMBER_TEXT = 40
};

typedef struct ui_number_state
{
	ui_control control;
	double value; /* held to min, max and step: the application's, and ui's when committed */
	ui_line line; /* text, as it is typed */
	char text[UI_NUMBER_TEXT];
	uint8_t editing;  /* the text is being typed, and may not be value yet */
	uint8_t spin;     /* the spin button under the pointer: 1 up, 2 down */
	uint8_t spinning; /* a spin button is held, and repeats */
	uint8_t reserved[5];
	double repeat_at; /* when a held spin button steps again, on the window's clock */
} ui_number_state;

/* UI_DROPDOWN: its choices are its children, or the records bound to it, by their title. */
typedef struct ui_dropdown_state
{
	ui_control control;
	ui_binding binding; /* records as its choices; unbound: its children */
	uint64_t key;       /* the bound choice's key */
	double typed_at;
	uint32_t value; /* the static choice's id, or the bound choice's position: the application's and ui's */
	uint32_t hot;
	uint8_t typed[16]; /* type-ahead's letters */
	uint8_t typed_len;
	uint8_t bound; /* ui's: records are bound as its choices */
} ui_dropdown_state;

typedef struct ui_color_state
{
	ui_control control;
	ui_color value;   /* the application's, and ui's when picked */
	float hue;        /* the picker's place, 0 to 360 - kept apart from value, so that grey keeps its hue */
	float saturation; /* 0 to 1 */
	float brightness;
	float alpha;
	uint8_t dragging; /* the part of the picker being dragged: 1 the field, 2 the hue, 3 the alpha */
	ui_color before;  /* value when the picker opened: what Escape goes back to */
	ld_sizef popup;   /* ui's: the picker's size as it last opened, in dips; 0: not yet */
} ui_color_state;

/* ---- Navigation and commands ---------------------------------------------------------------------------------- */

/* UI_TABS's style. */
enum
{
	UI_TABS_STRIP = 0, /* a page's tabs */
	UI_TABS_DOCUMENT,  /* documents' tabs: closed by their button, dragged to reorder */
	UI_TABS_SEGMENTED  /* buttons joined in a pill */
};

enum
{
	UI_TAB_TEXT = 64,
	UI_TAB_MODIFIED = 0x01, /* ui_tab_item.flags: a dot in place of its close button */
	UI_TAB_CLOSABLE = 0x02,
	UI_TAB_PINNED = 0x04,
	UI_TAB_BUSY = 0x08
};

/* A tab of UI_TABS whose definition names an extra array of these: the application's. */
typedef struct ui_tab_item
{
	uint64_t key;
	uint32_t icon;
	uint32_t flags;         /* UI_TAB_* */
	char text[UI_TAB_TEXT]; /* its title, up to its first zero */
} ui_tab_item;

typedef struct ui_tabs_state
{
	ui_control control;
	uint32_t selected; /* the static tab's id, or the item's index: the application's and ui's */
	uint32_t count;    /* the items in use, from the first: the application's */
	uint32_t hot;      /* the tab under the pointer + 1 */
	uint32_t close;    /* the tab whose close button is under the pointer + 1 */
	uint32_t dragging; /* the tab being dragged + 1 */
	float scroll;      /* dips the strip is scrolled by where its tabs do not fit */
	float drag_x;
	uint32_t hidden;  /* static tabs not shown: bit n hides the strip's nth row, of its first 32: the application's */
	uint32_t pressed; /* the tab a press holds + 1: dragged once it moves far enough */
	float grab;       /* where the press took that tab, from its left edge */
} ui_tabs_state;

enum
{
	UI_CRUMB_TEXT = 64,
	UI_CRUMB_CHILDREN = 0x01, /* ui_crumb_item.flags: its chevron lists its children, asked by UI_Q_MENU */
	UI_CRUMB_DIVIDER = 0x02   /* ui_crumb_item.flags: draws a passive chevron divider after the segment */
};

/* A segment of UI_BREADCRUMB: its definition's extra array holds these, the application's. */
typedef struct ui_crumb_item
{
	uint64_t key;
	uint32_t icon;
	uint32_t flags; /* UI_CRUMB_* */
	char text[UI_CRUMB_TEXT];
} ui_crumb_item;

/* UI_BREADCRUMB: its segments, and a path typed in its buffer, completed by UI_Q_COMPLETIONS. */
typedef struct ui_breadcrumb_state
{
	ui_control control;
	ui_line line;         /* the path being typed */
	uint32_t count;       /* the segments in use: the application's */
	uint32_t hot;         /* the segment under the pointer + 1 */
	uint32_t arrow;       /* the segment whose chevron is under the pointer + 1 */
	uint32_t open;        /* the segment whose children's menu is open + 1 */
	uint8_t editing;      /* the path is being typed */
	uint8_t text_known;   /* ui's: text_hash holds */
	uint32_t text_hash;   /* ui's: the hash of the typed path as ui last read it */
	uint32_t overflow_at; /* ui's: the first segment that shows while the overflow menu is open */
} ui_breadcrumb_state;

/* UI_COMMANDS's style. */
enum
{
	UI_COMMANDS_ICONS = 0, /* icons, and text where a command says (UI_COMMAND_TEXT) */
	UI_COMMANDS_TEXT       /* icons and text */
};

typedef struct ui_commands_state
{
	ui_control control;
	uint32_t shown; /* how many of its group's commands fit; the rest go under More */
	uint32_t hot;   /* the command under the pointer; 0 */
	uint32_t pressed;
	uint32_t focus; /* the command the keyboard's ring is on */
} ui_commands_state;

typedef struct ui_menu_bar_state
{
	ui_control control;
	uint32_t open;     /* the title whose menu is open + 1 */
	uint32_t hot;      /* the title under the pointer or the keyboard + 1 */
	uint8_t keyboard;  /* Alt or F10 put it in menu mode */
	uint8_t mnemonics; /* its letters are underlined */
	uint8_t reserved[6];
	uint8_t alt; /* Alt is held with no other key pressed since: its release puts the bar in menu mode */
	uint8_t reserved2[7];
} ui_menu_bar_state;

/* Where a menu's rows come from. */
enum
{
	UI_MENU_FROM_TABLE = 0, /* the menu of the application's tables */
	UI_MENU_FROM_ROWS = 1   /* rows its opener gave: a dropdown's choices, completions */
};

/* UI_MENU: the rows of a popup ui shows. */
typedef struct ui_menu_state
{
	ui_control control;
	ui_scroller scroll;
	uint64_t item;   /* the record it is for: what its commands carry */
	double hover_at; /* when the pointer came to hot: its submenu opens after the theme's delay */
	uint32_t menu;   /* the menu shown; 0 where its rows were given */
	uint32_t source; /* UI_MENU_FROM_* */
	uint32_t rows;   /* the rows it shows */
	uint32_t hot;    /* the row under the pointer or the keyboard + 1 */
	uint32_t open;   /* the row whose submenu is open + 1 */
	uint32_t owner;  /* the popup it opened from; 0: a control's */
} ui_menu_state;

/* ---- Collections ---------------------------------------------------------------------------------------------- */

typedef struct ui_list_state
{
	ui_control control;
	ui_items items;
	float row; /* a row's height as laid out, in dips */
	uint32_t reserved;
	ld_rectf split_rail;  /* the leading pane's divider when this list shares its scrollbar */
	float content_height; /* natural extent for UI_SCROLL_CONTENT */
	float measured_row;
	float measured_heading;
} ui_list_state;

enum
{
	UI_TABLE_COLUMNS = 32 /* the columns a table keeps the user's width or choice for */
};

/* ui_table_column.flags */
enum
{
	UI_TABLE_COLUMN_HIDDEN = 0x01 /* the user hid it */
};

/* What the user made of one column, kept by its field - the field's offset in the record, ui_field.at - so that it stays
   with that field when the application binds its columns in another order, or one more, or another version of them. */
typedef struct ui_table_column
{
	uint32_t field; /* the column's ui_field.at + 1; 0: a free entry */
	float width;    /* dips; 0: its field's */
	uint32_t flags; /* UI_TABLE_COLUMN_* */
} ui_table_column;

typedef struct ui_table_state
{
	ui_control control;
	ui_items items;
	ui_table_column columns[UI_TABLE_COLUMNS]; /* the user's columns, by field and in no order: ui_table_column_of */
	uint32_t sorted_by;                        /* the field it is sorted by, its ui_field.at + 1: what its headings
	                                              show; 0: none */
	uint8_t descending;
	uint8_t resizing; /* the entry of columns whose edge is being dragged + 1 */
	uint8_t reserved[2];
	float grab;
} ui_table_state;

/* The entry of s's columns that keeps the column of the field at field_at (ui_field.at), claimed where it has none from
   a free entry or one that keeps nothing; null where every entry keeps another column's width or choice. */
ui_table_column* ui_table_column_of(ui_table_state* s, uint32_t field_at);

/* UI_TILES's style. */
enum
{
	UI_TILES_GRID = 0,  /* uniform cells in columns */
	UI_TILES_JUSTIFIED, /* justified photo rows: each tile keeps its UI_USE_ASPECT shape, one height per row */
	UI_TILES_STRIP,     /* one unsectioned row, sized by its height and centered on items.focus; no minimap */
	UI_TILES_MINIMAP_TOOLTIP = 0x0100 /* OR with either style: the minimap asks UI_Q_TOOLTIP by section key */
};

enum
{
	UI_TILES_MINIMAP_NONE = 0,
	UI_TILES_MINIMAP_FIXED,
	UI_TILES_MINIMAP_ADAPTIVE /* reserve a label-sized overview only when the content scrolls */
};

typedef struct ui_tiles_state
{
	ui_control control;
	ui_items items;
	ld_sizef tile;    /* a tile's size as laid out, in dips */
	float zoom;       /* percent of the theme's tile: the application's and the user's; 0: 100 */
	uint32_t columns; /* as laid out */
	uint8_t minimap;  /* the application's: UI_TILES_MINIMAP_* */
	uint8_t minimap_drag;
	uint8_t checkbox_click;         /* the first click was a checkbox, even if it hid the checkboxes */
	uint32_t map_font;              /* ui's: the font the adaptive minimap's label was measured in; 0: not yet */
	float map_label;                /* ui's: that label's width, in dips */
	void* rows_mem;                 /* packed justified rows cache (rows[], row_cells[], row_sections[]) */
	size_t rows_mem_size;           /* allocated bytes of rows_mem */
	const dd_allocator* rows_alloc; /* allocator used for rows_mem */
	uint32_t row_count;
	uint32_t row_section_count;
	uint32_t row_record_count;
	uint32_t rows_generation;
	float rows_width;
	float rows_zoom;
	float rows_extent;
	uint8_t rows_valid;
	uint8_t rows_barred; /* the cached rows were laid out with the scroll bar's room taken */
	uint8_t rows_pad[2];
	float rows_full_width;  /* the width before the scroll bar's room was taken, when they were laid out */
	float rows_area_height; /* the room's height then, which decided the bar */
	uint64_t action_hot;
	uint64_t action_pressed;
	uint64_t action_focus;
	float rows_heading;          /* the heading height used by the cached rows */
	uint64_t selection_pin;      /* preserve this selected key when replacing the selection; 0: none */
	bool gallery_selection;      /* select on release, with checkboxes and a cancellable live band */
	bool stop_at_ends;           /* gallery arrows stop at the ends instead of wrapping */
	uint32_t selection_pin_icon; /* optional badge; its press carries selection_pin as the item */
	uint64_t details_pressed;
	uint64_t details_section;
	size_t details_fit_count;
	uint32_t details_fit_font;
	float details_fit_scale;
	uint32_t details_fit_icon;
	uint32_t details_field;
	ld_rectf details_start_area;
	float details_start_scale;
	float details_start_x;
	float details_start_width;
	float details_min_width;
	float details_max_width;
	float details_preview;
	bool details_resizing;
	bool details_reverse;
	bool details_fit_valid;
} ui_tiles_state;

typedef struct ui_tree_state
{
	ui_control control;
	ui_items items;
	uint32_t depth; /* the deepest record that shows, as laid out */
	uint32_t reserved;
	ld_rectf split_rail; /* the leading slot's shared rail, in view dips; width 0: none */
} ui_tree_state;

/* UI_PROPERTIES's style. */
enum
{
	UI_PROPERTIES_TABLE = 0,
	UI_PROPERTIES_COMPACT, /* icon-led facts, measured to their content */
	UI_PROPERTIES_INLINE   /* bullets share lines; one is a run of equal nonzero U32 UI_USE_GROUP, or a record alone,
	                          and wraps under its own text */
};

typedef struct ui_properties_state
{
	ui_control control;
	ui_items items;
	float name_width;   /* the names' column, in dips; 0: as the widest asks */
	uint32_t collapsed; /* the groups the user closed, a bit each by their order */
	float grab;         /* where a press took the names' edge */
	uint8_t resizing;   /* the names' edge is being dragged */
	uint8_t padding[3];
} ui_properties_state;

typedef struct ui_transcript_state
{
	ui_control control;
	ui_items items;
	float height;   /* its content's height as laid out, in dips */
	uint8_t follow; /* the newest turn stays in view as turns are added: until the user scrolls up */
	uint8_t reserved[3];
	uint32_t hot_link; /* the link under the pointer in the turn under it + 1 */
	float tail;        /* the last turn's height as laid out: a reply streaming in is measured again alone */
	uint8_t tail_only; /* only the last turn changed since it was laid out */
	uint8_t padding[3];
} ui_transcript_state;

/* ---- Documents ------------------------------------------------------------------------------------------------ */

typedef struct ui_code_state
{
	ui_control control;
	ui_document document; /* what is bound (bind.h) */
	ui_scroller scroll;
	ui_line find;      /* the find bar's text, in the definition's buffer */
	uint64_t revision; /* the buffer's revision it last laid out */
	double blink;
	float zoom;   /* percent of the code face: the application's and the user's; 0: 100 */
	float gutter; /* the gutter's width as laid out, in dips */
	float preferred_x;
	uint32_t first_line; /* what shows */
	uint32_t lines_shown;
	uint32_t match;      /* the find's current match + 1 */
	uint32_t hot_range;  /* the range under the pointer + 1: a link, a squiggle */
	uint32_t completion; /* the completion row the keyboard is on + 1 */
	uint8_t find_open;   /* its find bar shows */
	uint8_t selecting;
	uint8_t minimap_drag;
	uint8_t link_passive;  /* ui's: the queried link is passive: it is not lit */
	uint8_t find_known;    /* ui's: find_hash holds */
	uint8_t match_known;   /* ui's: match_total and match_before hold for match_key */
	uint32_t find_hash;    /* ui's: the hash of the find bar's text as ui last read it */
	uint32_t match_total;  /* ui's: the find's matches in the buffer, as counted for match_key */
	uint32_t match_before; /* ui's: the matches that begin before match_at */
	txt_location match_at;
	uint64_t match_key;        /* ui's: the buffer, its revision and the query the matches were counted for */
	uint64_t virtual_lines;    /* the application's: with no buffer bound, the lines of virtual text it shows, each
	                              asked for by UI_Q_LINE as it shows */
	uint64_t virtual_line;     /* the line of that text the keyboard is on */
	uint64_t rows;             /* its content's visual rows as laid out: lines, their wrapped rows, annotations */
	uint64_t first_row;        /* the visual row first_line's annotations begin at */
	uint64_t committed;        /* the buffer's revision when it last committed: UI_EV_COMMIT as the keyboard
	                              leaves */
	uint64_t cookie_revision;  /* the highlighter's checkpoint where cache could not be had: the revision for which
	                              line cookie_line starts with cookie */
	uint64_t compose_revision; /* the buffer's revision once the IME's provisional text went in at compose_at */
	txt_location compose_at;
	uint32_t compose_len; /* that text's bytes */
	uint32_t cookie_line;
	uint32_t cookie;
	uint32_t wrap_columns; /* the columns a wrapped row holds, as laid out; 0: lines do not wrap */
	uint32_t columns;      /* the widest line's columns, as laid out */
	float cell_width;      /* a column's width and a row's height in the code face, in dips, as laid out */
	float row_height;
	float numbers;              /* the line numbers' column, in dips, as laid out; 0: none */
	float find_height;          /* the find bar's height, as laid out; 0: closed */
	float map_width;            /* the minimap's width, as laid out; 0: none */
	uint8_t composing;          /* the IME's provisional text is in the buffer */
	txt_selection queried_link; /* the queried link under the pointer; empty when there is none */
	ui_code_cache* cache; /* ui's: the highlighter's checkpoints and the wrapped rows' prefix sums for a bound buffer,
	                         from the context's allocator until the view closes; NULL: none */
} ui_code_state;

typedef struct ui_diff_state
{
	ui_control control;
	ui_diff diff; /* what is bound */
	ui_scroller scroll;
	uint32_t hunk; /* the current hunk + 1: what next and previous move from */
	uint32_t first_row;
	float split;     /* side by side: the left column's share, 0 to 1; 0: half */
	uint8_t unified; /* the application's: one column, removed lines above added ones */
	uint8_t reserved[3];
	uint32_t rows;       /* its content's rows as laid out */
	uint32_t caret_row;  /* the row the keyboard is on */
	uint32_t anchor_row; /* where a selection of rows extends from to the caret's */
	uint32_t columns;    /* the widest line of either side, in columns, as laid out */
	float cell_width;    /* a column's width and a row's height in the code face, in dips, as laid out */
	float row_height;
	float numbers; /* a side's line numbers' column, in dips, as laid out */
	uint8_t side;  /* the side the selection is on: 0 the left, 1 the right */
	uint8_t selecting;
	uint8_t split_drag; /* the bar between the sides is being dragged */
	uint8_t padding;
} ui_diff_state;

typedef struct ui_hex_state
{
	ui_control control;
	ui_bytes bytes; /* what is bound */
	ui_scroller scroll;
	uint64_t caret; /* byte offsets: the selection runs from anchor to caret */
	uint64_t anchor;
	double blink;
	uint8_t nibble;  /* the caret is on its byte's low nibble */
	uint8_t in_text; /* the caret is in the text column */
	uint8_t selecting;
	uint8_t reserved[5];
	uint64_t first_row;       /* the row that shows first, as laid out */
	uint64_t undo_offset[32]; /* the bytes typed over, oldest first: each one's offset, and what it held before
	                             and after */
	uint8_t undo_before[32];
	uint8_t undo_after[32];
	uint32_t undo_count; /* the edits held */
	uint32_t undo_at;    /* where undo stands among them: those from it on are undone, for redo */
	uint32_t rows_shown; /* as laid out */
	uint32_t digits;     /* the address column's hexadecimal digits, as laid out */
	float cell_width;    /* a column's width and a row's height in the code face, in dips, as laid out */
	float row_height;
} ui_hex_state;

typedef struct ui_cells_state
{
	ui_control control;
	ui_cells cells; /* what is bound */
	ld_sizef cell;  /* a cell's size as laid out, in dips */
	double blink;
	uint32_t select_from; /* cell indices; equal: no selection */
	uint32_t select_to;
	uint32_t fit; /* UI_FIT_*: UI_FIT_INTEGER by default where its pixels allow */
	uint8_t selecting;
	uint8_t reserved[3];
	ld_pointf origin; /* the first cell's top-left corner, in the view's dips, as laid out */
	uint32_t zoom;    /* the code face's zoom its cells are drawn at, in percent, as laid out */
	uint32_t padding;
} ui_cells_state;

/* ---- Pictures ------------------------------------------------------------------------------------------------- */

/* UI_VIEWER's style, flags. UI_VIEWER_CLICK_ZOOM: click a photo to magnify, drag from Fit to inspect temporarily.
   UI_VIEWER_WHEEL_ZOOM: the wheel steps the zoom about the pointer, Control or not, and a tilt pans.
   UI_VIEWER_WHEEL_PASS: the vertical wheel without Control is the view's, magnified or not, unless inspecting. */
enum
{
	UI_VIEWER_CLICK_ZOOM = 1,
	UI_VIEWER_WHEEL_ZOOM = 2,
	UI_VIEWER_WHEEL_PASS = 4
};

/* ui_viewer_state.fit */
enum
{
	UI_VIEWER_FIT = 0, /* the whole picture fits */
	UI_VIEWER_FILL,    /* it covers the viewer */
	UI_VIEWER_ACTUAL,  /* a pixel of it to a pixel of the screen */
	UI_VIEWER_ZOOM     /* at zoom, about centre */
};

/* ui_viewer_state.compare */
enum
{
	UI_COMPARE_NONE = 0,
	UI_COMPARE_SIDE, /* the two side by side, zoomed and panned together */
	UI_COMPARE_SPLIT /* one over the other, a divider showing each on its side */
};

/* ui_viewer_state.projection */
enum
{
	UI_PROJECT_FLAT = 0,
	UI_PROJECT_PANORAMA /* an equirectangular picture seen from inside its sphere */
};

typedef struct ui_viewer_state
{
	ui_control control;
	draw_texture_ref texture; /* the application's: the picture, or its preview while it loads */
	draw_texture_ref other;   /* the application's: what it is compared with; generation 0: none */
	ld_size size;             /* the application's: the picture's pixels, as stored */
	ld_size other_size;
	const draw_transform* grade; /* the application's grading, held while set; null: none */
	uint32_t orientation;        /* the application's: a dd_orientation, how the stored picture is shown */
	uint32_t fit;                /* UI_VIEWER_*: the application's and the user's */
	uint32_t compare;            /* UI_COMPARE_* */
	uint32_t projection;         /* UI_PROJECT_* */
	float zoom;                  /* screen pixels to a pixel of the picture, at UI_VIEWER_ZOOM */
	float split;                 /* a split compare's divider, 0 to 1 across */
	ld_pointf centre;            /* the picture's point at the viewer's centre, in its pixels as shown */
	float yaw;                   /* a panorama's camera, in degrees */
	float pitch;
	float fov;
	float grab_zoom; /* where a drag or a pinch began */
	ld_pointf grab;
	uint8_t dragging;
	uint8_t pending;            /* the application's: the picture is still loading */
	uint8_t smooth;             /* the application's: sampled bilinearly where it is scaled */
	uint8_t upload_due;         /* ui's: the bound pixels changed in place and are to be uploaded again */
	uint32_t other_orientation; /* the application's: the dd_orientation the other is shown by */
	float wheel;                /* the wheel's notches not yet stepped */
	ld_size pano_full;          /* the application's: a panorama's whole sphere, in its pixels - GPano's full width
	                               and height; 0: the picture spans the full turn, on the horizon */
	ld_rect pano_crop;          /* the application's: what of that sphere the picture holds, in its pixels - GPano's
	                               crop, whose size is the picture's */
	ui_pixels pixels;           /* a picture bound with ui_bind_pixels, shown in place of texture, size and
	                               orientation */
	draw_texture_ref bound;     /* what the host made of it */
	uint32_t uploaded;          /* the generation it holds */
	uint32_t uploads;           /* its uploads: what tells damage of pixels replaced in place */
	float measure_max_height;   /* optional height limit in dips when measuring, 0 to use available space */
	float inspect_width;        /* ui's: the picture's width as an inspect shows it, in screen pixels; 0: the default,
	                               a pixel to a pixel - twice Fit where Fit is that already */
	ld_pointf inspect_centre;   /* ui's: the centre an inspect showed as it last took the pointer or the wheel, as a
	                               fraction of the oriented picture */
	ld_pointf inspect_point;    /* ui's: the picture's point an inspect's press began on, as a fraction of the oriented
	                               picture */
	ld_pointf inspect_at;       /* ui's: where that press was, in the dips of the view's surface: the point stays under
	                               it while the view moves */
	ld_pointf inspect_pointer;  /* ui's: where the pointer is during an inspect, in the same dips; it crosses the
	                               picture from the point pressed as fast as it would cross it at Fit */
	bool overlay;               /* the application's: ask the view for UI_EV_PAINT over the picture */
	ld_rectf part;              /* ui's: what of the picture the last paint showed, as fractions of it as shown; empty:
	                               none, a panorama or a compare */
	float part_scale;           /* ui's: screen pixels to a pixel of the picture in that paint, an inspect's too */
	ld_rectf hold;              /* the application's: a part of the viewer - a navigator drawn over the picture - in its
	                               own dips from its top-left corner, whose pointer the view hears as UI_EV_POINTER, at
	                               in the same dips: hovered, and a left press with its drag and release wherever they
	                               go. The picture takes none of it. Empty: none */
	uint32_t hold_cursor;       /* the application's: the UI_CURSOR_* over hold, which the view may change as it hears
	                               the pointer move there */
	bool hold_hot;              /* ui's: the pointer was over hold as it last moved */
} ui_viewer_state;

typedef struct ui_video_state
{
	ui_control control;
	draw_texture_ref frame; /* the application's: the frame to show */
	ld_size size;           /* the application's: its pixels */
	float aspect;           /* the application's: a pixel's width over its height; 0: square */
	uint32_t fit;           /* UI_FIT_* */
	uint8_t pending;        /* no frame yet: its ground shows */
	uint32_t frames;        /* the times it was updated: what tells damage of a frame replaced in place */
	bool overlay;           /* ask the view for UI_EV_PAINT over the fitted picture */
	ld_size laid_size;      /* ui's: size, aspect and fit as the last update found them */
	float laid_aspect;
	uint32_t laid_fit;
} ui_video_state;

typedef struct ui_framebuffer_state
{
	ui_control control;
	ui_pixels pixels;         /* what is bound */
	draw_texture_ref texture; /* what the host made of them */
	uint32_t uploaded;        /* the generation it holds */
	uint32_t fit;             /* UI_FIT_*: the application's */
	uint8_t smooth;           /* the application's: bilinear where it is scaled; point by default */
	uint8_t upload_due;       /* ui's: the pixels changed in place and are to be uploaded again */
	uint32_t uploads;         /* its uploads: what tells damage of pixels replaced in place */
} ui_framebuffer_state;

/* ---- Charts, forms and the canvas ----------------------------------------------------------------------------- */

/* UI_CHART's style. */
enum
{
	UI_CHART_LINE = 0,
	UI_CHART_AREA,
	UI_CHART_BAR,
	UI_CHART_CANDLE,
	UI_CHART_PIE,
	UI_CHART_HISTOGRAM,
	UI_CHART_TIMELINE,
	UI_CHART_SPECTRUM
};

typedef struct ui_chart_state
{
	ui_control control;
	ui_binding binding;
	double x_first; /* the x that shows - positions, or time where a field is UI_USE_TIME; both 0: all of it */
	double x_last;
	double y_min; /* the y that shows; both 0: fitted to what shows, or the definition's min and max */
	double y_max;
	double grab_first; /* where a pan began */
	uint64_t hot;      /* the key of the record under the pointer */
	ld_pointf pointer; /* the crosshair, in dips */
	uint8_t dragging;
	uint8_t follow;    /* the application's: the newest record stays in view as records come */
	uint8_t minimap;   /* the application's: an overview strip below it, in which a drag moves what shows */
	uint8_t log_scale; /* the application's */
	uint32_t reserved;
	uint32_t hot_at; /* the position of hot in the order: a hint, checked against its key */
} ui_chart_state;

typedef struct ui_form_state
{
	ui_control control;
	ui_form form; /* what is bound */
	ui_scroller scroll;
	ui_line edit;         /* the text of the field being typed in, in the definition's buffer */
	uint32_t focus;       /* the field with the keyboard + 1 */
	uint32_t hot;         /* the field under the pointer + 1 */
	uint32_t editing;     /* the field whose text edit holds + 1 */
	uint32_t invalid;     /* the field whose value was refused + 1 */
	float label_width;    /* the labels' column, in dips; 0: as the widest asks */
	float widest;         /* ui's: the widest label as last measured, in dips, in widest_font */
	uint32_t widest_font; /* ui's: the font it was measured in; 0: not measured */
	uint32_t dragging;    /* the field whose slider is being dragged + 1 */
	uint32_t open;        /* the field whose popup - its choices, a path's completions - is open + 1 */
} ui_form_state;

/* ui_canvas_state.wants */
enum
{
	UI_CANVAS_POINTER = 0x01, /* presses, their moves and releases */
	UI_CANVAS_HOVER = 0x02,   /* moves with no press */
	UI_CANVAS_WHEEL = 0x04,
	UI_CANVAS_KEYS = 0x08, /* every key while it has the keyboard, before commands */
	UI_CANVAS_TEXT = 0x10,
	UI_CANVAS_STEP = 0x20,    /* the window's fixed step */
	UI_CANVAS_SNAPSHOT = 0x40 /* it answers UI_Q_SNAPSHOT */
};

typedef struct ui_canvas_state
{
	ui_control control;
	uint32_t wants;         /* UI_CANVAS_*: the application's */
	uint32_t cursor;        /* the pointer's shape over it, a ui_cursor: the application's */
	uint64_t paints;        /* the times it has painted */
	ld_pointf pointer;      /* where the pointer last was, in its dips */
	uint8_t captured;       /* a press holds the pointer */
	uint8_t inside;         /* the pointer is over it */
	uint8_t button;         /* ui's: the button whose press holds the pointer */
	uint32_t updates;       /* the times the application updated it: what tells damage of what its commands do not
	                           show - a texture whose pixels were replaced in place */
	float height_per_width; /* 0: use the definition's size; otherwise measure height from the available width */
	float height_extra;     /* additional dips for width-based measurement */
} ui_canvas_state;

#ifdef __cplusplus
}
#endif

#endif

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the theme - the colours the built-in kinds draw in, the code view's palette, and the sizes and times they
// take. A zero in a theme is "the default": the dark or the light default, as the theme says, so an application names
// only what it changes. C17 that also compiles as C++.

#ifndef LIBDESKTOP_UI_THEME_H
#define LIBDESKTOP_UI_THEME_H

#include "libdesktop/ui/types.h"
#include "libdesktop/draw/color.h"
#include "libdesktop/text/syntax.h"

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	UI_SERIES = 8,                          /* a chart's series colours */
	UI_CODE_STYLES = TXT_STYLE_MD_QUOTE + 1 /* the code view's colours, one for each txt_style */
};

/* The sizes the kinds take, in dips, and the times they wait, in milliseconds. Zero takes the default beside it. */
typedef struct ui_metrics
{
	uint16_t unit;          /* the spacing other room is a multiple of: 4 */
	uint16_t control;       /* the height of a button, an edit, a dropdown, a number: 28 */
	uint16_t row;           /* a row of a list, a tree, a table, the properties and a menu: 24 */
	uint16_t pad_x;         /* a button's and an entry's room beside their text: 10 */
	uint16_t pad_y;         /* above and below it: 4 */
	uint16_t gap;           /* between an icon and its text, a check and its label: 6 */
	uint16_t radius;        /* the corners of buttons, entries, panels and popups: 4 */
	uint16_t border;        /* a border: 1 */
	uint16_t ring;          /* the focus ring: 2 */
	uint16_t icon;          /* an icon: 16 */
	uint16_t icon_large;    /* a large icon: 24 */
	uint16_t check;         /* a check's and a radio's box: 16 */
	uint16_t onoff_width;   /* a switch's track: 36 */
	uint16_t onoff_height;  /* 20 */
	uint16_t slider_thumb;  /* a slider's knob: 16 */
	uint16_t slider_track;  /* its track: 4 */
	uint16_t progress;      /* a progress bar: 4 */
	uint16_t scroll_bar;    /* a scroll bar: 12 */
	uint16_t scroll_thumb;  /* the shortest a thumb is: 24 */
	uint16_t splitter;      /* a splitter's bar, in a slot and in UI_SPLIT: 5 */
	uint16_t split_min;     /* the least a pane or a slot with a splitter is given: 24 */
	uint16_t tab;           /* a tab strip: 32 */
	uint16_t tab_width;     /* the most a document tab takes: 200 */
	uint16_t menu_pad;      /* room round a menu's rows: 4 */
	uint16_t menu_width;    /* the least a menu is wide: 160 */
	uint16_t tooltip_width; /* the widest a tooltip's text goes before it wraps: 300 */
	uint16_t tile;          /* a tile's width at 100%: 160 */
	uint16_t tile_gap;      /* between tiles: 8 */
	uint16_t section;       /* a section's heading: 28 */
	uint16_t minimap;       /* a minimap's width: 72 */
	uint16_t indent;        /* a tree's indent at each depth: 16 */
	uint16_t header;        /* a table's heading row: 28 */
	uint16_t column_min;    /* the narrowest a column is dragged to: 32 */
	uint16_t gutter;        /* a code view's gutter beside its numbers: 16 */
	uint16_t caret;         /* the caret: 1 */
	uint16_t shadow;        /* a popup's shadow: 8 */
	uint16_t arrow;         /* a bubble's arrow: 8 */
	uint16_t dialog_width;  /* a dialog's width where it says none: 420 */
	uint16_t dialog_pad;    /* the room inside a dialog: 20 */
	uint16_t drag;          /* how far a press moves before it is a drag: 4 */
	uint16_t tooltip_delay; /* ms the pointer rests before a tooltip shows: 500 */
	uint16_t blink;         /* ms the caret shows, and then hides: 530 */
	uint16_t transition;    /* ms a transition takes where its definition says none: 150 */
	uint16_t type_ahead;    /* ms between letters that still extend type-ahead's search: 1000 */
	uint16_t submenu_delay; /* ms the pointer rests on a row before its submenu opens: 300 */
	uint16_t double_click;  /* ms between the presses of a double click, where the platform does not count: 500 */
	uint16_t reserved[2];
} ui_metrics;

/* The colours. Zero takes the default beside the use, the dark one or the light. */
typedef struct ui_theme
{
	uint32_t dark;   /* 1: the dark defaults fill what is zero; 0: the light */
	ui_color ground; /* a view's ground */
	ui_color panel;  /* UI_PANEL's ground */
	ui_color raised; /* what stands on the ground: a card, a tile */
	ui_color text;
	ui_color text_muted;
	ui_color text_disabled;
	ui_color accent; /* the primary button, a toggle that is on, a selection with the keyboard */
	ui_color accent_hover;
	ui_color accent_text; /* text on the accent */
	ui_color button;
	ui_color button_hover;
	ui_color button_pressed;
	ui_color button_text;
	ui_color border;
	ui_color border_hover;
	ui_color focus_ring;
	ui_color divider;   /* a separator, a table's lines, a splitter */
	ui_color selection; /* selected text, and selected records while their control has the keyboard */
	ui_color selection_text;
	ui_color selection_inactive; /* selected records while it has not */
	ui_color hover;              /* a record or a menu row under the pointer */
	ui_color edit;               /* an entry's ground */
	ui_color edit_text;
	ui_color placeholder; /* an empty entry's cue */
	ui_color caret;
	ui_color link;
	ui_color error;
	ui_color warning;
	ui_color success;
	ui_color info;
	ui_color popup; /* a menu's, a list's and a dialog's ground */
	ui_color popup_text;
	ui_color popup_border;
	ui_color tooltip;
	ui_color tooltip_text;
	ui_color scrim; /* what dims a window under its modal dialog */
	ui_color shadow;
	ui_color scroll_track;
	ui_color scroll_thumb;
	ui_color scroll_thumb_hover;
	ui_color header; /* a table's heading */
	ui_color header_text;
	ui_color section; /* a section's heading */
	ui_color section_text;
	ui_color match;        /* the characters a search matched */
	ui_color find;         /* a document's find matches, behind their text */
	ui_color current_line; /* the band behind the caret's line */
	ui_color gutter;
	ui_color gutter_text;
	ui_color minimap;
	ui_color minimap_view; /* the minimap's band of what shows */
	ui_color added;        /* a diff's added lines */
	ui_color removed;
	ui_color changed;
	ui_color track; /* a slider's, a progress bar's and a switch's track */
	ui_color fill;  /* the part of a track its value fills */
	ui_color thumb; /* a slider's and a switch's knob */
	ui_color check; /* a check's mark */
	ui_color badge;
	ui_color badge_text;
	ui_color rating; /* a rating's stars */
	ui_color chart_grid;
	ui_color chart_axis;
	ui_color chart_up; /* a candle that closed higher than it opened */
	ui_color chart_down;
	ui_color series[UI_SERIES];    /* a chart's series, in turn, where a field names no colour */
	ui_color code[UI_CODE_STYLES]; /* the code view, the diff and Markdown, by txt_style */
	ui_color chrome;               /* the ground of a UI_CHROME box */
	ui_metrics metrics;
} ui_theme;

/* Every colour and metric of the dark theme (dark true) or the light, written into *out. */
void ui_theme_defaults(bool dark, ui_theme* out);

/* theme with each zero colour and metric replaced by its default, the dark or the light as theme->dark says, written
   into *out. out may be theme. */
void ui_theme_resolve(const ui_theme* theme, ui_theme* out);

/* A colour as draw takes it. */
static inline draw_color ui_color_draw(ui_color c)
{
	return draw_color_from_color32(c);
}

#ifdef __cplusplus
}
#endif

#endif

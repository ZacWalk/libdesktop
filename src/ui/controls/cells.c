// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_CELLS - a grid of character cells (ui_bind_cells): a PC's text screen, each cell a character of code
// page 437 and an attribute - its foreground in the low four bits, its background in the next three, blinking in the
// top - in the sixteen colours of its palette, the VGA's where it binds none. The cells are set in the code face,
// zoomed so that the grid fits the control as its fit says: UI_FIT_CONTAIN (the default) by whole multiples where it
// is at least as large as the grid and by less where it is not, UI_FIT_INTEGER by whole multiples alone, UI_FIT_COVER
// as small as covers it, UI_FIT_STRETCH as large as fits whole - a font keeps its shape, so as CONTAIN without whole
// multiples. The cursor is an underline that blinks in its cell's colour.
//
// The control is the program's screen: while it has the keyboard every key is the program's (UI_KIND_ALL_KEYS) - Tab
// and the commands' keys among them, pressed and released, go on to the view as UI_EV_KEY - and text typed is
// UI_EV_TEXT. It takes only the pointer's selection of cells - a drag, a double click for a word - which Ctrl+C or
// Ctrl+Insert copies as text, row by row, and Escape lets go of; with nothing selected those keys are the program's
// too, and Copy and Select All come from a menu's commands.
//
// What the view hears:
//   UI_EV_TEXT     text typed, or set by the agent: in.text
//   UI_EV_KEY      the core's: a key it did not take, pressed or released - in.input
//   UI_EV_SELECT   the selection made: item its first cell + 1 (0: none), in.selection's anchor and focus the cells
//                  it runs between, count the cells in it
//   UI_EV_CONTEXT  the secondary button: item the cell under it + 1, in.point where

#include "ui_internal.h"

#include <math.h>
#include <string.h>

enum
{
	CELLS_SIDE_MAX = 1024,      /* the most columns or rows a grid has */
	CELLS_SNAPSHOT_TEXT = 65536 /* the bytes of a snapshot's text, at most */
};

/* Code page 437 as Unicode, as a PC's screen shows it: 0 and 255 blank. */
// clang-format off
static const uint16_t cells_cp437[256] = {
	0x0020,0x263A,0x263B,0x2665,0x2666,0x2663,0x2660,0x2022,0x25D8,0x25CB,0x25D9,0x2642,0x2640,0x266A,0x266B,0x263C,
	0x25BA,0x25C4,0x2195,0x203C,0x00B6,0x00A7,0x25AC,0x21A8,0x2191,0x2193,0x2192,0x2190,0x221F,0x2194,0x25B2,0x25BC,
	0x0020,0x0021,0x0022,0x0023,0x0024,0x0025,0x0026,0x0027,0x0028,0x0029,0x002A,0x002B,0x002C,0x002D,0x002E,0x002F,
	0x0030,0x0031,0x0032,0x0033,0x0034,0x0035,0x0036,0x0037,0x0038,0x0039,0x003A,0x003B,0x003C,0x003D,0x003E,0x003F,
	0x0040,0x0041,0x0042,0x0043,0x0044,0x0045,0x0046,0x0047,0x0048,0x0049,0x004A,0x004B,0x004C,0x004D,0x004E,0x004F,
	0x0050,0x0051,0x0052,0x0053,0x0054,0x0055,0x0056,0x0057,0x0058,0x0059,0x005A,0x005B,0x005C,0x005D,0x005E,0x005F,
	0x0060,0x0061,0x0062,0x0063,0x0064,0x0065,0x0066,0x0067,0x0068,0x0069,0x006A,0x006B,0x006C,0x006D,0x006E,0x006F,
	0x0070,0x0071,0x0072,0x0073,0x0074,0x0075,0x0076,0x0077,0x0078,0x0079,0x007A,0x007B,0x007C,0x007D,0x007E,0x2302,
	0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
	0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
	0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
	0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
	0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
	0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
	0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
	0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x0020
};

/* The VGA's sixteen colours, as ui_colors. */
static const ui_color cells_vga[16] = {
	0xFF000000, 0xFFAA0000, 0xFF00AA00, 0xFFAAAA00, 0xFF0000AA, 0xFFAA00AA, 0xFF0055AA, 0xFFAAAAAA,
	0xFF555555, 0xFFFF5555, 0xFF55FF55, 0xFFFFFF55, 0xFF5555FF, 0xFFFF55FF, 0xFF55FFFF, 0xFFFFFFFF
};
// clang-format on

/* Where the grid lies, and the font it is set in. */
typedef struct cells_geo
{
	ld_rectf bounds;
	ld_pointf origin; /* the first cell's top-left corner */
	ld_sizef cell;
	draw_font font;
	uint32_t zoom;
	uint32_t columns;
	uint32_t rows;
	uint32_t reserved;
} cells_geo;

/* How a cell shows. */
typedef struct cells_look
{
	ui_color fg;
	ui_color bg;
	uint8_t ch;
	bool shown; /* its character: not blank, and not blinking off */
} cells_look;

/* ---- The grid ------------------------------------------------------------------------------------------------- */

static uint32_t cells_count(const ui_cells_state* st)
{
	return st->cells.cells.p != NULL ? st->cells.columns * st->cells.rows : 0;
}

static ui_color cells_color(const ui_cells_state* st, uint32_t index)
{
	return st->cells.palette.len == 16 && st->cells.palette.p != NULL ? st->cells.palette.p[index & 0xFu]
	                                                                  : cells_vga[index & 0xFu];
}

static bool cells_blank(uint8_t ch)
{
	return ch == 0x00u || ch == 0x20u || ch == 0xFFu;
}

static uint32_t cells_sel_from(const ui_cells_state* st)
{
	return st->select_from < st->select_to ? st->select_from : st->select_to;
}

static uint32_t cells_sel_to(const ui_cells_state* st)
{
	return st->select_from < st->select_to ? st->select_to : st->select_from;
}

static cells_look cells_look_of(const ui_cells_state* st, uint32_t index, bool blink_on)
{
	const uint8_t ch = st->cells.cells.p[(size_t)index * 2u];
	const uint8_t attr = st->cells.cells.p[(size_t)index * 2u + 1u];
	const bool selected = index >= cells_sel_from(st) && index < cells_sel_to(st);
	cells_look look;
	look.ch = ch;
	look.fg = cells_color(st, attr & 0x0Fu);
	look.bg = cells_color(st, (uint32_t)(attr >> 4) & 0x07u);
	look.shown = !cells_blank(ch) && (blink_on || (attr & 0x80u) == 0);
	if (selected)
	{
		const ui_color fg = look.fg;
		look.fg = look.bg;
		look.bg = fg;
	}
	return look;
}

/* A cell's character as UTF-8 into out, which holds three bytes; its length. */
static size_t cells_utf8(uint8_t ch, uint8_t* out)
{
	const uint32_t cp = cells_cp437[ch];
	if (cp < 0x80u)
	{
		out[0] = (uint8_t)cp;
		return 1;
	}
	if (cp < 0x800u)
	{
		out[0] = (uint8_t)(0xC0u | (cp >> 6));
		out[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
		return 2;
	}
	out[0] = (uint8_t)(0xE0u | (cp >> 12));
	out[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
	out[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
	return 3;
}

/* The text of cells [from, to) of one row, blanks as spaces and the trailing ones dropped, added to b. */
static void cells_add_text(ld_string_buf* b, const ui_cells_state* st, uint32_t from, uint32_t to)
{
	uint32_t end = to;
	uint32_t i;
	while (end > from && cells_blank(st->cells.cells.p[(size_t)(end - 1u) * 2u]))
	{
		end -= 1;
	}
	for (i = from; i < end; ++i)
	{
		uint8_t bytes[3];
		const size_t n = cells_utf8(st->cells.cells.p[(size_t)i * 2u], bytes);
		ld_string_buf_add(b, dd_string_make(bytes, n));
	}
}

/* Cells [from, to) as text: each row's part of them, rows joined by breaks. */
static void cells_text(ld_string_buf* b, const ui_cells_state* st, uint32_t from, uint32_t to, dd_string brk)
{
	const uint32_t columns = st->cells.columns;
	uint32_t at = from;
	while (at < to)
	{
		const uint32_t row_end = (at / columns + 1u) * columns;
		const uint32_t end = row_end < to ? row_end : to;
		if (at != from)
		{
			ld_string_buf_add(b, brk);
		}
		cells_add_text(b, st, at, end);
		at = end;
	}
}

/* ---- The geometry --------------------------------------------------------------------------------------------- */

/* A cell of the code face at zoom, in dips - a digit's advance by the font's line - or fallback where the host has no
   font. */
static ld_sizef cells_cell(ui_ctx* c, uint32_t zoom, ld_sizef fallback)
{
	ui_cell_metrics cell;
	if (ui_text_cell_metrics(c, UI_FACE_CODE, zoom, &cell) && cell.width > 0.0f && cell.height > 0.0f)
	{
		return ui_sizef(cell.width, cell.height);
	}
	return fallback;
}

static void cells_geometry(ui_ctx* c, ui_cells_state* st, ld_rectf bounds, bool set, cells_geo* g)
{
	const uint32_t columns = cells_count(st) != 0 ? st->cells.columns : 0;
	const uint32_t rows = cells_count(st) != 0 ? st->cells.rows : 0;
	const ld_sizef base = cells_cell(c, 100, ui_sizef(8.0f, 16.0f));
	float s = 1.0f;
	memset(g, 0, sizeof *g);
	g->bounds = bounds;
	g->columns = columns;
	g->rows = rows;
	if (columns != 0 && rows != 0 && base.width > 0.0f && base.height > 0.0f)
	{
		const float sx = bounds.width / ((float)columns * base.width);
		const float sy = bounds.height / ((float)rows * base.height);
		const float least = ui_minf(sx, sy);
		/* a whole multiple a rounding error short of one is that multiple */
		const float whole = floorf(least + 0.001f);
		switch (st->fit)
		{
		case UI_FIT_COVER: s = ui_maxf(sx, sy); break;
		case UI_FIT_STRETCH: s = least; break;
		case UI_FIT_INTEGER: s = ui_maxf(1.0f, whole); break;
		default: s = whole >= 1.0f ? whole : least; break;
		}
	}
	if (!(s > 0.0f) || !isfinite(s))
	{
		s = 1.0f;
	}
	g->zoom = (uint32_t)ui_clampf(floorf(s * 100.0f + 0.5f), 10.0f, 1000.0f);
	g->font = g->zoom == 100u ? ui_font(c, UI_FACE_CODE) : ui_font_zoomed(c, UI_FACE_CODE, g->zoom);
	g->cell = cells_cell(c, g->zoom,
	                     ui_sizef(base.width * (float)g->zoom / 100.0f, base.height * (float)g->zoom / 100.0f));
	g->origin = ui_pointf(bounds.x + floorf((bounds.width - (float)columns * g->cell.width) * 0.5f + 0.5f),
	                      bounds.y + floorf((bounds.height - (float)rows * g->cell.height) * 0.5f + 0.5f));
	if (set)
	{
		st->cell = g->cell;
		st->origin = g->origin;
		st->zoom = g->zoom;
	}
}

/* The cell under a point, held to the grid. */
static uint32_t cells_at(const cells_geo* g, ld_pointf at)
{
	const float fx = g->cell.width > 0.0f ? floorf((at.x - g->origin.x) / g->cell.width) : 0.0f;
	const float fy = g->cell.height > 0.0f ? floorf((at.y - g->origin.y) / g->cell.height) : 0.0f;
	const uint32_t x = fx > 0.0f ? (fx < (float)g->columns ? (uint32_t)fx : g->columns - 1u) : 0;
	const uint32_t y = fy > 0.0f ? (fy < (float)g->rows ? (uint32_t)fy : g->rows - 1u) : 0;
	return y * g->columns + x;
}

/* The middle of a cell, in the view's dips. */
static ld_pointf cells_centre(const cells_geo* g, uint32_t index)
{
	return ui_pointf(g->origin.x + ((float)(index % g->columns) + 0.5f) * g->cell.width,
	                 g->origin.y + ((float)(index / g->columns) + 0.5f) * g->cell.height);
}

/* ---- Painting ------------------------------------------------------------------------------------------------- */

static void cells_draw_text(ui_paint* p, const cells_geo* g, dd_string text, float x, float y, ui_color color)
{
	ui_ctx* c = ui_paint_base(p);
	const draw_text_layout* layout = NULL;
	if (text.len == 0 || g->font == 0 || c->host == NULL || c->host->text == NULL)
	{
		return;
	}
	if (draw_text_layout_build(c->host->text, c->scratch, g->font, DRAW_TEXT_SINGLE_LINE, text, INT32_MAX, 0,
	                           &layout) == DD_OK &&
	    layout != NULL)
	{
		draw_highlight_view none;
		none.p = NULL;
		none.len = 0;
		ui_paint_layout(p, layout, ui_pointf(x, y), color, none);
	}
}

/* One row: its grounds in runs of a colour, then its characters - runs of ASCII in a colour as one text, the rest a
   cell at a time, so that a glyph from another font cannot push those after it out of their cells. */
static void cells_paint_row(ui_paint* p, const ui_cells_state* st, const cells_geo* g, uint32_t row, bool blink_on,
                            uint8_t* text)
{
	const uint32_t first = row * g->columns;
	const float y = g->origin.y + (float)row * g->cell.height;
	uint32_t x = 0;
	while (x < g->columns)
	{
		const ui_color bg = cells_look_of(st, first + x, blink_on).bg;
		uint32_t end = x + 1u;
		while (end < g->columns && cells_look_of(st, first + end, blink_on).bg == bg)
		{
			end += 1;
		}
		ui_paint_rect(p,
		              ui_rectf(g->origin.x + (float)x * g->cell.width, y, (float)(end - x) * g->cell.width,
		                       g->cell.height),
		              bg);
		x = end;
	}
	x = 0;
	while (x < g->columns)
	{
		const cells_look look = cells_look_of(st, first + x, blink_on);
		const float cx = g->origin.x + (float)x * g->cell.width;
		if (!look.shown)
		{
			x += 1;
			continue;
		}
		if (look.ch > 0x20u && look.ch < 0x7Fu)
		{
			uint32_t end = x;
			uint32_t last = x;
			size_t n = 0;
			while (end < g->columns)
			{
				const cells_look next = cells_look_of(st, first + end, blink_on);
				if (next.shown && next.ch > 0x20u && next.ch < 0x7Fu && next.fg == look.fg)
				{
					last = end;
				}
				else if (next.shown)
				{
					break;
				}
				end += 1;
			}
			for (end = x; end <= last; ++end)
			{
				const cells_look next = cells_look_of(st, first + end, blink_on);
				text[n] = (uint8_t)(next.shown ? next.ch : ' ');
				n += 1;
			}
			cells_draw_text(p, g, dd_string_make(text, n), cx, y, look.fg);
			x = last + 1u;
		}
		else
		{
			const size_t n = cells_utf8(look.ch, text);
			cells_draw_text(p, g, dd_string_make(text, n), cx, y, look.fg);
			x += 1;
		}
	}
}

static void cells_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_cells_state* st = (ui_cells_state*)state;
	const double period = (double)c->theme->metrics.blink / 1000.0;
	bool blink_on = true;
	bool blinks = false;
	cells_geo g;
	uint8_t* text;
	uint32_t row;
	uint32_t i;
	(void)d;
	cells_geometry(c, st, st->control.bounds, false, &g);
	ui_paint_rect(p, g.bounds, cells_color(st, 0));
	if (g.columns == 0 || g.rows == 0)
	{
		return;
	}
	if (period > 0.0)
	{
		const double t = c->now - st->blink;
		const double phase = t > 0.0 ? fmod(t, 2.0 * period) : 0.0;
		blink_on = phase < period;
		blinks = st->cells.cursor_x >= 0 && st->cells.cursor_y >= 0;
		for (i = 0; i < g.columns * g.rows && !blinks; ++i)
		{
			blinks = (st->cells.cells.p[(size_t)i * 2u + 1u] & 0x80u) != 0;
		}
		if (blinks)
		{
			ui_paint_want(p, c->now + (blink_on ? period - phase : 2.0 * period - phase));
		}
	}
	text = (uint8_t*)dd_arena_alloc_uninit(c->scratch, (size_t)g.columns * 3u, 1);
	if (text == NULL || !ui_paint_clip_push(p, g.bounds))
	{
		return;
	}
	for (row = 0; row < g.rows; ++row)
	{
		const float y = g.origin.y + (float)row * g.cell.height;
		if (y + g.cell.height <= g.bounds.y || y >= g.bounds.y + g.bounds.height)
		{
			continue;
		}
		ui_paint_part(p, (uint64_t)row + 1u, ui_rectf(g.origin.x, y, (float)g.columns * g.cell.width, g.cell.height));
		cells_paint_row(p, st, &g, row, blink_on, text);
		if (blink_on && st->cells.cursor_y >= 0 && (uint32_t)st->cells.cursor_y == row && st->cells.cursor_x >= 0 &&
		    (uint32_t)st->cells.cursor_x < g.columns)
		{
			const cells_look look = cells_look_of(st, row * g.columns + (uint32_t)st->cells.cursor_x, true);
			const float h = ui_maxf(1.0f, floorf(g.cell.height / 8.0f));
			ui_paint_rect(p,
			              ui_rectf(g.origin.x + (float)st->cells.cursor_x * g.cell.width, y + g.cell.height - h,
			                       g.cell.width, h),
			              look.fg);
		}
	}
	ui_paint_clip_pop(p);
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

static void cells_emit_select(ui_input_ctx* ic, const ui_cells_state* st)
{
	const uint32_t from = cells_sel_from(st);
	const uint32_t to = cells_sel_to(st);
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_SELECT;
	e.item = to > from ? (uint64_t)from + 1u : 0;
	e.in.selection.anchor = st->select_from;
	e.in.selection.focus = st->select_to;
	e.in.selection.count = to - from;
	(void)ui_emit_event(ic, &e);
}

static bool cells_copy(ui_input_ctx* ic, const ui_cells_state* st)
{
	ui_ctx* c = ui_input_base(ic);
	const uint32_t from = cells_sel_from(st);
	const uint32_t to = cells_sel_to(st);
	ld_string_buf text;
	if (to <= from || cells_count(st) == 0)
	{
		return false;
	}
	text = ld_string_buf_make(dd_arena_bytes(c->scratch, (size_t)(to - from) * 3u + (size_t)st->cells.rows * 2u + 1u));
	cells_text(&text, st, from, to, dd_string_cstr("\r\n"));
	ui_input_clipboard_set(ic, ld_string_buf_text(&text));
	return true;
}

/* The word under cell at - its run of characters that are not blank - as the selection. */
static void cells_select_word(ui_cells_state* st, uint32_t at)
{
	const uint32_t columns = st->cells.columns;
	const uint32_t start = at - at % columns;
	uint32_t from = at;
	uint32_t to = at + 1u;
	if (!cells_blank(st->cells.cells.p[(size_t)at * 2u]))
	{
		while (from > start && !cells_blank(st->cells.cells.p[(size_t)(from - 1u) * 2u]))
		{
			from -= 1;
		}
		while (to < start + columns && !cells_blank(st->cells.cells.p[(size_t)to * 2u]))
		{
			to += 1;
		}
	}
	st->select_from = from;
	st->select_to = to;
}

static bool cells_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_cells_state* st = (ui_cells_state*)state;
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
	cells_geo g;
	(void)d;
	cells_geometry(c, st, st->control.bounds, true, &g);
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
	{
		uint32_t at;
		ui_input_focus(ic);
		if (cells_count(st) == 0)
		{
			return true;
		}
		at = cells_at(&g, in->at);
		if (in->button == (uint16_t)UI_POINTER_RIGHT)
		{
			ui_event e;
			memset(&e, 0, sizeof e);
			e.type = (uint16_t)UI_EV_CONTEXT;
			e.item = (uint64_t)at + 1u;
			e.in.point = in->at;
			(void)ui_emit_event(ic, &e);
			return true;
		}
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return false;
		}
		if (in->clicks >= 2)
		{
			cells_select_word(st, at);
			ui_ctx_dirty(c);
			cells_emit_select(ic, st);
			return true;
		}
		if (st->select_from != st->select_to)
		{
			ui_ctx_dirty(c);
		}
		st->select_from = at;
		st->select_to = at;
		st->selecting = 1;
		ui_input_capture(ic);
		return true;
	}
	case UI_IN_POINTER_MOVE:
		if (st->selecting != 0 && cells_count(st) != 0)
		{
			/* the cell pressed stays selected whichever way the pointer goes */
			const uint32_t pressed = st->select_from > st->select_to ? st->select_from - 1u : st->select_from;
			const uint32_t at = cells_at(&g, in->at);
			const uint32_t from = st->select_from;
			const uint32_t to = st->select_to;
			if (at > pressed)
			{
				st->select_from = pressed;
				st->select_to = at + 1u;
			}
			else if (at < pressed)
			{
				st->select_from = pressed + 1u;
				st->select_to = at;
			}
			else if (ui_input_dragged(ic, cells_centre(&g, pressed), in->at))
			{
				st->select_from = pressed;
				st->select_to = pressed + 1u;
			}
			if (st->select_from != from || st->select_to != to)
			{
				ui_ctx_dirty(c);
			}
			return true;
		}
		ui_input_cursor(ic, UI_CURSOR_TEXT);
		return true;
	case UI_IN_POINTER_UP:
		if (st->selecting != 0)
		{
			st->selecting = 0;
			ui_input_release(ic);
			if (st->select_from != st->select_to)
			{
				cells_emit_select(ic, st);
			}
			return true;
		}
		return false;
	case UI_IN_CAPTURE_LOST: st->selecting = 0; return true;
	case UI_IN_KEY_DOWN:
		if (st->select_from != st->select_to)
		{
			if (((mods == (uint16_t)UI_MOD_CTRL || mods == (uint16_t)UI_MOD_META) && in->key == 'C') ||
			    (mods == (uint16_t)UI_MOD_CTRL && in->key == (uint16_t)UI_KEY_INSERT))
			{
				return cells_copy(ic, st);
			}
			if (mods == 0 && in->key == (uint16_t)UI_KEY_ESCAPE)
			{
				st->select_from = st->select_to;
				ui_ctx_dirty(c);
				cells_emit_select(ic, st);
				return true;
			}
		}
		return false;
	case UI_IN_TEXT:
		if (in->text.len == 0)
		{
			return false;
		}
		if (st->select_from != st->select_to)
		{
			st->select_from = st->select_to;
			ui_ctx_dirty(c);
		}
		(void)ui_emit_text(ic, (uint16_t)UI_EV_TEXT, 0, in->text);
		return true;
	case UI_IN_FOCUS:
		st->blink = c->now;
		ui_ctx_dirty(c);
		return false;
	default: return false;
	}
}

static bool cells_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_cells_state* st = (ui_cells_state*)state;
	(void)d;
	if (command == (uint32_t)UI_CMD_COPY)
	{
		return st->select_from != st->select_to && (!run || cells_copy(ic, st));
	}
	if (command == (uint32_t)UI_CMD_SELECT_ALL)
	{
		if (cells_count(st) == 0)
		{
			return false;
		}
		if (run)
		{
			st->select_from = 0;
			st->select_to = cells_count(st);
			ui_ctx_dirty(ui_input_base(ic));
			cells_emit_select(ic, st);
		}
		return true;
	}
	return false;
}

/* ---- The kind ------------------------------------------------------------------------------------------------- */

static void cells_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_cells_state* st = (ui_cells_state*)state;
	(void)d;
	st->selecting = 0;
	st->blink = c->now;
}

static void cells_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_cells_state* st = (const ui_cells_state*)state;
	const uint32_t columns = cells_count(st) != 0 ? st->cells.columns : 80u;
	const uint32_t rows = cells_count(st) != 0 ? st->cells.rows : 25u;
	const ld_sizef base = cells_cell(c, 100, ui_sizef(8.0f, 16.0f));
	const float width = (float)columns * base.width;
	const float height = (float)rows * base.height;
	(void)d;
	*out = ui_sizef(isfinite(avail.width) ? ui_minf(width, avail.width) : width,
	                isfinite(avail.height) ? ui_minf(height, avail.height) : height);
}

static void cells_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	cells_geo g;
	(void)d;
	cells_geometry(ui_layout_base(l), (ui_cells_state*)state, bounds, true, &g);
}

/* The selection held to the grid. */
static void cells_hold(ui_cells_state* st)
{
	const uint32_t count = cells_count(st);
	st->select_from = st->select_from > count ? count : st->select_from;
	st->select_to = st->select_to > count ? count : st->select_to;
}

/* The application wrote the fit or the selection. */
static void cells_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_cells_state* st = (ui_cells_state*)state;
	(void)d;
	cells_hold(st);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static dd_status cells_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_cells_state* st = (ui_cells_state*)state;
	(void)d;
	if (bound->kind == UI_BOUND_NONE)
	{
		memset(&st->cells, 0, sizeof st->cells);
	}
	else if (bound->kind == UI_BOUND_CELLS)
	{
		const ui_cells* b = &bound->as.cells;
		size_t need = 0;
		if (b->columns > (uint32_t)CELLS_SIDE_MAX || b->rows > (uint32_t)CELLS_SIDE_MAX ||
		    !dd_mul_size((size_t)b->columns * (size_t)b->rows, 2u, &need) || b->cells.len < need ||
		    (need != 0 && b->cells.p == NULL) || (b->palette.len != 0 && b->palette.len != 16u) ||
		    (b->palette.len != 0 && b->palette.p == NULL))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (b->columns != st->cells.columns || b->rows != st->cells.rows)
		{
			st->select_from = 0;
			st->select_to = 0;
			st->selecting = 0;
		}
		if (b->cursor_x != st->cells.cursor_x || b->cursor_y != st->cells.cursor_y)
		{
			/* the cursor shows at once where it moved to */
			st->blink = c->now;
		}
		st->cells = *b;
		if (need == 0)
		{
			st->cells.cells.p = NULL;
		}
	}
	else
	{
		return DD_INVALID_ARGUMENT;
	}
	cells_hold(st);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
	return DD_OK;
}

/* The cells changed in place: drawn again. */
static void cells_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	(void)d;
	(void)state;
	(void)key;
	ui_ctx_dirty(c);
}

/* The screen as text, a row a line. */
static void cells_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(s);
	const ui_cells_state* st = (const ui_cells_state*)state;
	const uint32_t count = cells_count(st);
	size_t need = 0;
	ld_string_buf text;
	(void)d;
	if (!dd_mul_size((size_t)count, 3u, &need))
	{
		need = (size_t)CELLS_SNAPSHOT_TEXT;
	}
	need += (size_t)st->cells.rows + 1u;
	if (need > (size_t)CELLS_SNAPSHOT_TEXT)
	{
		need = (size_t)CELLS_SNAPSHOT_TEXT;
	}
	text = ld_string_buf_make(dd_arena_bytes(c->scratch, need));
	if (count != 0)
	{
		cells_text(&text, st, 0, count, dd_string_cstr("\n"));
	}
	node->text = ld_string_buf_text(&text);
	node->value = (double)(cells_sel_to(st) - cells_sel_from(st));
	node->state |= (uint64_t)(UI_STATE_MULTILINE | UI_STATE_READ_ONLY);
	node->actions |= (uint64_t)(UI_CAN_FOCUS | UI_CAN_SET_TEXT | UI_CAN_SELECT);
}

static dd_status cells_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_cells_state* st = (ui_cells_state*)state;
	const uint32_t count = cells_count(st);
	(void)d;
	switch (action->kind)
	{
	case UI_DO_FOCUS: ui_input_focus(ic); return DD_OK;
	case UI_DO_SET_TEXT:
		if (action->text.len == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		(void)ui_emit_text(ic, (uint16_t)UI_EV_TEXT, 0, action->text);
		return DD_OK;
	case UI_DO_SELECT:
	{
		/* key: the first cell + 1, number the cells from it (1 where it says none); key 0 lets go of the selection */
		const double wanted = action->number >= 1.0 ? action->number : 1.0;
		if (action->key > count)
		{
			return DD_NOT_FOUND;
		}
		if (action->key == 0)
		{
			st->select_from = st->select_to;
		}
		else
		{
			const uint32_t from = (uint32_t)(action->key - 1u);
			const uint32_t room = count - from;
			st->select_from = from;
			st->select_to = from + (wanted < (double)room ? (uint32_t)wanted : room);
		}
		ui_ctx_dirty(c);
		cells_emit_select(ic, st);
		return DD_OK;
	}
	case UI_DO_CONTEXT:
	{
		ui_event e;
		memset(&e, 0, sizeof e);
		e.type = (uint16_t)UI_EV_CONTEXT;
		e.in.point = ui_pointf(st->control.bounds.x + st->control.bounds.width * 0.5f,
		                       st->control.bounds.y + st->control.bounds.height * 0.5f);
		(void)ui_emit_event(ic, &e);
		return DD_OK;
	}
	default: return DD_UNSUPPORTED;
	}
}

static const ui_kind_ops cells_ops = {
	.kind = (uint32_t)UI_CELLS,
	.state_size = (uint32_t)sizeof(ui_cells_state),
	.state_align = (uint32_t)_Alignof(ui_cells_state),
	.flags = (uint32_t)(UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_BINDS | UI_KIND_TEXT_INPUT | UI_KIND_ALL_KEYS),
	.role = (uint32_t)UI_ROLE_DOCUMENT,
	.init = cells_init,
	.update = cells_update,
	.measure = cells_measure,
	.arrange = cells_arrange,
	.paint = cells_paint,
	.input = cells_input,
	.command = cells_command,
	.bind = cells_bind,
	.changed = cells_changed,
	.snapshot = cells_snapshot,
	.act = cells_act,
};

const ui_kind_ops* ui_ops_cells(void)
{
	return &cells_ops;
}

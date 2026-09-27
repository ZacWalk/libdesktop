// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_HEX - bytes (ui_bind_bytes) a row at a time, as an address, the bytes in hexadecimal and the same bytes
// as text: "C000  A9 00 8D 20 D0 A9 0F 8D  21 D0 60 00 00 00 00 00  |.... ...!.`.....|". A caret on a byte - on one of
// its two digits in the hexadecimal column, on its character in the text column - moves by the keys and the pointer,
// and a selection of bytes runs from the anchor to it, the anchor's byte in it and the caret's not. Where the bytes
// are writable (UI_BYTES_WRITABLE) a digit typed in the hexadecimal column, or a character in the text column, writes
// its byte in place; Ctrl+Z and Ctrl+Y undo and redo the last 32 bytes written, which are tinted while they are held.
//
// What the view hears:
//   UI_EV_CHANGE   a byte written - typed, pasted, undone, redone, set by the agent: item its offset in the bound
//                  bytes, in.value what it holds now
//   UI_EV_SELECT   the caret or the selection moved: item the caret's offset + 1, in.selection's focus and anchor the
//                  caret's and the anchor's offsets, count the bytes selected
//   UI_EV_VIEW     the rows shown changed: item the first row shown + 1
//   UI_EV_CONTEXT  the secondary button: item the offset under it + 1, in.point where
//
// The keys: the arrows - Left and Right by digit in the hexadecimal column, by byte with Shift and in the text column -
// Page Up and Down, Home and End of the row, Ctrl+Home and Ctrl+End, Tab between the columns; Ctrl+A, C, V, Z, Y and
// Ctrl+Shift+Z. Copying takes the selection, or the caret's byte, as the column with the caret shows it. ui_reveal's
// key, and the agent's SCROLL and SELECT keys, are an offset + 1; SELECT's number the bytes it selects from there.

#include "controls_internal.h"

#include <math.h>
#include <string.h>

enum
{
	HEX_ROW_MAX = 64,       /* the most bytes a row shows */
	HEX_LINE = 512,         /* a row's text, which HEX_ROW_MAX bytes and 16 address digits fit */
	HEX_LIGHTS = 8,         /* a row's colours */
	HEX_SNAPSHOT_ROWS = 64, /* the rows of a snapshot's text, at most */
	HEX_GROUP = 8           /* bytes between the wider gaps */
};

static const uint8_t hex_chars[] = "0123456789ABCDEF";

/* Where a hex view's parts lie. */
typedef struct hex_geo
{
	ld_rectf bounds;
	ld_rectf text; /* the viewport the rows show in */
	float cw;
	float rh;
	float pad;
	uint32_t row;     /* bytes a row */
	uint32_t digits;  /* the address's hexadecimal digits */
	uint32_t columns; /* a row's text, in columns */
	uint64_t rows;    /* the content's rows */
	draw_font font;
	bool parent_scroll;
} hex_geo;

/* What a point is over: a byte, which digit of it, which column. */
typedef struct hex_hit
{
	uint64_t offset;
	uint8_t nibble;
	uint8_t in_text;
} hex_hit;

/* ---- The bytes ------------------------------------------------------------------------------------------------ */

static uint64_t hex_len(const ui_hex_state* st)
{
	return st->bytes.bytes.p != NULL ? (uint64_t)st->bytes.bytes.len : 0;
}

static bool hex_writable(const ui_hex_state* st)
{
	return (st->bytes.flags & (uint32_t)UI_BYTES_WRITABLE) != 0 && st->bytes.bytes.p != NULL &&
	       (st->control.flags & UI_READ_ONLY) == 0;
}

static uint32_t hex_row_bytes(const ui_hex_state* st)
{
	return st->bytes.row != 0 && st->bytes.row <= (uint32_t)HEX_ROW_MAX ? st->bytes.row : 16u;
}

/* The address's digits: as many as the last byte's address takes, at least four, in pairs. */
static uint32_t hex_digits(const ui_hex_state* st)
{
	const uint64_t len = hex_len(st);
	const uint64_t base = st->bytes.base;
	uint64_t last = len != 0 && base <= UINT64_MAX - (len - 1u) ? base + (len - 1u) : base;
	uint32_t digits = 1;
	while (last > 0xFu)
	{
		last >>= 4;
		digits += 1;
	}
	if (digits < 4)
	{
		digits = 4;
	}
	return (digits + 1u) & ~1u;
}

static uint64_t hex_sel_from(const ui_hex_state* st)
{
	return st->anchor < st->caret ? st->anchor : st->caret;
}

static uint64_t hex_sel_to(const ui_hex_state* st)
{
	return st->anchor < st->caret ? st->caret : st->anchor;
}

static bool hex_digit_of(uint32_t cp, uint8_t* out)
{
	if (cp <= 0xFFu)
	{
		const int32_t d = ui_ctrl_hex_digit((uint8_t)cp);
		if (d >= 0)
		{
			*out = (uint8_t)d;
			return true;
		}
	}
	return false;
}

/* The bytes text spells in hexadecimal - pairs of digits, spaces, tabs, line breaks, commas, dashes and colons between
   them - into out, their number in *count; false for anything else in it, or more than out holds. */
static bool hex_parse(dd_string text, dd_slice_u8 out, size_t* count)
{
	size_t i;
	size_t n = 0;
	uint32_t digits = 0;
	uint8_t high = 0;
	*count = 0;
	for (i = 0; i < text.len; ++i)
	{
		const uint8_t ch = text.p[i];
		uint8_t d = 0;
		if (hex_digit_of(ch, &d))
		{
			if (digits == 0)
			{
				high = d;
				digits = 1;
			}
			else
			{
				if (n >= out.len)
				{
					return false;
				}
				out.p[n] = (uint8_t)((high << 4) | d);
				n += 1;
				digits = 0;
			}
		}
		else if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == ',' || ch == '-' || ch == ':')
		{
			if (digits != 0)
			{
				return false;
			}
		}
		else
		{
			return false;
		}
	}
	if (digits != 0)
	{
		return false;
	}
	*count = n;
	return true;
}

/* ---- The geometry --------------------------------------------------------------------------------------------- */

/* The code face: its font, a column's width and a row's height. */
static void hex_metrics(ui_ctx* c, draw_font* font, float* cw, float* rh)
{
	ui_cell_metrics cell;
	*font = ui_font(c, UI_FACE_CODE);
	*cw = 8.0f;
	*rh = 16.0f;
	if (ui_text_cell_metrics(c, UI_FACE_CODE, 100, &cell) && cell.width > 0.0f && cell.height > 0.0f)
	{
		*cw = cell.width;
		*rh = cell.height;
	}
}

/* The column of byte i's first digit, of the bar before the text column, of byte i's character. */
static uint32_t hex_col(const hex_geo* g, uint32_t i)
{
	return g->digits + 2u + 3u * i + i / (uint32_t)HEX_GROUP;
}

static uint32_t hex_bar(const hex_geo* g)
{
	return g->digits + 2u + 3u * g->row + (g->row - 1u) / (uint32_t)HEX_GROUP + 1u;
}

static uint32_t hex_text_col(const hex_geo* g, uint32_t i)
{
	return hex_bar(g) + 1u + i;
}

static uint64_t hex_top_row(const ui_hex_state* st, const hex_geo* g)
{
	return g->rh > 0.0f && st->scroll.offset.y > 0.0 ? (uint64_t)(st->scroll.offset.y / (double)g->rh) : 0;
}

static void hex_geometry(ui_ctx* c, ui_hex_state* st, ld_rectf bounds, bool set, hex_geo* g)
{
	const float bar = (float)c->theme->metrics.scroll_bar;
	const uint64_t len = hex_len(st);
	float content_w;
	double content_h;
	bool vbar;
	bool hbar;
	memset(g, 0, sizeof *g);
	g->bounds = bounds;
	g->parent_scroll = (st->control.flags & UI_SCROLL_CONTENT) != 0;
	hex_metrics(c, &g->font, &g->cw, &g->rh);
	g->pad = floorf(g->cw * 0.5f);
	g->row = hex_row_bytes(st);
	g->digits = hex_digits(st);
	if (g->parent_scroll)
	{
		while (g->row > 1u && 2.0f * g->pad + (float)(hex_bar(g) + 2u + g->row) * g->cw > bounds.width)
		{
			g->row -= 1u;
		}
	}
	g->columns = hex_bar(g) + 2u + g->row;
	g->rows = len / g->row + (len % g->row != 0 ? 1u : 0u);
	content_w = 2.0f * g->pad + (float)g->columns * g->cw;
	content_h = (double)g->rows * (double)g->rh;
	vbar = !g->parent_scroll && content_h > (double)bounds.height;
	hbar = !g->parent_scroll && content_w > bounds.width - (vbar ? bar : 0.0f);
	if (hbar && !vbar && content_h > (double)(bounds.height - bar))
	{
		vbar = true;
	}
	g->text = ui_rectf(bounds.x, bounds.y, ui_maxf(0.0f, bounds.width - (vbar ? bar : 0.0f)),
	                   ui_maxf(0.0f, bounds.height - (hbar ? bar : 0.0f)));
	if (set)
	{
		ui_scroller_extend(&st->scroll, (ui_scroll_size){(double)content_w, content_h},
		                   ui_sizef(g->text.width, g->text.height),
		                   g->parent_scroll ? 0 : (uint8_t)(UI_AXIS_X | UI_AXIS_Y));
		st->first_row = hex_top_row(st, g);
		const float page = g->parent_scroll ? ui_ctx_scrollport(c).height : g->text.height;
		st->rows_shown = g->rh > 0.0f ? (uint32_t)(page / g->rh) : 0;
		st->digits = g->digits;
		st->cell_width = g->cw;
		st->row_height = g->rh;
	}
}

static ld_rectf hex_viewport(const ui_ctx* c, const hex_geo* g)
{
	return g->parent_scroll ? ld_rectf_intersect(g->text, ui_ctx_scrollport(c)) : g->text;
}

static uint64_t hex_visible_row(const ui_hex_state* st, const hex_geo* g, ld_rectf viewport)
{
	const double top = (double)viewport.y - (double)g->text.y + (double)st->scroll.offset.y;
	return g->rh > 0.0f && top > 0.0 ? (uint64_t)(top / (double)g->rh) : 0;
}

/* Row r as it shows into out, which holds g->columns bytes: the bytes past the end are spaces. */
static void hex_format(const ui_hex_state* st, const hex_geo* g, uint64_t r, uint8_t* out)
{
	const uint64_t len = hex_len(st);
	const uint64_t first = r * g->row;
	const uint64_t address = st->bytes.base + first;
	const uint32_t bar = hex_bar(g);
	uint32_t i;
	memset(out, ' ', g->columns);
	for (i = 0; i < g->digits; ++i)
	{
		out[g->digits - 1u - i] = hex_chars[(address >> (4u * i)) & 0xFu];
	}
	out[bar] = '|';
	out[bar + 1u + g->row] = '|';
	for (i = 0; i < g->row && first + i < len; ++i)
	{
		const uint8_t b = st->bytes.bytes.p[(size_t)(first + i)];
		const uint32_t at = hex_col(g, i);
		out[at] = hex_chars[b >> 4];
		out[at + 1u] = hex_chars[b & 0xFu];
		out[hex_text_col(g, i)] = (uint8_t)(b >= 0x20u && b < 0x7Fu ? b : '.');
	}
}

/* What a point of the view is over. */
static hex_hit hex_hit_at(const ui_hex_state* st, const hex_geo* g, ld_pointf at)
{
	const uint64_t len = hex_len(st);
	const float x = at.x - g->text.x + (float)st->scroll.offset.x - g->pad;
	const double y = (double)at.y - (double)g->text.y + (double)st->scroll.offset.y;
	const float colf = g->cw > 0.0f && x > 0.0f ? floorf(x / g->cw) : 0.0f;
	const uint32_t col = colf < 65535.0f ? (uint32_t)colf : 65535u;
	const uint64_t r = g->rh > 0.0f && y > 0.0 ? (uint64_t)(y / (double)g->rh) : 0;
	const uint64_t last_row = g->rows != 0 ? g->rows - 1u : 0;
	const uint32_t bar = hex_bar(g);
	uint32_t i = 0;
	uint64_t offset;
	hex_hit h;
	h.nibble = 0;
	h.in_text = 0;
	if (col > bar)
	{
		i = col - bar - 1u;
		h.in_text = 1;
	}
	else if (col >= hex_col(g, 0))
	{
		const uint32_t span = 3u * (uint32_t)HEX_GROUP + 1u;
		const uint32_t rel = col - hex_col(g, 0);
		const uint32_t within = rel % span;
		const uint32_t k = within / 3u < (uint32_t)HEX_GROUP ? within / 3u : (uint32_t)HEX_GROUP - 1u;
		i = (rel / span) * (uint32_t)HEX_GROUP + k;
		h.nibble = (uint8_t)(within >= span - 1u || within % 3u != 0u ? 1 : 0);
	}
	if (i >= g->row)
	{
		i = g->row - 1u;
		h.nibble = (uint8_t)(h.in_text != 0 ? 0 : 1);
	}
	offset = (r > last_row ? last_row : r) * g->row + i;
	h.offset = len == 0 ? 0 : (offset >= len ? len - 1u : offset);
	return h;
}

/* ---- Moving and writing --------------------------------------------------------------------------------------- */

static void hex_emit_select(ui_input_ctx* ic, const ui_hex_state* st)
{
	const uint64_t n = hex_sel_to(st) - hex_sel_from(st);
	ui_event e;
	memset(&e, 0, sizeof e);
	e.type = (uint16_t)UI_EV_SELECT;
	e.item = st->caret + 1u;
	e.in.selection.focus = st->caret;
	e.in.selection.anchor = st->anchor;
	e.in.selection.count = n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
	(void)ui_emit_event(ic, &e);
}

/* Scrolls the least that shows the byte at offset in the column the caret is in. */
static bool hex_show(ui_ctx* c, ui_hex_state* st, const hex_geo* g, uint64_t offset)
{
	const uint64_t r = offset / g->row;
	const uint32_t i = (uint32_t)(offset % g->row);
	const uint32_t col = st->in_text != 0 ? hex_text_col(g, i) : hex_col(g, i) + st->nibble;
	const double y = (double)r * (double)g->rh;
	if (g->parent_scroll)
	{
		return ui_ctx_reveal_in_scrolls(c, ui_rectf(g->pad + (float)col * g->cw, (float)y, g->cw, g->rh));
	}
	return ui_scroller_reveal_at(&st->scroll, (ui_scroll_point){(double)(g->pad + (float)col * g->cw), y},
	                             ui_sizef(g->cw, g->rh));
}

/* The caret to offset, on digit nibble: a plain move stays on a byte, a move that extends the selection may go past
   the last; the caret shows, and the view hears it. */
static void hex_move(ui_input_ctx* ic, ui_hex_state* st, const hex_geo* g, uint64_t to, uint8_t nibble, bool extend)
{
	ui_ctx* c = ui_input_base(ic);
	const uint64_t len = hex_len(st);
	const uint64_t limit = extend ? len : (len != 0 ? len - 1u : 0);
	const uint64_t top = hex_top_row(st, g);
	st->caret = to > limit ? limit : to;
	st->nibble = (uint8_t)(st->caret < len && st->in_text == 0 ? nibble : 0);
	if (!extend)
	{
		st->anchor = st->caret;
	}
	st->blink = c->now;
	if (len != 0)
	{
		(void)hex_show(c, st, g, st->caret < len ? st->caret : len - 1u);
	}
	if (hex_top_row(st, g) != top)
	{
		(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, hex_top_row(st, g) + 1u);
	}
	ui_ctx_dirty(c);
	hex_emit_select(ic, st);
}

/* Writes value at offset, kept for undo - with the edit before it where merge says it finishes the same byte - and
   tells the view. */
static void hex_write(ui_input_ctx* ic, ui_hex_state* st, uint64_t offset, uint8_t value, bool merge)
{
	const uint32_t cap = (uint32_t)sizeof st->undo_before;
	uint8_t* at = st->bytes.bytes.p + (size_t)offset;
	const uint8_t before = *at;
	if (before == value)
	{
		return;
	}
	if (merge && st->undo_count != 0 && st->undo_at == st->undo_count && st->undo_offset[st->undo_count - 1u] == offset)
	{
		st->undo_after[st->undo_count - 1u] = value;
	}
	else
	{
		st->undo_count = st->undo_at;
		if (st->undo_count >= cap)
		{
			memmove(st->undo_offset, st->undo_offset + 1, (size_t)(cap - 1u) * sizeof st->undo_offset[0]);
			memmove(st->undo_before, st->undo_before + 1, (size_t)(cap - 1u));
			memmove(st->undo_after, st->undo_after + 1, (size_t)(cap - 1u));
			st->undo_count = cap - 1u;
		}
		st->undo_offset[st->undo_count] = offset;
		st->undo_before[st->undo_count] = before;
		st->undo_after[st->undo_count] = value;
		st->undo_count += 1u;
		st->undo_at = st->undo_count;
	}
	*at = value;
	ui_ctx_dirty(ui_input_base(ic));
	(void)ui_emit_value(ic, (uint16_t)UI_EV_CHANGE, offset, (int64_t)value);
}

/* Undoes the last byte written, or redoes the last undone; false where there is none. */
static bool hex_undo(ui_input_ctx* ic, ui_hex_state* st, const hex_geo* g, bool redo)
{
	uint32_t at;
	uint64_t offset;
	uint8_t value;
	if (!hex_writable(st) || (redo ? st->undo_at >= st->undo_count : st->undo_at == 0))
	{
		return false;
	}
	at = redo ? st->undo_at : st->undo_at - 1u;
	offset = st->undo_offset[at];
	if (offset >= hex_len(st))
	{
		st->undo_count = 0;
		st->undo_at = 0;
		return false;
	}
	value = redo ? st->undo_after[at] : st->undo_before[at];
	st->bytes.bytes.p[(size_t)offset] = value;
	st->undo_at = redo ? at + 1u : at;
	(void)ui_emit_value(ic, (uint16_t)UI_EV_CHANGE, offset, (int64_t)value);
	hex_move(ic, st, g, offset, 0, false);
	return true;
}

/* Text typed: digits in the hexadecimal column, characters in the text column, written over the bytes from the
   selection's start or the caret. False where the bytes are not writable. */
static bool hex_type(ui_input_ctx* ic, ui_hex_state* st, const hex_geo* g, dd_string text)
{
	const uint64_t len = hex_len(st);
	size_t pos = 0;
	bool typed = false;
	if (!hex_writable(st))
	{
		return false;
	}
	if (st->anchor != st->caret)
	{
		st->caret = hex_sel_from(st);
		st->anchor = st->caret;
		st->nibble = 0;
	}
	while (pos < text.len && st->caret < len)
	{
		const uint32_t cp = txt_utf8_pop(text, &pos);
		uint8_t d = 0;
		if (st->in_text != 0)
		{
			if (cp >= 0x20u && cp < 0x7Fu)
			{
				hex_write(ic, st, st->caret, (uint8_t)cp, false);
				st->caret += 1u;
				typed = true;
			}
		}
		else if (hex_digit_of(cp, &d))
		{
			const uint8_t old = st->bytes.bytes.p[(size_t)st->caret];
			uint8_t value = (uint8_t)((old & 0xF0u) | d);
			if (st->nibble == 0)
			{
				value = (uint8_t)((uint32_t)d << 4 | (old & 0x0Fu));
			}
			hex_write(ic, st, st->caret, value, st->nibble != 0);
			if (st->nibble == 0)
			{
				st->nibble = 1;
			}
			else
			{
				st->nibble = 0;
				st->caret += 1u;
			}
			typed = true;
		}
	}
	if (typed)
	{
		uint8_t nibble = st->nibble;
		if (st->caret >= len)
		{
			/* past the last byte the caret stays on it */
			st->caret = len - 1u;
			nibble = 1;
		}
		hex_move(ic, st, g, st->caret, nibble, false);
	}
	return true;
}

/* The selection - or the caret's byte - to the clipboard, as the column the caret is in shows it. */
static bool hex_copy(ui_input_ctx* ic, const ui_hex_state* st)
{
	ui_ctx* c = ui_input_base(ic);
	const uint64_t len = hex_len(st);
	uint64_t from = hex_sel_from(st);
	uint64_t to = hex_sel_to(st);
	size_t n = 0;
	size_t need = 0;
	uint8_t* out;
	uint64_t i;
	if (len == 0)
	{
		return false;
	}
	if (to <= from)
	{
		from = st->caret < len ? st->caret : len - 1u;
		to = from + 1u;
	}
	to = to > len ? len : to;
	if (!dd_mul_size((size_t)(to - from), st->in_text != 0 ? 1u : 3u, &need))
	{
		return true;
	}
	out = (uint8_t*)dd_arena_alloc_uninit(c->scratch, need != 0 ? need : 1u, 1);
	if (out == NULL)
	{
		return true;
	}
	for (i = from; i < to; ++i)
	{
		const uint8_t b = st->bytes.bytes.p[(size_t)i];
		if (st->in_text != 0)
		{
			out[n] = (uint8_t)(b >= 0x20u && b < 0x7Fu ? b : '.');
			n += 1;
		}
		else
		{
			if (n != 0)
			{
				out[n] = ' ';
				n += 1;
			}
			out[n] = hex_chars[b >> 4];
			out[n + 1] = hex_chars[b & 0xFu];
			n += 2;
		}
	}
	ui_input_clipboard_set(ic, dd_string_make(out, n));
	return true;
}

/* Bytes written from the selection's start or the caret: false where none fit or text spells none. */
static bool hex_put(ui_input_ctx* ic, ui_hex_state* st, const hex_geo* g, dd_view_u8 bytes)
{
	const uint64_t len = hex_len(st);
	const uint64_t from = st->anchor != st->caret ? hex_sel_from(st) : st->caret;
	size_t i;
	if (!hex_writable(st) || bytes.len == 0 || from >= len || bytes.len > len - from)
	{
		return false;
	}
	for (i = 0; i < bytes.len; ++i)
	{
		hex_write(ic, st, from + i, bytes.p[i], false);
	}
	hex_move(ic, st, g, from + bytes.len < len ? from + bytes.len : len - 1u, 0, false);
	return true;
}

/* The clipboard written over the bytes: its hexadecimal in that column, its bytes in the text column, as far as the
   bytes go. */
static bool hex_paste(ui_input_ctx* ic, ui_hex_state* st, const hex_geo* g)
{
	ui_ctx* c = ui_input_base(ic);
	const dd_string text = ui_input_clipboard(ic);
	const uint64_t len = hex_len(st);
	const uint64_t from = st->anchor != st->caret ? hex_sel_from(st) : st->caret;
	const size_t room = from < len ? (size_t)(len - from) : 0;
	dd_view_u8 bytes;
	if (!hex_writable(st) || text.len == 0 || room == 0)
	{
		return false;
	}
	if (st->in_text != 0)
	{
		bytes.p = text.p;
		bytes.len = text.len < room ? text.len : room;
	}
	else
	{
		const dd_slice_u8 out = dd_arena_bytes(c->scratch, text.len / 2u + 1u);
		size_t count = 0;
		if (out.p == NULL || !hex_parse(text, out, &count))
		{
			return false;
		}
		bytes.p = out.p;
		bytes.len = count < room ? count : room;
	}
	return hex_put(ic, st, g, bytes);
}

static void hex_select_all(ui_input_ctx* ic, ui_hex_state* st)
{
	st->anchor = 0;
	st->caret = hex_len(st);
	ui_ctx_dirty(ui_input_base(ic));
	hex_emit_select(ic, st);
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

static bool hex_key(ui_input_ctx* ic, ui_hex_state* st, const hex_geo* g, const ui_input* in)
{
	const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
	const bool shift = (mods & UI_MOD_SHIFT) != 0;
	const bool ctrl = (mods & (UI_MOD_CTRL | UI_MOD_META)) != 0;
	const uint64_t len = hex_len(st);
	const uint64_t row = g->row;
	const uint64_t page = (st->rows_shown > 1u ? st->rows_shown - 1u : 1u) * row;
	const uint64_t caret = st->caret;
	if (ctrl && (mods & UI_MOD_ALT) == 0)
	{
		switch (in->key)
		{
		case 'A': hex_select_all(ic, st); return true;
		case 'C': return hex_copy(ic, st);
		case 'V': return hex_paste(ic, st, g);
		case 'Z': return hex_undo(ic, st, g, shift);
		case 'Y': return !shift && hex_undo(ic, st, g, true);
		case UI_KEY_HOME: hex_move(ic, st, g, 0, 0, shift); return true;
		case UI_KEY_END: hex_move(ic, st, g, shift ? len : len - (len != 0 ? 1u : 0u), 0, shift); return true;
		default: return false;
		}
	}
	if ((mods & ~UI_MOD_SHIFT) != 0)
	{
		return false;
	}
	switch (in->key)
	{
	case UI_KEY_LEFT:
		if (!shift && st->in_text == 0 && st->nibble != 0)
		{
			hex_move(ic, st, g, caret, 0, false);
		}
		else if (caret != 0)
		{
			hex_move(ic, st, g, caret - 1u, (uint8_t)(shift || st->in_text != 0 ? 0 : 1), shift);
		}
		return true;
	case UI_KEY_RIGHT:
		if (!shift && st->in_text == 0 && st->nibble == 0 && caret < len)
		{
			hex_move(ic, st, g, caret, 1, false);
		}
		else
		{
			hex_move(ic, st, g, caret + 1u, 0, shift);
		}
		return true;
	case UI_KEY_UP: hex_move(ic, st, g, caret >= row ? caret - row : caret, st->nibble, shift); return true;
	case UI_KEY_DOWN:
	case UI_KEY_PAGE_DOWN:
	{
		/* below the last row's bytes: the last byte, or the end where the selection extends */
		const uint64_t to = caret + (in->key == (uint16_t)UI_KEY_DOWN ? row : page);
		const uint64_t last = len != 0 ? len - 1u : 0;
		const bool beyond = caret / row + 1u >= g->rows;
		hex_move(ic, st, g, to < len ? to : (shift ? len : (beyond ? caret : last)), st->nibble, shift);
		return true;
	}
	case UI_KEY_PAGE_UP:
		hex_move(ic, st, g, caret >= page ? caret - page : caret % row, st->nibble, shift);
		return true;
	case UI_KEY_HOME: hex_move(ic, st, g, caret - caret % row, 0, shift); return true;
	case UI_KEY_END:
	{
		const uint64_t start = caret - caret % row;
		const uint64_t end = start + row < len ? start + row : len;
		hex_move(ic, st, g, shift ? end : (end != 0 ? end - 1u : 0), (uint8_t)(shift ? 0 : 1), shift);
		return true;
	}
	case UI_KEY_TAB:
		if (shift)
		{
			return false;
		}
		st->in_text = (uint8_t)(st->in_text != 0 ? 0 : 1);
		st->nibble = 0;
		hex_move(ic, st, g, caret, 0, st->anchor != st->caret);
		return true;
	default: return false;
	}
}

/* Tells the view where the rows now start, where that is not before. */
static void hex_scrolled(ui_input_ctx* ic, const ui_hex_state* st, const hex_geo* g, uint64_t before)
{
	const uint64_t top = hex_top_row(st, g);
	if (top != before)
	{
		(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, top + 1u);
	}
}

static bool hex_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_hex_state* st = (ui_hex_state*)state;
	hex_geo g;
	(void)d;
	hex_geometry(c, st, st->control.bounds, true, &g);
	const uint64_t before = hex_top_row(st, &g);
	switch (in->kind)
	{
	case UI_IN_WHEEL:
		if (g.parent_scroll)
		{
			return false;
		}
		if (ui_scroller_input(ic, &st->scroll, g.bounds, in))
		{
			hex_scrolled(ic, st, &g, before);
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	case UI_IN_POINTER_DOWN:
	{
		hex_hit h;
		if (ui_scroller_input(ic, &st->scroll, g.bounds, in))
		{
			hex_scrolled(ic, st, &g, before);
			ui_ctx_dirty(c);
			return true;
		}
		ui_input_focus(ic);
		h = hex_hit_at(st, &g, in->at);
		if (in->button == (uint16_t)UI_POINTER_RIGHT)
		{
			ui_event e;
			memset(&e, 0, sizeof e);
			e.type = (uint16_t)UI_EV_CONTEXT;
			e.item = hex_len(st) != 0 ? h.offset + 1u : 0;
			e.in.point = in->at;
			(void)ui_emit_event(ic, &e);
			return true;
		}
		if (in->button != (uint16_t)UI_POINTER_LEFT)
		{
			return false;
		}
		st->in_text = h.in_text;
		if ((in->mods & UI_MOD_SHIFT) != 0)
		{
			hex_move(ic, st, &g, h.offset >= st->anchor ? h.offset + 1u : h.offset, 0, true);
		}
		else
		{
			hex_move(ic, st, &g, h.offset, h.nibble, false);
		}
		st->selecting = 1;
		ui_input_capture(ic);
		return true;
	}
	case UI_IN_POINTER_MOVE:
		if (st->scroll.dragging != 0 && ui_scroller_input(ic, &st->scroll, g.bounds, in))
		{
			hex_scrolled(ic, st, &g, before);
			ui_ctx_dirty(c);
			return true;
		}
		if (st->selecting != 0 && hex_len(st) != 0)
		{
			/* the byte pressed stays selected whichever way the pointer goes */
			const uint64_t pressed = st->anchor > st->caret ? st->anchor - 1u : st->anchor;
			const hex_hit h = hex_hit_at(st, &g, in->at);
			const ld_rectf viewport = hex_viewport(c, &g);
			if (g.parent_scroll && (in->at.y < viewport.y || in->at.y >= viewport.y + viewport.height))
			{
				(void)hex_show(c, st, &g, h.offset);
			}
			else if (in->at.y < g.text.y)
			{
				(void)ui_scroller_by(&st->scroll, ui_pointf(0.0f, -g.rh));
			}
			else if (in->at.y >= g.text.y + g.text.height)
			{
				(void)ui_scroller_by(&st->scroll, ui_pointf(0.0f, g.rh));
			}
			if (h.offset > pressed)
			{
				st->anchor = pressed;
				st->caret = h.offset + 1u;
			}
			else if (h.offset < pressed)
			{
				st->anchor = pressed + 1u;
				st->caret = h.offset;
			}
			else
			{
				st->anchor = pressed;
				st->caret = pressed;
			}
			st->nibble = 0;
			ui_ctx_dirty(c);
			hex_scrolled(ic, st, &g, before);
			return true;
		}
		ui_input_cursor(ic, UI_CURSOR_TEXT);
		(void)ui_scroller_input(ic, &st->scroll, g.bounds, in);
		return true;
	case UI_IN_POINTER_UP:
		if (st->scroll.dragging != 0 && ui_scroller_input(ic, &st->scroll, g.bounds, in))
		{
			ui_ctx_dirty(c);
			return true;
		}
		if (in->button == (uint16_t)UI_POINTER_LEFT && st->selecting != 0)
		{
			st->selecting = 0;
			ui_input_release(ic);
			hex_emit_select(ic, st);
			return true;
		}
		return false;
	case UI_IN_CAPTURE_LOST:
		st->selecting = 0;
		if (ui_scroller_input(ic, &st->scroll, g.bounds, in))
		{
			ui_ctx_dirty(c);
		}
		return true;
	case UI_IN_FOCUS:
		st->blink = c->now;
		ui_ctx_dirty(c);
		return false;
	case UI_IN_KEY_DOWN: return hex_key(ic, st, &g, in);
	case UI_IN_TEXT: return hex_type(ic, st, &g, in->text);
	default: return false;
	}
}

static bool hex_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_hex_state* st = (ui_hex_state*)state;
	hex_geo g;
	(void)d;
	hex_geometry(c, st, st->control.bounds, true, &g);
	if (command == (uint32_t)UI_CMD_COPY)
	{
		return hex_len(st) != 0 && (!run || hex_copy(ic, st));
	}
	if (command == (uint32_t)UI_CMD_PASTE)
	{
		const uint64_t from = st->anchor != st->caret ? hex_sel_from(st) : st->caret;
		return hex_writable(st) && from < hex_len(st) && (!run || hex_paste(ic, st, &g));
	}
	if (command == (uint32_t)UI_CMD_SELECT_ALL)
	{
		if (run)
		{
			hex_select_all(ic, st);
		}
		return hex_len(st) != 0;
	}
	if (command == (uint32_t)UI_CMD_UNDO)
	{
		return hex_writable(st) && st->undo_at != 0 && (!run || hex_undo(ic, st, &g, false));
	}
	if (command == (uint32_t)UI_CMD_REDO)
	{
		return hex_writable(st) && st->undo_at < st->undo_count && (!run || hex_undo(ic, st, &g, true));
	}
	return false;
}

/* ---- Painting ------------------------------------------------------------------------------------------------- */

static void hex_light(draw_text_highlight* lights, size_t* n, uint32_t offset, uint32_t length, ui_color color)
{
	if (*n < (size_t)HEX_LIGHTS && length != 0)
	{
		lights[*n].offset = offset;
		lights[*n].length = length;
		lights[*n].colour = ui_color_draw(color);
		*n += 1;
	}
}

/* The bytes of row r written and still held by undo, tinted behind both their columns. */
static void hex_paint_written(ui_paint* p, const ui_hex_state* st, const hex_geo* g, uint64_t first, uint64_t end,
                              float x0, float y)
{
	const ui_theme* th = ui_paint_base(p)->theme;
	uint32_t k;
	for (k = 0; k < st->undo_at && k < st->undo_count; ++k)
	{
		const uint64_t offset = st->undo_offset[k];
		if (offset >= first && offset < end)
		{
			const uint32_t i = (uint32_t)(offset - first);
			ui_paint_rect(p, ui_rectf(x0 + (float)hex_col(g, i) * g->cw, y, 2.0f * g->cw, g->rh), th->changed);
			ui_paint_rect(p, ui_rectf(x0 + (float)hex_text_col(g, i) * g->cw, y, g->cw, g->rh), th->changed);
		}
	}
}

static void hex_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_hex_state* st = (ui_hex_state*)state;
	const ui_theme* th = c->theme;
	const bool focused = ui_ctx_focused(c) && ui_ctx_window_active(c);
	const uint64_t len = hex_len(st);
	const uint64_t from = hex_sel_from(st);
	const uint64_t to = hex_sel_to(st);
	uint8_t line[HEX_LINE];
	bool caret_on = false;
	hex_geo g;
	(void)d;
	hex_geometry(c, st, st->control.bounds, false, &g);
	const ld_rectf viewport = hex_viewport(c, &g);
	ui_paint_rect(p, g.parent_scroll ? viewport : g.bounds, th->code[TXT_STYLE_NORMAL_BKGND]);
	if (focused)
	{
		double next_blink = 0.0;
		caret_on = ui_ctrl_caret_blink(c, st->blink, &next_blink);
		if (next_blink > 0.0)
		{
			ui_paint_want(p, next_blink);
		}
	}
	if (g.rows != 0 && g.rh > 0.0f && g.font != 0 && g.columns <= (uint32_t)HEX_LINE && c->host != NULL &&
	    c->host->text != NULL && ui_paint_clip_push(p, viewport))
	{
		const float x0 = g.text.x + g.pad - (float)st->scroll.offset.x;
		const uint32_t bar = hex_bar(&g);
		const float caret_w = ui_maxf(1.0f, (float)th->metrics.caret);
		const uint64_t r0 = hex_visible_row(st, &g, viewport);
		const float y0 = g.text.y + (float)((double)r0 * (double)g.rh - (double)st->scroll.offset.y);
		for (uint64_t r = r0; r < g.rows; ++r)
		{
			const float y = y0 + (float)(r - r0) * g.rh;
			if (y >= viewport.y + viewport.height)
			{
				break;
			}
			const uint64_t first = r * g.row;
			const uint64_t end = first + g.row < len ? first + g.row : len;
			draw_text_highlight lights[HEX_LIGHTS];
			const draw_text_layout* layout = NULL;
			size_t n = 0;
			ui_paint_part(p, r + 1u, ui_rectf(g.text.x, y, g.text.width, g.rh));
			hex_format(st, &g, r, line);
			hex_paint_written(p, st, &g, first, end, x0, y);
			if (to > from && from < end && to > first)
			{
				const uint32_t a = (uint32_t)((from > first ? from : first) - first);
				const uint32_t z = (uint32_t)((to < end ? to : end) - first);
				const uint32_t hex_w = hex_col(&g, z - 1u) + 2u - hex_col(&g, a);
				const ui_color ground = focused ? th->code[TXT_STYLE_SEL_BKGND] : th->selection_inactive;
				ui_paint_rect(p, ui_rectf(x0 + (float)hex_col(&g, a) * g.cw, y, (float)hex_w * g.cw, g.rh), ground);
				ui_paint_rect(p, ui_rectf(x0 + (float)hex_text_col(&g, a) * g.cw, y, (float)(z - a) * g.cw, g.rh),
				              ground);
				if (focused)
				{
					hex_light(lights, &n, hex_col(&g, a), hex_w, th->code[TXT_STYLE_SEL_TEXT]);
					hex_light(lights, &n, hex_text_col(&g, a), z - a, th->code[TXT_STYLE_SEL_TEXT]);
				}
			}
			if (st->caret >= first && st->caret < end)
			{
				const uint32_t i = (uint32_t)(st->caret - first);
				const float hx = x0 + (float)hex_col(&g, i) * g.cw;
				const float tx = x0 + (float)hex_text_col(&g, i) * g.cw;
				if (!(to > from && st->caret >= from && st->caret < to))
				{
					ui_paint_rect(p, ui_rectf(hx, y, 2.0f * g.cw, g.rh), th->current_line);
					ui_paint_rect(p, ui_rectf(tx, y, g.cw, g.rh), th->current_line);
				}
				if (caret_on)
				{
					const float ux = st->in_text != 0 ? tx : hx + (float)st->nibble * g.cw;
					const float uh = ui_maxf(2.0f, 2.0f * caret_w);
					ui_paint_rect(p, ui_rectf(ux, y + g.rh - uh, g.cw, uh), th->caret);
				}
			}
			else if (caret_on && st->caret == len && end == len && end > first)
			{
				/* past the last byte: a bar after it */
				const uint32_t i = (uint32_t)(end - first) - 1u;
				const uint32_t col = st->in_text != 0 ? hex_text_col(&g, i) + 1u : hex_col(&g, i) + 2u;
				ui_paint_rect(p, ui_rectf(x0 + (float)col * g.cw, y, caret_w, g.rh), th->caret);
			}
			hex_light(lights, &n, 0, g.digits, th->code[TXT_STYLE_CODE_NUMBER]);
			hex_light(lights, &n, hex_col(&g, 0), bar - hex_col(&g, 0), th->code[TXT_STYLE_CODE_KEYWORD]);
			hex_light(lights, &n, bar, 1, th->code[TXT_STYLE_CODE_COMMENT]);
			hex_light(lights, &n, bar + 1u, g.row, th->code[TXT_STYLE_CODE_STRING]);
			hex_light(lights, &n, bar + 1u + g.row, 1, th->code[TXT_STYLE_CODE_COMMENT]);
			if (draw_text_layout_build(c->host->text, c->scratch, g.font, DRAW_TEXT_SINGLE_LINE,
			                           dd_string_make(line, g.columns), INT32_MAX, 0, &layout) == DD_OK &&
			    layout != NULL)
			{
				draw_highlight_view view;
				view.p = lights;
				view.len = n;
				ui_paint_layout(p, layout, ui_pointf(x0, y), th->code[TXT_STYLE_NORMAL_TEXT], view);
			}
		}
		ui_paint_clip_pop(p);
	}
	if (!g.parent_scroll)
	{
		ui_paint_part(p, UINT64_MAX - 1u, g.bounds);
		ui_scroller_paint(p, &st->scroll, g.bounds);
	}
}

/* ---- The kind ------------------------------------------------------------------------------------------------- */

static void hex_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_hex_state* st = (ui_hex_state*)state;
	(void)d;
	st->selecting = 0;
	st->undo_count = 0;
	st->undo_at = 0;
	st->blink = c->now;
}

static void hex_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	ui_hex_state* st = (ui_hex_state*)state;
	const float bar = (float)c->theme->metrics.scroll_bar;
	hex_geo g;
	float width;
	float height;
	(void)d;
	if ((st->control.flags & UI_SCROLL_CONTENT) != 0)
	{
		const float room = isfinite(avail.width) ? avail.width : INFINITY;
		hex_geometry(c, st, ui_rectf(0.0f, 0.0f, room, 0.0f), false, &g);
		width = 2.0f * g.pad + (float)g.columns * g.cw;
		*out = ui_sizef(ui_minf(width, room), (float)g.rows * g.rh);
		return;
	}
	hex_geometry(c, st, ui_rectf(0.0f, 0.0f, 0.0f, 0.0f), false, &g);
	width = 2.0f * g.pad + (float)g.columns * g.cw + bar;
	height = (float)(g.rows < 16u ? (g.rows != 0 ? g.rows : 1u) : 16u) * g.rh;
	*out = ui_sizef(isfinite(avail.width) ? ui_minf(width, avail.width) : width,
	                isfinite(avail.height) ? ui_minf(height, avail.height) : height);
}

static void hex_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	hex_geo g;
	(void)d;
	hex_geometry(ui_layout_base(l), (ui_hex_state*)state, bounds, true, &g);
}

/* The application wrote the caret or the anchor: held to the bytes. */
static void hex_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_hex_state* st = (ui_hex_state*)state;
	const uint64_t len = hex_len(st);
	(void)d;
	st->caret = st->caret > len ? len : st->caret;
	st->anchor = st->anchor > len ? len : st->anchor;
	st->nibble = (uint8_t)(st->nibble != 0 ? 1 : 0);
	st->in_text = (uint8_t)(st->in_text != 0 ? 1 : 0);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static dd_status hex_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_hex_state* st = (ui_hex_state*)state;
	(void)d;
	if (bound->kind == UI_BOUND_NONE)
	{
		memset(&st->bytes, 0, sizeof st->bytes);
	}
	else if (bound->kind == UI_BOUND_BYTES)
	{
		const ui_bytes* b = &bound->as.bytes;
		if ((b->bytes.p == NULL && b->bytes.len != 0) || b->row > (uint32_t)HEX_ROW_MAX ||
		    (b->flags & ~(uint32_t)UI_BYTES_WRITABLE) != 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		/* a new generation is the same bytes changed - an emulator's memory - and undo lets go of them; other bytes
		   start again at the top */
		if (st->bytes.bytes.p != b->bytes.p || st->bytes.bytes.len != b->bytes.len ||
		    st->bytes.generation != b->generation || st->bytes.base != b->base)
		{
			st->undo_count = 0;
			st->undo_at = 0;
		}
		if (st->bytes.bytes.p != b->bytes.p)
		{
			st->scroll.offset = (ui_scroll_point){0.0, 0.0};
			st->caret = 0;
			st->anchor = 0;
			st->nibble = 0;
		}
		st->bytes = *b;
	}
	else
	{
		return DD_INVALID_ARGUMENT;
	}
	{
		const uint64_t len = hex_len(st);
		st->caret = st->caret > len ? len : st->caret;
		st->anchor = st->anchor > len ? len : st->anchor;
	}
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
	return DD_OK;
}

/* The bytes changed in place - an emulator's memory as it runs: drawn again. */
static void hex_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	(void)d;
	(void)state;
	(void)key;
	ui_ctx_dirty(c);
}

/* key: an offset + 1; 0, the caret's. */
static void hex_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_hex_state* st = (ui_hex_state*)state;
	const uint64_t len = hex_len(st);
	hex_geo g;
	(void)d;
	hex_geometry(c, st, st->control.bounds, true, &g);
	if (len != 0)
	{
		const uint64_t offset = key != 0 ? key - 1u : st->caret;
		if (hex_show(c, st, &g, offset < len ? offset : len - 1u))
		{
			ui_ctx_dirty(c);
		}
	}
}

/* The rows that show as the snapshot's text, as they are drawn. */
static void hex_snapshot(ui_snapshot_ctx* s, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(s);
	ui_hex_state* st = (ui_hex_state*)state;
	hex_geo g;
	uint64_t r;
	uint32_t rows = 0;
	ld_string_buf text;
	uint8_t line[HEX_LINE];
	(void)d;
	hex_geometry(c, st, st->control.bounds, false, &g);
	const ld_rectf viewport = hex_viewport(c, &g);
	text = ld_string_buf_make(dd_arena_bytes(c->scratch, (size_t)HEX_SNAPSHOT_ROWS * ((size_t)g.columns + 1u)));
	if (g.columns <= (uint32_t)HEX_LINE)
	{
		const uint64_t r0 = hex_visible_row(st, &g, viewport);
		const float y0 = g.text.y + (float)((double)r0 * (double)g.rh - (double)st->scroll.offset.y);
		for (r = r0; viewport.height > 0.0f && r < g.rows && rows < (uint32_t)HEX_SNAPSHOT_ROWS; ++r, ++rows)
		{
			const float y = y0 + (float)(r - r0) * g.rh;
			if (y >= viewport.y + viewport.height)
			{
				break;
			}
			hex_format(st, &g, r, line);
			if (rows != 0)
			{
				ld_string_buf_add(&text, dd_string_cstr("\n"));
			}
			ld_string_buf_add(&text, dd_string_make(line, g.columns));
		}
	}
	node->text = ld_string_buf_text(&text);
	node->value = (double)st->caret;
	node->min = 0.0;
	node->max = (double)hex_len(st);
	node->state |= (uint64_t)UI_STATE_MULTILINE;
	node->actions |= (uint64_t)(UI_CAN_FOCUS | UI_CAN_SCROLL | UI_CAN_SELECT);
	if (hex_writable(st))
	{
		node->actions |= (uint64_t)(UI_CAN_SET_TEXT | UI_CAN_SET_VALUE);
	}
	else
	{
		node->state |= (uint64_t)UI_STATE_READ_ONLY;
	}
	if (!g.parent_scroll && (float)g.rows * g.rh > g.text.height)
	{
		node->state |= (uint64_t)UI_STATE_SCROLLABLE;
	}
}

static dd_status hex_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_hex_state* st = (ui_hex_state*)state;
	const uint64_t len = hex_len(st);
	hex_geo g;
	hex_geometry(c, st, st->control.bounds, true, &g);
	switch (action->kind)
	{
	case UI_DO_FOCUS: ui_input_focus(ic); return DD_OK;
	case UI_DO_SCROLL:
		if (action->key != 0)
		{
			if (action->key > len)
			{
				return DD_NOT_FOUND;
			}
			hex_reveal(c, d, st, action->key);
		}
		else if (g.parent_scroll)
		{
			return DD_UNSUPPORTED;
		}
		else if (ui_scroller_by(&st->scroll, action->delta))
		{
			ui_ctx_dirty(c);
		}
		(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, hex_top_row(st, &g) + 1u);
		return DD_OK;
	case UI_DO_SELECT:
	{
		const uint64_t offset = action->key != 0 ? action->key - 1u : st->caret;
		if (!isfinite(action->number))
		{
			return DD_INVALID_ARGUMENT;
		}
		if (len == 0 || action->key > len || offset >= len || (action->key == 0 && action->number <= 0.0))
		{
			return DD_NOT_FOUND;
		}
		if (action->number > 0.0)
		{
			const double room = (double)(len - offset);
			const uint64_t count = action->number < room ? (uint64_t)action->number : len - offset;
			st->anchor = offset;
			hex_move(ic, st, &g, offset + count, 0, true);
		}
		else
		{
			hex_move(ic, st, &g, offset, 0, action->extend != 0);
		}
		return DD_OK;
	}
	case UI_DO_SET_TEXT:
	{
		const dd_slice_u8 out = dd_arena_bytes(c->scratch, action->text.len / 2u + 1u);
		size_t count = 0;
		dd_view_u8 bytes;
		if (!hex_writable(st))
		{
			return DD_ACCESS_DENIED;
		}
		if (out.p == NULL)
		{
			return DD_NO_MEMORY;
		}
		if (!hex_parse(action->text, out, &count) || count == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		bytes.p = out.p;
		bytes.len = count;
		return hex_put(ic, st, &g, bytes) ? DD_OK : DD_INVALID_ARGUMENT;
	}
	case UI_DO_SET_VALUE:
		if (!hex_writable(st))
		{
			return DD_ACCESS_DENIED;
		}
		if (st->caret >= len || !(action->number >= 0.0 && action->number <= 255.0))
		{
			return DD_INVALID_ARGUMENT;
		}
		hex_write(ic, st, st->caret, (uint8_t)action->number, false);
		return DD_OK;
	default: return DD_UNSUPPORTED;
	}
}

static const ui_kind_ops hex_ops = {
	.kind = (uint32_t)UI_HEX,
	.state_size = (uint32_t)sizeof(ui_hex_state),
	.state_align = (uint32_t)_Alignof(ui_hex_state),
	.flags = (uint32_t)(UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_WHEEL | UI_KIND_BINDS | UI_KIND_TEXT_INPUT),
	.role = (uint32_t)UI_ROLE_DOCUMENT,
	.init = hex_init,
	.update = hex_update,
	.measure = hex_measure,
	.arrange = hex_arrange,
	.paint = hex_paint,
	.input = hex_input,
	.command = hex_command,
	.bind = hex_bind,
	.changed = hex_changed,
	.reveal = hex_reveal,
	.snapshot = hex_snapshot,
	.act = hex_act,
};

const ui_kind_ops* ui_ops_hex(void)
{
	return &hex_ops;
}

// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: editing a line of text - or, with UI_LINE_MULTILINE, lines - in a buffer of the block: the caret and the
// selection, moving by characters, words and lines, typing, deleting, the IME's composition, the clipboard, undo and
// redo kept as steps in a second buffer, the pointer's presses and drags, and drawing the text with its selection and
// a caret that blinks.

#include "core.h"

/* An undo step in the undo buffer: its head, the bytes it removed, the bytes it inserted, and its size again at its end
   so that steps can be walked back. */
enum
{
	STEP_HEAD = 20,
	STEP_TAIL = 4,
	STEP_MERGE = 32 /* typing merges into one step up to this many bytes */
};

typedef struct step
{
	uint32_t at;
	uint32_t removed;
	uint32_t inserted;
	uint32_t caret;
	uint32_t anchor;
} step;

static uint32_t get_u32(const uint8_t* p)
{
	uint32_t v;
	memcpy(&v, p, sizeof v);
	return v;
}

static void put_u32(uint8_t* p, uint32_t v)
{
	memcpy(p, &v, sizeof v);
}

static step read_step(const uint8_t* p)
{
	step s;
	s.at = get_u32(p);
	s.removed = get_u32(p + 4);
	s.inserted = get_u32(p + 8);
	s.caret = get_u32(p + 12);
	s.anchor = get_u32(p + 16);
	return s;
}

static bool step_size_checked(const step* s, uint32_t* out)
{
	uint64_t total = (uint64_t)STEP_HEAD + (uint64_t)s->removed + (uint64_t)s->inserted + (uint64_t)STEP_TAIL;
	if (total > (uint64_t)UINT32_MAX)
	{
		return false;
	}
	*out = (uint32_t)total;
	return true;
}

static uint32_t step_size(const step* s)
{
	return STEP_HEAD + s->removed + s->inserted + STEP_TAIL;
}

/* ---- The text ------------------------------------------------------------------------------------------------- */

dd_string ui_line_text(const ui_line* line, dd_slice_u8 buffer)
{
	size_t n = line->len < buffer.len ? line->len : buffer.len;
	return dd_string_make(buffer.p, n);
}

static uint32_t capacity_of(dd_slice_u8 buffer)
{
	return buffer.len > 0 ? (uint32_t)(buffer.len - 1) : 0;
}

void ui_line_reset(ui_line* line, dd_slice_u8 buffer)
{
	const uint8_t* zero = buffer.len != 0 ? (const uint8_t*)memchr(buffer.p, 0, buffer.len) : NULL;
	uint32_t len = zero != NULL ? (uint32_t)(zero - buffer.p) : capacity_of(buffer);
	uint32_t revision = line->revision + 1;
	memset(line, 0, sizeof *line);
	if (len > capacity_of(buffer))
	{
		len = capacity_of(buffer);
	}
	while (len > 0 && len < buffer.len && (buffer.p[len] & 0xC0u) == 0x80u)
	{
		len -= 1;
	}
	if (buffer.len != 0)
	{
		buffer.p[len] = 0;
	}
	line->len = len;
	line->caret = len;
	line->anchor = len;
	line->revision = revision;
	line->preferred_x = -1.0f;
}

static uint32_t char_prev(dd_string s, uint32_t pos)
{
	return pos == 0 ? 0 : (uint32_t)txt_utf8_prev(s, pos);
}

static uint32_t char_next(dd_string s, uint32_t pos)
{
	return pos >= s.len ? (uint32_t)s.len : (uint32_t)txt_utf8_next(s, pos);
}

static bool is_word(uint8_t b)
{
	return (b >= '0' && b <= '9') || (b >= 'A' && b <= 'Z') || (b >= 'a' && b <= 'z') || b == '_' || b >= 0x80;
}

static uint32_t word_left(dd_string s, uint32_t pos)
{
	while (pos > 0 && !is_word(s.p[pos - 1]))
	{
		pos = char_prev(s, pos);
	}
	while (pos > 0 && is_word(s.p[pos - 1]))
	{
		pos = char_prev(s, pos);
	}
	return pos;
}

static uint32_t word_right(dd_string s, uint32_t pos)
{
	while (pos < s.len && is_word(s.p[pos]))
	{
		pos = char_next(s, pos);
	}
	while (pos < s.len && !is_word(s.p[pos]))
	{
		pos = char_next(s, pos);
	}
	return pos;
}

static uint32_t logical_start(dd_string s, uint32_t pos)
{
	while (pos > 0 && s.p[pos - 1] != '\n')
	{
		pos -= 1;
	}
	return pos;
}

static uint32_t logical_end(dd_string s, uint32_t pos)
{
	while (pos < s.len && s.p[pos] != '\n')
	{
		pos += 1;
	}
	return pos;
}

/* ---- History -------------------------------------------------------------------------------------------------- */

static void drop_oldest(ui_line* line, dd_slice_u8 undo)
{
	step s;
	uint32_t size = 0;
	if (line->undo_len < STEP_HEAD + STEP_TAIL || line->undo_len > undo.len)
	{
		line->undo_len = 0;
		line->undo_at = 0;
		return;
	}
	s = read_step(undo.p);
	if (!step_size_checked(&s, &size) || size < STEP_HEAD + STEP_TAIL || size > line->undo_len)
	{
		line->undo_len = 0;
		line->undo_at = 0;
		return;
	}
	memmove(undo.p, undo.p + size, line->undo_len - size);
	line->undo_len -= size;
	line->undo_at = line->undo_at > size ? line->undo_at - size : 0;
}

/* Whether the step before the history's place is typing that ends where at begins, and one more character may join
   it. */
static bool merges(const ui_line* line, dd_slice_u8 undo, uint32_t at, dd_string removed, dd_string inserted)
{
	step last;
	uint32_t size;
	uint32_t expected = 0;
	if (removed.len != 0 || inserted.len == 0 || inserted.len > 4 || line->undo_at != line->undo_len ||
	    line->undo_at < STEP_HEAD + STEP_TAIL || line->undo_at > undo.len || inserted.p[0] == ' ' ||
	    inserted.p[0] == '\n')
	{
		return false;
	}
	size = get_u32(undo.p + line->undo_at - STEP_TAIL);
	if (size > line->undo_at || size < STEP_HEAD + STEP_TAIL)
	{
		return false;
	}
	last = read_step(undo.p + line->undo_at - size);
	if (!step_size_checked(&last, &expected) || expected != size)
	{
		return false;
	}
	return last.removed == 0 && last.at + last.inserted == at && last.inserted + inserted.len <= STEP_MERGE &&
	       line->undo_at + inserted.len <= undo.len;
}

static void record(ui_line* line, dd_slice_u8 undo, uint32_t at, dd_string removed, dd_string inserted)
{
	uint64_t total = (uint64_t)STEP_HEAD + (uint64_t)removed.len + (uint64_t)inserted.len + (uint64_t)STEP_TAIL;
	uint32_t size;
	uint8_t* p;
	if (undo.p == NULL || undo.len == 0)
	{
		return;
	}
	if (merges(line, undo, at, removed, inserted))
	{
		uint32_t old_size = get_u32(undo.p + line->undo_at - STEP_TAIL);
		uint8_t* head = undo.p + line->undo_at - old_size;
		step last = read_step(head);
		uint8_t* tail = undo.p + line->undo_at - STEP_TAIL;
		memcpy(tail, inserted.p, inserted.len);
		last.inserted += (uint32_t)inserted.len;
		put_u32(head + 8, last.inserted);
		put_u32(tail + inserted.len, step_size(&last));
		line->undo_at += (uint32_t)inserted.len;
		line->undo_len = line->undo_at;
		return;
	}
	line->undo_len = line->undo_at;
	if (total > (uint64_t)UINT32_MAX || total > (uint64_t)undo.len)
	{
		line->undo_len = 0;
		line->undo_at = 0;
		return;
	}
	size = (uint32_t)total;
	while (line->undo_len + size > undo.len && line->undo_len != 0)
	{
		drop_oldest(line, undo);
	}
	p = undo.p + line->undo_len;
	put_u32(p, at);
	put_u32(p + 4, (uint32_t)removed.len);
	put_u32(p + 8, (uint32_t)inserted.len);
	put_u32(p + 12, line->caret);
	put_u32(p + 16, line->anchor);
	if (removed.len != 0)
	{
		memcpy(p + STEP_HEAD, removed.p, removed.len);
	}
	if (inserted.len != 0)
	{
		memcpy(p + STEP_HEAD + removed.len, inserted.p, inserted.len);
	}
	put_u32(p + size - STEP_TAIL, size);
	line->undo_len += size;
	line->undo_at = line->undo_len;
}

/* ---- Changing the text ---------------------------------------------------------------------------------------- */

/* Replaces bytes [from, to) of the text with text, cut to the buffer at a character's boundary: as a step of the
   history where undo is given. UI_LINE_* of what it did. */
static uint32_t replace(ui_ctx* c, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, uint32_t from, uint32_t to,
                        dd_string text, bool history)
{
	uint32_t cap = capacity_of(buffer);
	uint32_t len = line->len < cap ? line->len : cap;
	uint32_t room;
	size_t n;
	if (from > to)
	{
		uint32_t t = from;
		from = to;
		to = t;
	}
	if (to > len)
	{
		to = len;
	}
	if (from > to)
	{
		from = to;
	}
	room = cap - (len - (to - from));
	n = text.len < room ? text.len : room;
	while (n > 0 && n < text.len && (text.p[n] & 0xC0u) == 0x80u)
	{
		n -= 1;
	}
	if (from == to && n == 0)
	{
		return 0;
	}
	if (history)
	{
		record(line, undo, from, dd_string_make(buffer.p + from, to - from), dd_string_make(text.p, n));
	}
	memmove(buffer.p + from + n, buffer.p + to, len - to);
	if (n != 0)
	{
		memcpy(buffer.p + from, text.p, n);
	}
	line->len = len - (to - from) + (uint32_t)n;
	buffer.p[line->len] = 0;
	line->caret = from + (uint32_t)n;
	line->anchor = line->caret;
	line->modified = 1;
	line->revision += 1;
	line->blink = c->now;
	line->preferred_x = -1.0f;
	return UI_LINE_CHANGED | UI_LINE_MOVED;
}

void ui_line_set(ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, dd_string text)
{
	ui_ctx c;
	memset(&c, 0, sizeof c);
	if (line->len > capacity_of(buffer))
	{
		ui_line_reset(line, buffer);
	}
	line->compose_len = 0;
	(void)replace(&c, line, buffer, undo, 0, line->len, text, true);
}

/* What typed text may put in: no control characters, but a new line and a tab where there are lines; digits and what
   a number is written with where it is numeric. Into scratch. */
static dd_string filter(ui_ctx* c, dd_string text, uint32_t flags)
{
	uint8_t* out;
	size_t i;
	size_t n = 0;
	if (text.len == 0 || c->scratch == NULL)
	{
		return text;
	}
	out = (uint8_t*)dd_arena_alloc(c->scratch, text.len, 1);
	if (out == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	for (i = 0; i < text.len; ++i)
	{
		uint8_t b = text.p[i];
		if (b == '\r')
		{
			continue;
		}
		if (b == '\n' || b == '\t')
		{
			if ((flags & UI_LINE_MULTILINE) != 0)
			{
				out[n++] = b;
			}
			else if (b == '\t' || n == 0 || out[n - 1] != ' ')
			{
				out[n++] = ' ';
			}
			continue;
		}
		if (b < 0x20 || b == 0x7F)
		{
			continue;
		}
		if ((flags & UI_LINE_NUMERIC) != 0 &&
		    !((b >= '0' && b <= '9') || b == '-' || b == '+' || b == '.' || b == ',' || b == 'e' || b == 'E'))
		{
			continue;
		}
		out[n++] = b;
	}
	return dd_string_make(out, n);
}

static uint32_t sel_from(const ui_line* l)
{
	return l->caret < l->anchor ? l->caret : l->anchor;
}

static uint32_t sel_to(const ui_line* l)
{
	return l->caret < l->anchor ? l->anchor : l->caret;
}

static uint32_t insert(ui_ctx* c, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, dd_string text)
{
	uint32_t did = 0;
	if (line->compose_len != 0)
	{
		/* The composition was never part of the history: it goes, and the committed text comes as a step. */
		(void)replace(c, line, buffer, undo, line->compose, line->compose + line->compose_len, dd_string_make(NULL, 0),
		              false);
		line->compose_len = 0;
		did = UI_LINE_CHANGED;
	}
	return did | replace(c, line, buffer, undo, sel_from(line), sel_to(line), text, true);
}

static void copy_selection(ui_input_ctx* ic, const ui_line* line, dd_slice_u8 buffer, uint32_t flags)
{
	dd_string text = ui_line_text(line, buffer);
	if ((flags & UI_LINE_PASSWORD) != 0 || line->caret == line->anchor)
	{
		return;
	}
	ui_input_clipboard_set(ic, dd_string_make(text.p + sel_from(line), sel_to(line) - sel_from(line)));
}

static uint32_t undo_step(ui_ctx* c, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo)
{
	uint32_t size;
	uint32_t expected = 0;
	step s;
	if (line->undo_at < STEP_HEAD + STEP_TAIL || undo.p == NULL || line->undo_at > undo.len)
	{
		return 0;
	}
	size = get_u32(undo.p + line->undo_at - STEP_TAIL);
	if (size < STEP_HEAD + STEP_TAIL || size > line->undo_at)
	{
		line->undo_at = 0;
		line->undo_len = 0;
		return 0;
	}
	s = read_step(undo.p + line->undo_at - size);
	if (!step_size_checked(&s, &expected) || expected != size)
	{
		line->undo_at = 0;
		line->undo_len = 0;
		return 0;
	}
	(void)replace(c, line, buffer, undo, s.at, s.at + s.inserted,
	              dd_string_make(undo.p + line->undo_at - size + STEP_HEAD, s.removed), false);
	line->caret = s.caret <= line->len ? s.caret : line->len;
	line->anchor = s.anchor <= line->len ? s.anchor : line->len;
	line->undo_at -= size;
	return UI_LINE_CHANGED | UI_LINE_MOVED;
}

static uint32_t redo_step(ui_ctx* c, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo)
{
	step s;
	uint32_t size = 0;
	if (line->undo_at >= line->undo_len || undo.p == NULL || line->undo_len > undo.len ||
	    line->undo_len - line->undo_at < STEP_HEAD + STEP_TAIL)
	{
		return 0;
	}
	s = read_step(undo.p + line->undo_at);
	if (!step_size_checked(&s, &size) || size < STEP_HEAD + STEP_TAIL || size > line->undo_len - line->undo_at)
	{
		line->undo_len = line->undo_at;
		return 0;
	}
	(void)replace(c, line, buffer, undo, s.at, s.at + s.removed,
	              dd_string_make(undo.p + line->undo_at + STEP_HEAD + s.removed, s.inserted), false);
	line->undo_at += size;
	return UI_LINE_CHANGED | UI_LINE_MOVED;
}

/* ---- Laying the text out -------------------------------------------------------------------------------------- */

dd_string ui_password_dots(dd_string text, dd_slice_u8 room)
{
	if (text.len == 0 || room.p == NULL || room.len < 3u)
	{
		return dd_string_make(NULL, 0);
	}
	const size_t max_chars = room.len / 3u;
	size_t count = txt_utf8_count(text);
	if (count > max_chars)
	{
		count = max_chars;
	}
	for (size_t i = 0; i < count; ++i)
	{
		room.p[i * 3u] = 0xE2u;
		room.p[i * 3u + 1u] = 0x80u;
		room.p[i * 3u + 2u] = 0xA2u;
	}
	return dd_string_make(room.p, count * 3u);
}

/* The text as shown: a dot for each character of a password. Into scratch. */
static dd_string shown_text(ui_ctx* c, dd_string text, uint32_t flags)
{
	size_t count;
	uint8_t* out;
	if ((flags & UI_LINE_PASSWORD) == 0 || text.len == 0 || c->scratch == NULL)
	{
		return text;
	}
	count = txt_utf8_count(text);
	out = (uint8_t*)dd_arena_alloc(c->scratch, count * 3u, 1);
	if (out == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	return ui_password_dots(text, dd_slice_u8_make(out, count * 3u));
}

static uint32_t to_shown(dd_string text, uint32_t offset, uint32_t flags)
{
	if ((flags & UI_LINE_PASSWORD) == 0)
	{
		return offset;
	}
	return (uint32_t)txt_utf8_count(dd_string_make(text.p, offset < text.len ? offset : text.len)) * 3u;
}

static uint32_t from_shown(dd_string text, uint32_t shown, uint32_t flags)
{
	uint32_t n;
	uint32_t pos = 0;
	if ((flags & UI_LINE_PASSWORD) == 0)
	{
		return shown <= text.len ? shown : (uint32_t)text.len;
	}
	for (n = shown / 3; n > 0 && pos < text.len; --n)
	{
		pos = char_next(text, pos);
	}
	return pos;
}

typedef struct line_place
{
	const draw_text_layout* layout;
	dd_string text;
	dd_string shown;
	ld_pointf origin; /* where the layout lies, in dips */
	float line;       /* a line's height, in dips */
} line_place;

/* The text laid out in box as it is drawn: a single line scrolled and centred, lines from the box's top. */
static void place_text(ui_ctx* c, const ui_line* line, dd_slice_u8 buffer, ld_rectf box, ui_face face, uint32_t flags,
                       line_place* out)
{
	bool multi = (flags & UI_LINE_MULTILINE) != 0;
	out->text = ui_line_text(line, buffer);
	out->shown = shown_text(c, out->text, flags);
	out->line = ui_text_line_height(c, face);
	out->layout = out->shown.len != 0
	                  ? ui_text_layout(c, face, out->shown, multi ? box.width : 0.0f, 0.0f, UI_JUSTIFY_START, multi)
	                  : NULL;
	if (multi)
	{
		out->origin = ui_pointf(box.x, box.y);
	}
	else
	{
		out->origin = ui_pointf(box.x - line->scroll, box.y + (box.height - out->line) * 0.5f);
	}
}

/* The caret of offset in dips from the layout's origin: its x, its line's top and height. */
static void caret_at(const ui_ctx* c, const line_place* lp, uint32_t offset, uint32_t flags, float* x, float* top,
                     float* height)
{
	float s = c->scale > 0.0f ? c->scale : 1.0f;
	float px = 0.0f;
	float pt = 0.0f;
	float ph = lp->line * s;
	if (lp->layout != NULL && ui_text_caret(lp->layout, to_shown(lp->text, offset, flags), &px, &pt, &ph))
	{
		*x = px / s;
		*top = pt / s;
		*height = ph / s;
		return;
	}
	if (lp->layout != NULL && lp->layout->lines.len != 0)
	{
		/* One past the last line's end: the end of the text. */
		const draw_line* last = &lp->layout->lines.p[lp->layout->lines.len - 1];
		*x = last->width / s;
		*top = last->top / s;
		*height = last->height / s;
		return;
	}
	*x = 0.0f;
	*top = 0.0f;
	*height = lp->line;
}

static uint32_t hit_at(const ui_ctx* c, const line_place* lp, ld_pointf at, uint32_t flags)
{
	float s = c->scale > 0.0f ? c->scale : 1.0f;
	if (lp->layout == NULL)
	{
		return 0;
	}
	return from_shown(lp->text,
	                  ui_text_hit(lp->layout, ui_pointf((at.x - lp->origin.x) * s, (at.y - lp->origin.y) * s)), flags);
}

/* The offset a line up or down from the caret, at the x it keeps. */
static uint32_t vertical(ui_ctx* c, ui_line* line, const line_place* lp, uint32_t flags, int32_t dir)
{
	float x;
	float top;
	float height;
	caret_at(c, lp, line->caret, flags, &x, &top, &height);
	if (line->preferred_x < 0.0f)
	{
		line->preferred_x = x;
	}
	if (dir < 0 && top <= 0.5f)
	{
		return 0;
	}
	if (dir > 0 && lp->layout != NULL && lp->layout->lines.len != 0)
	{
		const draw_line* last = &lp->layout->lines.p[lp->layout->lines.len - 1];
		float s = c->scale > 0.0f ? c->scale : 1.0f;
		if (top + height >= (last->top + last->height) / s - 0.5f)
		{
			return line->len;
		}
	}
	return hit_at(c, lp,
	              ui_pointf(lp->origin.x + line->preferred_x,
	                        lp->origin.y + top + (dir < 0 ? -height * 0.5f : height * 1.5f)),
	              flags);
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

static uint32_t move_to(ui_ctx* c, ui_line* line, uint32_t to, bool extend)
{
	uint32_t old_caret = line->caret;
	uint32_t old_anchor = line->anchor;
	line->caret = to;
	if (!extend)
	{
		line->anchor = to;
	}
	line->blink = c->now;
	return old_caret != line->caret || old_anchor != line->anchor ? (UI_LINE_TAKEN | UI_LINE_MOVED) : UI_LINE_TAKEN;
}

static uint32_t delete_range(ui_ctx* c, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, uint32_t from, uint32_t to)
{
	return UI_LINE_TAKEN | replace(c, line, buffer, undo, from, to, dd_string_make(NULL, 0), true);
}

static uint32_t paste(ui_input_ctx* ic, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, uint32_t flags)
{
	ui_ctx* c = ui_input_base(ic);
	dd_string text = filter(c, ui_input_clipboard(ic), flags);
	if (text.len == 0)
	{
		return UI_LINE_TAKEN;
	}
	return UI_LINE_TAKEN | insert(c, line, buffer, undo, text);
}

static uint32_t key_input(ui_input_ctx* ic, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, ld_rectf box,
                          ui_face face, uint32_t flags, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	dd_string text = ui_line_text(line, buffer);
	bool shift = (in->mods & UI_MOD_SHIFT) != 0;
	bool ctrl = (in->mods & (UI_MOD_CTRL | UI_MOD_META)) != 0;
	bool alt = (in->mods & UI_MOD_ALT) != 0 && (in->mods & UI_MOD_ALTGR) == 0;
	bool ro = (flags & UI_LINE_READ_ONLY) != 0;
	bool multi = (flags & UI_LINE_MULTILINE) != 0;
	bool has_sel = line->caret != line->anchor;
	uint32_t to;
	if (alt)
	{
		return 0;
	}
	switch (in->key)
	{
	case UI_KEY_LEFT:
		line->preferred_x = -1.0f;
		if (!shift && has_sel && !ctrl)
		{
			return move_to(c, line, sel_from(line), false);
		}
		to = ctrl ? word_left(text, line->caret) : char_prev(text, line->caret);
		return move_to(c, line, to, shift);
	case UI_KEY_RIGHT:
		line->preferred_x = -1.0f;
		if (!shift && has_sel && !ctrl)
		{
			return move_to(c, line, sel_to(line), false);
		}
		to = ctrl ? word_right(text, line->caret) : char_next(text, line->caret);
		return move_to(c, line, to, shift);
	case UI_KEY_HOME:
		line->preferred_x = -1.0f;
		return move_to(c, line, ctrl || !multi ? 0 : logical_start(text, line->caret), shift);
	case UI_KEY_END:
		line->preferred_x = -1.0f;
		return move_to(c, line, ctrl || !multi ? line->len : logical_end(text, line->caret), shift);
	case UI_KEY_UP:
	case UI_KEY_DOWN:
	{
		line_place lp;
		float keep;
		uint32_t got;
		if (!multi || ctrl)
		{
			return 0;
		}
		place_text(c, line, buffer, box, face, flags, &lp);
		got = vertical(c, line, &lp, flags, in->key == UI_KEY_UP ? -1 : 1);
		keep = line->preferred_x;
		got = move_to(c, line, got, shift);
		line->preferred_x = keep;
		return got;
	}
	case UI_KEY_BACKSPACE:
		if (ro)
		{
			return UI_LINE_TAKEN;
		}
		if (has_sel)
		{
			return delete_range(c, line, buffer, undo, sel_from(line), sel_to(line));
		}
		to = ctrl ? word_left(text, line->caret) : char_prev(text, line->caret);
		return delete_range(c, line, buffer, undo, to, line->caret);
	case UI_KEY_DELETE:
		if (shift && !ctrl)
		{
			/* Shift+Delete cuts. */
			if (!ro && has_sel && (flags & UI_LINE_PASSWORD) == 0)
			{
				copy_selection(ic, line, buffer, flags);
				return delete_range(c, line, buffer, undo, sel_from(line), sel_to(line));
			}
			return UI_LINE_TAKEN;
		}
		if (ro)
		{
			return UI_LINE_TAKEN;
		}
		if (has_sel)
		{
			return delete_range(c, line, buffer, undo, sel_from(line), sel_to(line));
		}
		to = ctrl ? word_right(text, line->caret) : char_next(text, line->caret);
		return delete_range(c, line, buffer, undo, line->caret, to);
	case UI_KEY_INSERT:
		if (ctrl && !shift)
		{
			copy_selection(ic, line, buffer, flags);
			return UI_LINE_TAKEN;
		}
		if (shift && !ctrl && !ro)
		{
			return paste(ic, line, buffer, undo, flags);
		}
		return 0;
	case UI_KEY_ENTER:
		if (multi && !ctrl)
		{
			if (ro)
			{
				return UI_LINE_TAKEN;
			}
			return UI_LINE_TAKEN | insert(c, line, buffer, undo, dd_string_cstr("\n"));
		}
		return UI_LINE_TAKEN | UI_LINE_COMMIT;
	case UI_KEY_ESCAPE:
		if (line->compose_len != 0)
		{
			(void)replace(c, line, buffer, undo, line->compose, line->compose + line->compose_len,
			              dd_string_make(NULL, 0), false);
			line->compose_len = 0;
			return UI_LINE_TAKEN | UI_LINE_CHANGED;
		}
		return UI_LINE_TAKEN | UI_LINE_CANCEL;
	default: break;
	}
	if (!ctrl)
	{
		return 0;
	}
	switch (in->key)
	{
	case 'A':
		line->anchor = 0;
		line->caret = line->len;
		line->blink = c->now;
		return UI_LINE_TAKEN | UI_LINE_MOVED;
	case 'C': copy_selection(ic, line, buffer, flags); return UI_LINE_TAKEN;
	case 'X':
		if (ro || !has_sel || (flags & UI_LINE_PASSWORD) != 0)
		{
			return UI_LINE_TAKEN;
		}
		copy_selection(ic, line, buffer, flags);
		return delete_range(c, line, buffer, undo, sel_from(line), sel_to(line));
	case 'V': return ro ? UI_LINE_TAKEN : paste(ic, line, buffer, undo, flags);
	case 'Z':
		if (ro)
		{
			return UI_LINE_TAKEN;
		}
		return UI_LINE_TAKEN | (shift ? redo_step(c, line, buffer, undo) : undo_step(c, line, buffer, undo));
	case 'Y': return ro ? UI_LINE_TAKEN : UI_LINE_TAKEN | redo_step(c, line, buffer, undo);
	default: return 0;
	}
}

uint32_t ui_line_input(ui_input_ctx* ic, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, ld_rectf box,
                       ui_face face, uint32_t flags, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	uint32_t did = 0;
	if (buffer.p == NULL || buffer.len == 0)
	{
		return 0;
	}
	if (line->len > capacity_of(buffer))
	{
		ui_line_reset(line, buffer);
	}
	switch (in->kind)
	{
	case UI_IN_KEY_DOWN: did = key_input(ic, line, buffer, undo, box, face, flags, in); break;
	case UI_IN_TEXT:
		if ((flags & UI_LINE_READ_ONLY) != 0)
		{
			did = UI_LINE_TAKEN;
			break;
		}
		did = UI_LINE_TAKEN | insert(c, line, buffer, undo, filter(c, in->text, flags));
		break;
	case UI_IN_COMPOSE:
	{
		dd_string text = filter(c, in->text, flags & ~(uint32_t)UI_LINE_NUMERIC);
		uint32_t start;
		if ((flags & UI_LINE_READ_ONLY) != 0)
		{
			did = UI_LINE_TAKEN;
			break;
		}
		if (line->compose_len == 0)
		{
			if (text.len == 0)
			{
				break;
			}
			if (line->caret != line->anchor)
			{
				(void)replace(c, line, buffer, undo, sel_from(line), sel_to(line), dd_string_make(NULL, 0), true);
			}
			line->compose = line->caret;
		}
		start = line->compose;
		(void)replace(c, line, buffer, undo, start, start + line->compose_len, text, false);
		line->compose = start;
		line->compose_len = line->caret - start;
		{
			uint32_t caret_off = line->compose_len;
			if (in->value > 0 && in->value < (int64_t)line->compose_len)
			{
				caret_off = (uint32_t)in->value;
				while (caret_off > 0 && (buffer.p[start + caret_off] & 0xC0u) == 0x80u)
				{
					caret_off -= 1;
				}
			}
			line->caret = start + caret_off;
		}
		line->anchor = line->caret;
		did = UI_LINE_TAKEN | UI_LINE_CHANGED | UI_LINE_MOVED;
		break;
	}
	case UI_IN_POINTER_DOWN:
	{
		line_place lp;
		uint32_t at;
		if (in->button != UI_POINTER_LEFT)
		{
			break;
		}
		place_text(c, line, buffer, box, face, flags, &lp);
		at = hit_at(c, &lp, in->at, flags);
		line->preferred_x = -1.0f;
		if (in->clicks >= 2 && (flags & UI_LINE_PASSWORD) == 0)
		{
			dd_string text = ui_line_text(line, buffer);
			uint32_t from = at;
			uint32_t to = at;
			while (from > 0 && is_word(text.p[from - 1]))
			{
				from = char_prev(text, from);
			}
			while (to < text.len && is_word(text.p[to]))
			{
				to = char_next(text, to);
			}
			line->anchor = from;
			line->caret = to;
			line->blink = c->now;
			did = UI_LINE_TAKEN | UI_LINE_MOVED;
		}
		else
		{
			did = move_to(c, line, at, (in->mods & UI_MOD_SHIFT) != 0);
		}
		line->selecting = 1;
		ui_input_capture(ic);
		break;
	}
	case UI_IN_POINTER_MOVE:
		if (line->selecting != 0)
		{
			line_place lp;
			place_text(c, line, buffer, box, face, flags, &lp);
			did = move_to(c, line, hit_at(c, &lp, in->at, flags), true);
		}
		break;
	case UI_IN_POINTER_UP:
	case UI_IN_CAPTURE_LOST:
		if (line->selecting != 0)
		{
			line->selecting = 0;
			ui_input_release(ic);
			did = UI_LINE_TAKEN;
		}
		break;
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			if (line->compose_len != 0)
			{
				uint32_t clen = line->compose_len;
				if (line->compose <= line->len && clen <= line->len - line->compose)
				{
					record(line, undo, line->compose, dd_string_make(NULL, 0),
					       dd_string_make(buffer.p + line->compose, clen));
					line->caret = line->compose + clen;
					line->anchor = line->caret;
				}
				line->compose = 0;
				line->compose_len = 0;
				did |= UI_LINE_MOVED;
			}
			line->selecting = 0;
		}
		else
		{
			line->blink = c->now;
			/* The input method is on, at the caret, from the moment the keyboard comes: the first key may compose. */
			if (ui_ctx_focused(c) && (flags & UI_LINE_READ_ONLY) == 0)
			{
				ui_line_ime(ic, line, buffer, box, face, flags);
			}
		}
		break;
	default: break;
	}
	if ((did & UI_LINE_TAKEN) != 0 && ui_ctx_focused(c))
	{
		ui_line_ime(ic, line, buffer, box, face, flags);
	}
	if ((did & (UI_LINE_CHANGED | UI_LINE_MOVED)) != 0)
	{
		ui_ctx_dirty(c);
	}
	return did;
}

uint32_t ui_line_command(ui_input_ctx* ic, ui_line* line, dd_slice_u8 buffer, dd_slice_u8 undo, uint32_t flags,
                         uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	bool ro = (flags & UI_LINE_READ_ONLY) != 0;
	bool secret = (flags & UI_LINE_PASSWORD) != 0;
	bool has_sel = line->caret != line->anchor;
	bool can;
	uint32_t did = UI_LINE_TAKEN;
	switch (command)
	{
	case UI_CMD_CUT: can = has_sel && !ro && !secret; break;
	case UI_CMD_COPY: can = has_sel && !secret; break;
	case UI_CMD_PASTE: can = !ro && c->host != NULL && c->host->clipboard_get != NULL; break;
	case UI_CMD_DELETE: can = !ro && (has_sel || line->caret < line->len); break;
	case UI_CMD_SELECT_ALL: can = line->len != 0; break;
	case UI_CMD_UNDO: can = !ro && line->undo_at != 0; break;
	case UI_CMD_REDO: can = !ro && line->undo_at < line->undo_len; break;
	default: return 0;
	}
	if (!run || !can)
	{
		return can ? 1u : 0u;
	}
	/* Without a buffer no text is held to copy or change: as ui_line_input has it, nothing is done. */
	if (buffer.p == NULL || buffer.len == 0)
	{
		return did;
	}
	switch (command)
	{
	case UI_CMD_CUT:
		copy_selection(ic, line, buffer, flags);
		did |= replace(c, line, buffer, undo, sel_from(line), sel_to(line), dd_string_make(NULL, 0), true);
		break;
	case UI_CMD_COPY: copy_selection(ic, line, buffer, flags); break;
	case UI_CMD_PASTE: did |= paste(ic, line, buffer, undo, flags); break;
	case UI_CMD_DELETE:
		if (has_sel)
		{
			did |= replace(c, line, buffer, undo, sel_from(line), sel_to(line), dd_string_make(NULL, 0), true);
		}
		else
		{
			did |= replace(c, line, buffer, undo, line->caret, char_next(ui_line_text(line, buffer), line->caret),
			               dd_string_make(NULL, 0), true);
		}
		break;
	case UI_CMD_SELECT_ALL:
		line->anchor = 0;
		line->caret = line->len;
		did |= UI_LINE_MOVED;
		break;
	case UI_CMD_UNDO: did |= undo_step(c, line, buffer, undo); break;
	case UI_CMD_REDO: did |= redo_step(c, line, buffer, undo); break;
	default: break;
	}
	if ((did & (UI_LINE_CHANGED | UI_LINE_MOVED)) != 0)
	{
		ui_ctx_dirty(c);
	}
	return did;
}

/* ---- Drawing and measuring ------------------------------------------------------------------------------------ */

/* Keeps a single line's caret in view as it is drawn, and the text unscrolled where it all fits. */
static void follow_caret(const ui_ctx* c, ui_line* line, const line_place* lp, float caret_x, float width,
                         float caret_w)
{
	float s = c->scale > 0.0f ? c->scale : 1.0f;
	float content = lp->layout != NULL ? (float)lp->layout->extent.width / s : 0.0f;
	if (content + caret_w <= width)
	{
		line->scroll = 0.0f;
		return;
	}
	if (caret_x - line->scroll > width - caret_w)
	{
		line->scroll = caret_x - width + caret_w;
	}
	if (caret_x < line->scroll)
	{
		line->scroll = caret_x;
	}
	if (line->scroll < 0.0f)
	{
		line->scroll = 0.0f;
	}
}

void ui_line_paint_theme(ui_paint* p, const ui_theme* t, ui_line* line, dd_slice_u8 buffer, ld_rectf box, ui_face face,
                         uint32_t flags, ui_color color, dd_string cue)
{
	ui_ctx* c = ui_paint_base(p);
	float s = c->scale > 0.0f ? c->scale : 1.0f;
	bool focused = ui_ctx_focused(c) && ui_ctx_window_active(c);
	bool multi = (flags & UI_LINE_MULTILINE) != 0;
	float caret_w = (float)(t->metrics.caret != 0 ? t->metrics.caret : 1);
	line_place lp;
	float cx;
	float ct;
	float ch;
	bool clip;
	draw_text_highlight highlight;
	draw_highlight_view highlights = {NULL, 0};
	if (line->len > capacity_of(buffer))
	{
		ui_line_reset(line, buffer);
	}
	clip = ui_paint_clip_push(p, box);
	place_text(c, line, buffer, box, face, flags, &lp);
	caret_at(c, &lp, line->caret, flags, &cx, &ct, &ch);
	if (!multi)
	{
		follow_caret(c, line, &lp, cx, box.width, caret_w);
		lp.origin.x = box.x - line->scroll;
	}
	if (lp.text.len == 0)
	{
		if (cue.len != 0)
		{
			(void)ui_paint_text(p, ui_rectf(lp.origin.x, lp.origin.y, ui_maxf(1.0f, box.width), lp.line), face, cue,
			                    t->placeholder, UI_JUSTIFY_START, multi);
		}
	}
	else
	{
		if (line->caret != line->anchor && lp.layout != NULL)
		{
			/* The selection, line by line: resolve only the two endpoints once. */
			uint32_t from = to_shown(lp.text, sel_from(line), flags);
			uint32_t to = to_shown(lp.text, sel_to(line), flags);
			uint32_t offsets[2] = {from, to};
			int32_t xs[2] = {0, 0};
			bool have_xs = draw_text_caret_xs(lp.layout, ld_view_u32_make(offsets, 2), ld_slice_i32_make(xs, 2)) ==
			               DD_OK;
			size_t i;
			for (i = 0; i < lp.layout->lines.len; ++i)
			{
				const draw_line* l = &lp.layout->lines.p[i];
				uint32_t a;
				uint32_t b;
				float xa;
				float xb;
				float top;
				float height;
				if (l->end < from)
				{
					continue;
				}
				if (l->begin > to)
				{
					break;
				}
				a = from > l->begin ? from : l->begin;
				b = to < l->end ? to : l->end;
				if (a > b || (a == b && !(to > l->end && from <= l->end)))
				{
					continue;
				}
				xa = a == l->begin ? 0.0f : (have_xs ? (float)xs[0] / s : 0.0f);
				if (b == l->end)
				{
					xb = l->width / s + (to > l->end ? caret_w * 3.0f : 0.0f);
				}
				else
				{
					xb = have_xs ? (float)xs[1] / s : l->width / s;
				}
				top = l->top / s;
				height = l->height / s;
				ui_paint_rect(p, ui_rectf(lp.origin.x + xa, lp.origin.y + top, ui_maxf(0.0f, xb - xa), height),
				              focused ? t->selection : t->selection_inactive);
			}
			if (focused && t->selection_text != 0)
			{
				highlight.offset = from;
				highlight.length = to - from;
				highlight.colour = ui_color_draw(t->selection_text);
				highlights.p = &highlight;
				highlights.len = 1;
			}
		}
		ui_paint_layout(p, lp.layout, lp.origin, color, highlights);
		if (line->compose_len != 0)
		{
			float xa;
			float xb;
			float top;
			float height;
			caret_at(c, &lp, line->compose, flags, &xa, &top, &height);
			caret_at(c, &lp, line->compose + line->compose_len, flags, &xb, &top, &height);
			ui_paint_line(p, ui_pointf(lp.origin.x + xa, lp.origin.y + top + height - 1.0f),
			              ui_pointf(lp.origin.x + xb, lp.origin.y + top + height - 1.0f), 1.0f, color);
		}
	}
	if (focused)
	{
		double period = (double)t->metrics.blink / 1000.0;
		double elapsed = c->now - line->blink;
		bool visible = true;
		if (period > 0.0 && elapsed > 0.0)
		{
			double phase = floor(elapsed / period);
			visible = fmod(phase, 2.0) < 0.5;
			ui_paint_want(p, line->blink + (phase + 1.0) * period);
		}
		else if (period > 0.0)
		{
			ui_paint_want(p, line->blink + period);
		}
		if (visible)
		{
			ui_paint_rect(p, ui_rectf(lp.origin.x + cx, lp.origin.y + ct, caret_w, ch > 0.0f ? ch : lp.line), t->caret);
		}
	}
	if (clip)
	{
		ui_paint_clip_pop(p);
	}
}

void ui_line_paint(ui_paint* p, ui_line* line, dd_slice_u8 buffer, ld_rectf box, ui_face face, uint32_t flags,
                   ui_color color, dd_string cue)
{
	ui_line_paint_theme(p, ui_paint_base(p)->theme, line, buffer, box, face, flags, color, cue);
}

ld_sizef ui_line_measure(ui_ctx* c, const ui_line* line, dd_slice_u8 buffer, ui_face face, uint32_t flags, float width)
{
	dd_string text = shown_text(c, ui_line_text(line, buffer), flags);
	float lh = ui_text_line_height(c, face);
	ld_sizef size;
	if ((flags & UI_LINE_MULTILINE) != 0)
	{
		size = ui_text_size(c, face, text, width, true);
		if (text.len != 0 && text.p[text.len - 1] == '\n')
		{
			size.height += lh;
		}
		size.height = ui_maxf(size.height, lh);
		return size;
	}
	size = ui_text_size(c, face, text, INFINITY, false);
	size.height = lh;
	return size;
}

void ui_line_ime(ui_input_ctx* ic, const ui_line* line, dd_slice_u8 buffer, ld_rectf box, ui_face face, uint32_t flags)
{
	ui_ctx* c = ui_input_base(ic);
	line_place lp;
	float x;
	float top;
	float height;
	place_text(c, line, buffer, box, face, flags, &lp);
	caret_at(c, &lp, line->caret, flags, &x, &top, &height);
	ui_input_ime(ic, ui_rectf(lp.origin.x + x, lp.origin.y + top, 1.0f, height));
}

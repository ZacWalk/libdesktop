// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_MENU, the rows of every popup ui shows for a menu or a list - a context menu, a menu button's, the menu
// bar's, a submenu, a dropdown's choices, an edit's completions, a breadcrumb's children, a command bar's "More". Its
// rows are a menu of the application's tables, with the dynamic sections the view answers by UI_Q_MENU, or the rows
// its opener gave, which its own view answers by UI_Q_MENU. The pointer and the keys move its row and choose; a row
// with a command runs it; then the view that shows it - the core's popup - hears UI_EV_SELECT with the row,
// UI_EV_CHANGE as the row the keyboard is on moves, and UI_EV_CANCEL for Escape. A submenu opens to the side of its row
// as the pointer comes to it, and closes once the pointer has rested on another row for the theme's submenu delay.

#include "controls_internal.h"

#include <math.h>

enum
{
	MENU_TEXT = 256, /* the bytes of a row's text once its & is read */
	MENU_KEYS = 64,  /* the bytes of a command row's keys */
	MENU_PAGE = 8    /* the rows Page Up and Page Down move by */
};

/* What a row is. */
enum
{
	MENU_ROW_COMMAND = 1, /* a table's entry, running its command */
	MENU_ROW_SUBMENU,     /* opening a menu of the tables */
	MENU_ROW_SEPARATOR,
	MENU_ROW_HEADING,
	MENU_ROW_CHOICE /* a ui_choice: a list's row, or a dynamic section's */
};

/* A row as the menu shows it. Its strings last until the walk that gave it takes its next row. */
typedef struct menu_row
{
	uint32_t kind;
	dd_string text;   /* & marks its mnemonic where mnemonic says */
	dd_string detail; /* its keys, or its choice's detail */
	uint64_t item;    /* what choosing it carries */
	uint32_t command; /* the command choosing it runs; 0: none */
	uint32_t submenu;
	uint32_t icon;
	bool checked;
	bool radio;
	bool disabled;
	bool mnemonic;
} menu_row;

/* A walk over a menu's rows, which asks the view for its dynamic rows as it comes to them: each answer lasts only
   until the next query, so the walk takes them in turn. */
typedef struct menu_walk
{
	ui_ctx* c;
	const ui_menu_state* s;
	const ui_menu* menu;    /* the table's menu: FROM_TABLE */
	uint32_t entry;         /* its next entry */
	const ui_reply* answer; /* the rows being walked: a list's, or a dynamic section's */
	size_t answer_at;
	size_t answer_count;
	bool from_section;   /* the answer is a dynamic section's, whose rows are worded with & */
	bool rows_done;      /* a list's answer has been walked */
	bool separator_held; /* a separator waits for a row to show after it: none shows last */
	bool row_held;       /* the row after that separator waits, in held, for the next step */
	uint32_t index;      /* the next row's number */
	menu_row held;
	uint8_t keys[MENU_KEYS];
} menu_walk;

/* Asks the menu's view for rows: a list's (section 0) or a dynamic section's. */
static void menu_ask(menu_walk* w, uint32_t section)
{
	ui_event q;
	memset(&q, 0, sizeof q);
	q.type = UI_Q_MENU;
	q.item = w->s->item;
	q.in.value = (int64_t)section;
	w->answer = NULL;
	w->answer_at = 0;
	w->answer_count = 0;
	if (ui_query(w->c, &q, &w->answer) == UI_ANSWERED && w->answer != NULL)
	{
		w->answer_count = ui_answer_choices(w->answer);
	}
}

static void menu_walk_begin(menu_walk* w, ui_ctx* c, const ui_menu_state* s)
{
	memset(w, 0, sizeof *w);
	w->c = c;
	w->s = s;
	if (s->source == UI_MENU_FROM_TABLE)
	{
		w->menu = ui_ctx_menu(c, s->menu);
	}
}

static void menu_row_of_choice(const ui_choice* choice, bool worded, menu_row* out)
{
	memset(out, 0, sizeof *out);
	if ((choice->flags & UI_CHOICE_SEPARATOR) != 0)
	{
		out->kind = MENU_ROW_SEPARATOR;
		return;
	}
	out->kind = (choice->flags & UI_CHOICE_HEADING) != 0 ? (uint32_t)MENU_ROW_HEADING : (uint32_t)MENU_ROW_CHOICE;
	out->text = choice->text;
	out->detail = choice->detail;
	out->item = choice->item;
	out->command = choice->command;
	out->icon = choice->icon;
	out->checked = (choice->flags & UI_CHOICE_CHECKED) != 0;
	out->radio = (choice->flags & UI_CHOICE_RADIO) != 0;
	out->disabled = (choice->flags & UI_CHOICE_DISABLED) != 0;
	out->mnemonic = worded;
}

/* An entry of the table's menu as a row; false for one that does not show: a command hidden, or a dynamic section,
   whose rows the walk asks for instead. */
static bool menu_row_of_entry(menu_walk* w, const ui_menu_entry* entry, menu_row* out)
{
	ui_ctx* c = w->c;
	memset(out, 0, sizeof *out);
	out->mnemonic = true;
	out->item = w->s->item;
	switch (entry->kind)
	{
	case UI_MENU_COMMAND:
	{
		const ui_command* command = ui_ctx_command(c, entry->command);
		uint8_t st = ui_ctx_command_state(c, entry->command);
		if ((st & UI_COMMAND_HIDDEN) != 0)
		{
			return false;
		}
		out->kind = MENU_ROW_COMMAND;
		out->command = entry->command;
		out->text = entry->label != 0 ? ui_ctx_string(c, entry->label)
		                              : (entry->text.len != 0 ? entry->text : ui_ctx_command_text(c, entry->command));
		out->icon = ui_ctx_command_icon(c, entry->command);
		out->checked = (st & UI_COMMAND_CHECKED) != 0;
		out->radio = command != NULL && (command->flags & UI_COMMAND_RADIO) == UI_COMMAND_RADIO;
		out->disabled = !ui_ctx_command_enabled(c, entry->command);
		out->detail = command != NULL ? ui_command_keys_text(command, dd_slice_u8_make(w->keys, sizeof w->keys))
		                              : ui_ctrl_empty();
		return true;
	}
	case UI_MENU_SEPARATOR: out->kind = MENU_ROW_SEPARATOR; return true;
	case UI_MENU_SUBMENU:
	{
		const ui_menu* sub = ui_ctx_menu(c, entry->menu);
		out->kind = MENU_ROW_SUBMENU;
		out->submenu = entry->menu;
		out->text = entry->label != 0 ? ui_ctx_string(c, entry->label) : entry->text;
		if (out->text.len == 0 && sub != NULL)
		{
			out->text = sub->label != 0 ? ui_ctx_string(c, sub->label) : sub->text;
		}
		out->disabled = sub == NULL || sub->entry_count == 0;
		return true;
	}
	case UI_MENU_DYNAMIC: return false;
	case UI_MENU_HEADING:
		out->kind = MENU_ROW_HEADING;
		out->text = entry->label != 0 ? ui_ctx_string(c, entry->label) : entry->text;
		return true;
	default: return false;
	}
}

/* The next row of a walk, a separator never first, last nor after another; false at the end. A separator is held
   until a row comes after it, which is held in turn - its strings still valid, as nothing has been asked since - and
   given at the next step. */
static bool menu_walk_next(menu_walk* w, menu_row* out)
{
	if (w->row_held)
	{
		w->row_held = false;
		*out = w->held;
		w->index += 1;
		return true;
	}
	for (;;)
	{
		bool got = false;
		if (w->answer != NULL && w->answer_at < w->answer_count)
		{
			ui_choice choice = ui_answer_choice(w->answer, w->answer_at);
			w->answer_at += 1;
			menu_row_of_choice(&choice, w->from_section, out);
			got = true;
		}
		else if (w->s->source != UI_MENU_FROM_TABLE)
		{
			if (w->rows_done)
			{
				return false;
			}
			w->rows_done = true;
			menu_ask(w, 0);
			continue;
		}
		else if (w->menu != NULL && w->entry < w->menu->entry_count)
		{
			const ui_menu_entry* entry = &w->menu->entries[w->entry];
			w->entry += 1;
			if (entry->kind == UI_MENU_DYNAMIC)
			{
				w->from_section = true;
				menu_ask(w, entry->command);
				continue;
			}
			got = menu_row_of_entry(w, entry, out);
		}
		else
		{
			return false;
		}
		if (!got)
		{
			continue;
		}
		if (out->kind == MENU_ROW_SEPARATOR)
		{
			w->separator_held = w->index != 0;
			continue;
		}
		if (w->separator_held)
		{
			w->separator_held = false;
			w->held = *out;
			w->row_held = true;
			memset(out, 0, sizeof *out);
			out->kind = MENU_ROW_SEPARATOR;
		}
		w->index += 1;
		return true;
	}
}

static bool menu_selectable(const menu_row* row)
{
	return row->kind != MENU_ROW_SEPARATOR && row->kind != MENU_ROW_HEADING;
}

static float menu_row_height(const ui_ctx* c, const menu_row* row)
{
	const ui_metrics* m = &c->theme->metrics;
	return row->kind == MENU_ROW_SEPARATOR ? 2.0f * (float)m->unit + (float)m->border : (float)m->row;
}

/* A row's text with its & read, where it has one, in storage. */
static ui_mnemonic menu_words(const menu_row* row, dd_slice_u8 storage)
{
	ui_mnemonic m;
	if (row->mnemonic)
	{
		m = ui_mnemonic_parse(row->text, storage);
	}
	else
	{
		memset(&m, 0, sizeof m);
		m.text = row->text;
	}
	if (m.key == 0 && m.text.len != 0 && menu_selectable(row))
	{
		uint8_t first = m.text.p[0];
		m.key = first >= 'a' && first <= 'z' ? (uint16_t)(first - 'a' + 'A') : (uint16_t)first;
		m.offset = UINT32_MAX;
	}
	return m;
}

/* The columns of a row: its check or icon at the left, its detail at the right, and a submenu's arrow after it. */
static float menu_left(const ui_ctx* c)
{
	return (float)c->theme->metrics.icon + 2.0f * (float)c->theme->metrics.gap;
}

static float menu_right(const ui_ctx* c)
{
	return (float)c->theme->metrics.icon + (float)c->theme->metrics.gap;
}

static float menu_pad(const ui_ctx* c)
{
	return (float)c->theme->metrics.menu_pad;
}

/* The rows' room, inside the menu's pad. */
static ld_rectf menu_inner(const ui_ctx* c, ld_rectf b)
{
	return ui_rectf_inset(b, menu_pad(c));
}

/* The row at a point - its number, filled into *row, and its rectangle - or false. */
static bool menu_row_at(ui_ctx* c, const ui_menu_state* s, ld_pointf at, uint32_t* index, menu_row* row, ld_rectf* rect)
{
	ld_rectf inner = menu_inner(c, s->control.bounds);
	float y = inner.y - (float)s->scroll.offset.y;
	menu_walk w;
	if (!ld_rectf_contains(inner, at))
	{
		return false;
	}
	menu_walk_begin(&w, c, s);
	while (menu_walk_next(&w, row))
	{
		float h = menu_row_height(c, row);
		if (at.y >= y && at.y < y + h)
		{
			*index = w.index - 1;
			*rect = ui_rectf(inner.x, y, inner.width, h);
			return true;
		}
		y += h;
	}
	return false;
}

/* Row index, filled into *row, and its rectangle; false past the last. */
static bool menu_row_find(ui_ctx* c, const ui_menu_state* s, uint32_t index, menu_row* row, ld_rectf* rect)
{
	ld_rectf inner = menu_inner(c, s->control.bounds);
	float y = inner.y - (float)s->scroll.offset.y;
	menu_walk w;
	menu_walk_begin(&w, c, s);
	while (menu_walk_next(&w, row))
	{
		float h = menu_row_height(c, row);
		if (w.index - 1 == index)
		{
			*rect = ui_rectf(inner.x, y, inner.width, h);
			return true;
		}
		y += h;
	}
	return false;
}

/* The rows' count and extent. */
static uint32_t menu_extent(ui_ctx* c, const ui_menu_state* s, float* height, float* text_width, float* detail_width)
{
	menu_walk w;
	menu_row row;
	*height = 0.0f;
	*text_width = 0.0f;
	*detail_width = 0.0f;
	menu_walk_begin(&w, c, s);
	while (menu_walk_next(&w, &row))
	{
		uint8_t storage[MENU_TEXT];
		*height += menu_row_height(c, &row);
		if (row.kind == MENU_ROW_SEPARATOR)
		{
			continue;
		}
		*text_width = ui_maxf(*text_width,
		                      ui_text_size(c, row.kind == MENU_ROW_HEADING ? UI_FACE_SMALL : UI_FACE_BODY,
		                                   menu_words(&row, dd_slice_u8_make(storage, sizeof storage)).text, INFINITY,
		                                   false)
		                          .width);
		if (row.detail.len != 0)
		{
			*detail_width = ui_maxf(*detail_width, ui_text_size(c, UI_FACE_BODY, row.detail, INFINITY, false).width);
		}
	}
	return w.index;
}

static void menu_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_menu_state* s = (ui_menu_state*)state;
	(void)d;
	s->open = 0;
	s->hover_at = 0.0;
	s->scroll.offset = (ui_scroll_point){0.0, 0.0};
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void menu_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void menu_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_menu_state* s = (const ui_menu_state*)state;
	const ui_metrics* m = &c->theme->metrics;
	float height;
	float text;
	float detail;
	float width;
	(void)d;
	(void)avail;
	(void)menu_extent(c, s, &height, &text, &detail);
	width = menu_left(c) + text + (detail > 0.0f ? 4.0f * (float)m->gap + detail : 0.0f) + menu_right(c);
	*out = ui_sizef(ui_maxf((float)m->menu_width, width + 2.0f * menu_pad(c)), height + 2.0f * menu_pad(c));
}

/* Scrolls to row index + 1; false where it shows already or there is none. */
static bool menu_scroll_to(ui_ctx* c, ui_menu_state* s, uint32_t hot)
{
	menu_row row;
	ld_rectf rect;
	const float top = menu_inner(c, s->control.bounds).y - (float)s->scroll.offset.y;
	return hot != 0 && menu_row_find(c, s, hot - 1, &row, &rect) &&
	       ui_scroller_reveal(&s->scroll, ui_rectf(0.0f, rect.y - top, rect.width, rect.height));
}

static void menu_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	ui_ctx* c = ui_layout_base(l);
	ui_menu_state* s = (ui_menu_state*)state;
	ld_rectf inner = menu_inner(c, bounds);
	float height;
	float text;
	float detail;
	const bool opening = s->scroll.viewport.height <= 0.0f;
	(void)d;
	s->rows = menu_extent(c, s, &height, &text, &detail);
	ui_scroller_set(&s->scroll, ui_sizef(inner.width, height), ui_sizef(inner.width, inner.height), UI_AXIS_Y);
	if (s->hot > s->rows)
	{
		s->hot = 0;
	}
	if (opening)
	{
		(void)menu_scroll_to(c, s, s->hot); /* a list opens on the row its owner chose */
	}
}

static void menu_paint_row(ui_paint* p, const ui_menu_state* s, const menu_row* row, uint32_t index, ld_rectf r)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_metrics* m = &t->metrics;
	uint8_t storage[MENU_TEXT];
	ui_mnemonic words;
	float left = menu_left(c);
	float right = menu_right(c);
	float line = ui_text_line_height(c, UI_FACE_BODY);
	bool hot = s->hot == index + 1 && menu_selectable(row);
	ui_color ink = row->disabled ? t->text_disabled : t->popup_text;
	ui_paint_part(p, (uint64_t)index + 1, r);
	if (row->kind == MENU_ROW_SEPARATOR)
	{
		ui_paint_rect(p,
		              ui_rectf(r.x + (float)m->gap, r.y + (r.height - (float)m->border) * 0.5f,
		                       ui_maxf(0.0f, r.width - 2.0f * (float)m->gap), (float)m->border),
		              t->divider);
		return;
	}
	words = menu_words(row, dd_slice_u8_make(storage, sizeof storage));
	if (row->kind == MENU_ROW_HEADING)
	{
		float small = ui_text_line_height(c, UI_FACE_SMALL);
		(void)ui_paint_text(p, ui_rectf(r.x + (float)m->gap, r.y + (r.height - small) * 0.5f, r.width, small),
		                    UI_FACE_SMALL, words.text, t->text_muted, UI_JUSTIFY_START, false);
		return;
	}
	if (hot || s->open == index + 1)
	{
		ui_paint_round(p, r, (float)m->radius, t->hover);
	}
	{
		float size = (float)m->icon;
		ld_rectf mark = ui_rectf(r.x + (left - size) * 0.5f, r.y + (r.height - size) * 0.5f, size, size);
		if (row->checked && row->icon != 0)
		{
			ui_paint_round(p, ui_rectf_inset(mark, -2.0f), (float)m->radius, t->selection);
		}
		if (row->icon != 0)
		{
			ui_paint_icon(p, mark, row->icon, UI_FACE_ICONS, ink);
		}
		else if (row->checked && row->radio)
		{
			ui_paint_dot(p, ui_rectf_inset(mark, size * 0.3f), ink);
		}
		else if (row->checked)
		{
			ui_paint_tick(p, ui_rectf_inset(mark, size * 0.15f), ink);
		}
	}
	{
		float x = r.x + left;
		float end = r.x + r.width - right;
		float y = r.y + (r.height - line) * 0.5f;
		if (row->detail.len != 0)
		{
			float w = ui_text_size(c, UI_FACE_BODY, row->detail, INFINITY, false).width;
			(void)ui_paint_text(p, ui_rectf(end - w, y, w, line), UI_FACE_BODY, row->detail,
			                    row->disabled ? t->text_disabled : t->text_muted, UI_JUSTIFY_END, false);
			end -= w + 2.0f * (float)m->gap;
		}
		(void)ui_paint_text(p, ui_rectf(x, y, ui_maxf(0.0f, end - x), line), UI_FACE_BODY, words.text, ink,
		                    UI_JUSTIFY_START, false);
	}
	if (row->kind == MENU_ROW_SUBMENU)
	{
		float size = (float)m->icon * 0.6f;
		ld_rectf chevron = ui_rectf(r.x + r.width - right + (right - size) * 0.5f, r.y + (r.height - size) * 0.5f, size,
		                            size);
		ui_paint_chevron(p, chevron, UI_RIGHT, ink);
	}
}

static void menu_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	ui_menu_state* s = (ui_menu_state*)state;
	ld_rectf b = s->control.bounds;
	ld_rectf inner = menu_inner(c, b);
	float y = inner.y - (float)s->scroll.offset.y;
	menu_walk w;
	menu_row row;
	bool clipped;
	(void)d;
	ui_paint_round(p, b, (float)t->metrics.radius, t->popup);
	ui_paint_border(p, b, (float)t->metrics.border, (float)t->metrics.radius, t->popup_border);
	clipped = ui_paint_clip_push(p, inner);
	menu_walk_begin(&w, c, s);
	while (menu_walk_next(&w, &row))
	{
		float h = menu_row_height(c, &row);
		ld_rectf r = ui_rectf(inner.x, y, inner.width, h);
		if (y + h > inner.y && y < inner.y + inner.height)
		{
			menu_paint_row(p, s, &row, w.index - 1, r);
		}
		y += h;
	}
	if (clipped)
	{
		ui_paint_clip_pop(p);
	}
	ui_scroller_paint(p, &s->scroll, inner);
}

/* The keyboard's row moved to row index + 1 (0: none): the popup's view hears UI_EV_CHANGE, its owner the row now
   hot. */
static void menu_hot(ui_input_ctx* ic, ui_menu_state* s, uint32_t hot)
{
	ui_ctx* c = ui_input_base(ic);
	menu_row row;
	ld_rectf rect;
	if (hot == s->hot)
	{
		return;
	}
	s->hot = hot;
	s->hover_at = c->now;
	ui_ctx_dirty(c);
	if (hot == 0 || !menu_row_find(c, s, hot - 1, &row, &rect))
	{
		return;
	}
	if (menu_scroll_to(c, s, hot))
	{
		ui_ctx_dirty(c);
	}
	(void)ui_emit_value(ic, UI_EV_CHANGE, row.kind == MENU_ROW_CHOICE ? row.item : s->item, (int64_t)(hot - 1));
}

/* Opens the submenu of row index beside it, closing the one open. */
static void menu_open_sub(ui_input_ctx* ic, ui_menu_state* s, uint32_t index, const menu_row* row, ld_rectf rect)
{
	ui_ctx* c = ui_input_base(ic);
	if (s->open == index + 1 || row->disabled)
	{
		return;
	}
	if (s->open != 0)
	{
		ui_popup_close(c);
		s->open = 0;
	}
	if (ui_popup_menu(ic, row->submenu, rect, s->item) == DD_OK)
	{
		s->open = index + 1;
	}
	ui_ctx_dirty(c);
}

/* Row index chosen: its command runs, and the popup's view hears UI_EV_SELECT - in.value the row, item its choice's
   item or the menu's record. */
static void menu_choose(ui_input_ctx* ic, ui_menu_state* s, uint32_t index, const menu_row* row)
{
	uint64_t item = row->kind == MENU_ROW_CHOICE ? row->item : s->item;
	uint32_t command = row->command;
	if (row->disabled || !menu_selectable(row))
	{
		return;
	}
	if (command != 0)
	{
		ui_emit_command(ic, command, item);
	}
	(void)ui_emit_value(ic, UI_EV_SELECT, item, (int64_t)index);
}

/* Presses row index: a submenu opens, any other row is chosen. */
static void menu_activate(ui_input_ctx* ic, ui_menu_state* s, uint32_t index)
{
	ui_ctx* c = ui_input_base(ic);
	menu_row row;
	ld_rectf rect;
	if (!menu_row_find(c, s, index, &row, &rect))
	{
		return;
	}
	if (row.kind == MENU_ROW_SUBMENU)
	{
		menu_open_sub(ic, s, index, &row, rect);
		return;
	}
	menu_choose(ic, s, index, &row);
}

/* The selectable row delta places from hot (+ 1; 0: none) in one linear walk; wraps when wrap is true. */
static uint32_t menu_step_by(ui_ctx* c, const ui_menu_state* s, uint32_t hot, int32_t delta, bool wrap)
{
	menu_walk w;
	menu_row row;
	if (delta == 0)
	{
		return hot;
	}
	if (delta > 0)
	{
		const uint32_t count = (uint32_t)delta;
		uint32_t first_sel = 0;
		uint32_t target = 0;
		uint32_t steps = 0;
		menu_walk_begin(&w, c, s);
		while (menu_walk_next(&w, &row))
		{
			if (!menu_selectable(&row))
			{
				continue;
			}
			if (first_sel == 0)
			{
				first_sel = w.index;
			}
			if (w.index > hot && steps < count)
			{
				target = w.index;
				steps += 1;
			}
		}
		if (target != 0)
		{
			return target;
		}
		return wrap ? first_sel : hot;
	}
	{
		uint32_t ring[MENU_PAGE];
		const uint32_t count = (uint32_t)(-delta) > (uint32_t)MENU_PAGE ? (uint32_t)MENU_PAGE : (uint32_t)(-delta);
		uint32_t seen = 0;
		uint32_t last_sel = 0;
		menu_walk_begin(&w, c, s);
		while (menu_walk_next(&w, &row))
		{
			if (!menu_selectable(&row))
			{
				continue;
			}
			last_sel = w.index;
			if (hot == 0 || w.index < hot)
			{
				ring[seen % count] = w.index;
				seen += 1;
			}
		}
		if (seen != 0)
		{
			return ring[seen >= count ? (seen % count) : 0];
		}
		return wrap ? last_sel : hot;
	}
}

/* The rows whose mnemonic is key: the one to choose where it is the only one, else the next of them after hot. */
static uint32_t menu_mnemonic(ui_ctx* c, const ui_menu_state* s, uint16_t key, bool* only)
{
	menu_walk w;
	menu_row row;
	uint32_t first = 0;
	uint32_t after = 0;
	uint32_t count = 0;
	menu_walk_begin(&w, c, s);
	while (menu_walk_next(&w, &row))
	{
		uint8_t storage[MENU_TEXT];
		if (!menu_selectable(&row) || menu_words(&row, dd_slice_u8_make(storage, sizeof storage)).key != key)
		{
			continue;
		}
		count += 1;
		if (first == 0)
		{
			first = w.index;
		}
		if (after == 0 && w.index > s->hot)
		{
			after = w.index;
		}
	}
	*only = count == 1;
	return after != 0 ? after : first;
}

static bool menu_key(ui_input_ctx* ic, ui_menu_state* s, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	menu_row row;
	ld_rectf rect = ui_rectf(0.0f, 0.0f, 0.0f, 0.0f);
	bool has_hot;
	memset(&row, 0, sizeof row);
	has_hot = s->hot != 0 && menu_row_find(c, s, s->hot - 1, &row, &rect);
	if (!ui_key_plain(in))
	{
		return false;
	}
	switch (in->key)
	{
	case UI_KEY_DOWN:
	case UI_KEY_UP: menu_hot(ic, s, menu_step_by(c, s, s->hot, in->key == UI_KEY_DOWN ? 1 : -1, true)); return true;
	case UI_KEY_PAGE_DOWN:
	case UI_KEY_PAGE_UP:
		menu_hot(ic, s, menu_step_by(c, s, s->hot, in->key == UI_KEY_PAGE_DOWN ? MENU_PAGE : -MENU_PAGE, false));
		return true;
	case UI_KEY_HOME: menu_hot(ic, s, menu_step_by(c, s, 0, 1, true)); return true;
	case UI_KEY_END: menu_hot(ic, s, menu_step_by(c, s, 0, -1, true)); return true;
	case UI_KEY_ENTER:
	case UI_KEY_SPACE:
		if (has_hot && (in->mods & UI_MOD_REPEAT) == 0)
		{
			menu_activate(ic, s, s->hot - 1);
		}
		return true;
	case UI_KEY_RIGHT:
		if (has_hot && row.kind == MENU_ROW_SUBMENU)
		{
			menu_open_sub(ic, s, s->hot - 1, &row, rect);
			return true;
		}
		return false;
	case UI_KEY_LEFT:
		if (s->owner == 0)
		{
			return false;
		}
		(void)ui_emit(ic, UI_EV_CANCEL, 0);
		return true;
	case UI_KEY_ESCAPE: (void)ui_emit(ic, UI_EV_CANCEL, 0); return true;
	default:
	{
		bool only = false;
		uint32_t at;
		if (!((in->key >= 'A' && in->key <= 'Z') || (in->key >= '0' && in->key <= '9')))
		{
			return false;
		}
		at = menu_mnemonic(c, s, in->key, &only);
		if (at == 0)
		{
			return true;
		}
		menu_hot(ic, s, at);
		if (only)
		{
			menu_activate(ic, s, at - 1);
		}
		return true;
	}
	}
}

static bool menu_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_menu_state* s = (ui_menu_state*)state;
	ld_rectf inner = menu_inner(c, s->control.bounds);
	uint32_t index;
	menu_row row;
	ld_rectf rect;
	(void)d;
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE:
		if (ui_scroller_input(ic, &s->scroll, inner, in))
		{
			ui_ctx_dirty(c);
			return true;
		}
		if (!menu_row_at(c, s, in->at, &index, &row, &rect) || !menu_selectable(&row))
		{
			return true;
		}
		menu_hot(ic, s, index + 1);
		if (row.kind == MENU_ROW_SUBMENU)
		{
			menu_open_sub(ic, s, index, &row, rect);
		}
		else if (s->open != 0)
		{
			ui_ctx_wake(c, c->now + (double)c->theme->metrics.submenu_delay / 1000.0);
		}
		return true;
	case UI_IN_POINTER_LEAVE:
		if (s->open != 0)
		{
			s->hot = s->open;
		}
		else if (s->hot != 0)
		{
			s->hot = 0;
		}
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_DOWN:
		if (ui_scroller_input(ic, &s->scroll, inner, in))
		{
			ui_ctx_dirty(c);
			return true;
		}
		if (menu_row_at(c, s, in->at, &index, &row, &rect) && row.kind == MENU_ROW_SUBMENU)
		{
			menu_open_sub(ic, s, index, &row, rect);
		}
		return true;
	case UI_IN_POINTER_UP:
		if (ui_scroller_input(ic, &s->scroll, inner, in))
		{
			ui_ctx_dirty(c);
			return true;
		}
		if (in->button == UI_POINTER_LEFT || in->button == UI_POINTER_RIGHT)
		{
			if (menu_row_at(c, s, in->at, &index, &row, &rect) && row.kind != MENU_ROW_SUBMENU)
			{
				menu_choose(ic, s, index, &row);
			}
		}
		return true;
	case UI_IN_CAPTURE_LOST:
		if (ui_scroller_input(ic, &s->scroll, inner, in))
		{
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	case UI_IN_WHEEL:
		if (ui_scroller_input(ic, &s->scroll, inner, in))
		{
			ui_ctx_dirty(c);
		}
		return true;
	case UI_IN_KEY_DOWN: return menu_key(ic, s, in);
	case UI_IN_TEXT: return in->text.len != 0;
	default: return false;
	}
}

/* Once the pointer has rested on another row for the theme's delay, the submenu open closes. */
static bool menu_tick(ui_ctx* c, const ui_def* d, void* state, double now)
{
	ui_menu_state* s = (ui_menu_state*)state;
	double due = s->hover_at + (double)c->theme->metrics.submenu_delay / 1000.0;
	(void)d;
	if (s->open == 0 || s->hot == s->open)
	{
		return false;
	}
	if (now < due)
	{
		ui_ctx_wake(c, due);
		return true;
	}
	ui_popup_close(c);
	s->open = 0;
	ui_ctx_dirty(c);
	return false;
}

static void menu_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                       const ui_choice* choice)
{
	ui_menu_state* s = (ui_menu_state*)state;
	(void)d;
	(void)row;
	(void)choice;
	if (news != UI_POPUP_HOT)
	{
		s->open = 0;
	}
	ui_ctx_dirty(ui_input_base(ic));
}

static void menu_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_menu_state* s = (ui_menu_state*)state;
	(void)d;
	if (key <= s->rows && menu_scroll_to(c, s, (uint32_t)key))
	{
		ui_ctx_dirty(c);
	}
}

static void menu_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_menu_state* s = (const ui_menu_state*)state;
	ld_rectf inner = menu_inner(c, s->control.bounds);
	float y = inner.y - (float)s->scroll.offset.y;
	menu_walk w;
	menu_row row;
	(void)d;
	node->actions |= UI_CAN_DISMISS | UI_CAN_SCROLL;
	if (s->scroll.content.height > (double)s->scroll.viewport.height)
	{
		node->state |= UI_STATE_SCROLLABLE;
	}
	menu_walk_begin(&w, c, s);
	while (menu_walk_next(&w, &row))
	{
		uint8_t storage[MENU_TEXT];
		ui_snapshot_entry entry;
		float h = menu_row_height(c, &row);
		uint32_t index = w.index - 1;
		memset(&entry, 0, sizeof entry);
		entry.key = (uint64_t)index + 1;
		entry.bounds = ld_rectf_intersect(ui_rectf(inner.x, y, inner.width, h), inner);
		y += h;
		if (entry.bounds.height <= 0.0f)
		{
			entry.bounds = ui_rectf(inner.x, inner.y, inner.width, 0.0f);
			entry.state |= UI_STATE_OFFSCREEN;
		}
		if (row.kind == MENU_ROW_SEPARATOR)
		{
			entry.role = UI_ROLE_SEPARATOR;
			(void)ui_snapshot_add(sc, &entry);
			continue;
		}
		entry.name = menu_words(&row, dd_slice_u8_make(storage, sizeof storage)).text;
		if (row.kind == MENU_ROW_HEADING)
		{
			entry.role = UI_ROLE_HEADING;
			(void)ui_snapshot_add(sc, &entry);
			continue;
		}
		entry.role = UI_ROLE_MENU_ITEM;
		entry.hint = row.detail;
		entry.command = row.command;
		entry.actions = UI_CAN_PRESS;
		if (row.disabled)
		{
			entry.state |= UI_STATE_DISABLED;
		}
		if (row.checked)
		{
			entry.state |= UI_STATE_CHECKABLE | UI_STATE_CHECKED;
			entry.value = 1.0;
		}
		if (s->hot == index + 1)
		{
			entry.state |= UI_STATE_SELECTED;
		}
		if (row.kind == MENU_ROW_SUBMENU)
		{
			entry.state |= UI_STATE_EXPANDABLE;
			entry.actions |= UI_CAN_EXPAND;
			if (s->open == index + 1)
			{
				entry.state |= UI_STATE_EXPANDED;
			}
		}
		(void)ui_snapshot_add(sc, &entry);
	}
}

/* The row an action names: key, the row + 1; else the first with the action's command. */
static bool menu_find(ui_ctx* c, const ui_menu_state* s, const ui_action* action, uint32_t* index, menu_row* row,
                      ld_rectf* rect)
{
	menu_walk w;
	if (action->key != 0)
	{
		if (action->key > UINT32_MAX || (action->key > s->rows && s->rows != 0))
		{
			return false;
		}
		*index = (uint32_t)(action->key - 1);
		return menu_row_find(c, s, *index, row, rect);
	}
	if (action->command == 0)
	{
		return false;
	}
	menu_walk_begin(&w, c, s);
	while (menu_walk_next(&w, row))
	{
		if (row->command == action->command)
		{
			*index = w.index - 1;
			return menu_row_find(c, s, *index, row, rect);
		}
	}
	return false;
}

static dd_status menu_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_menu_state* s = (ui_menu_state*)state;
	uint32_t index = 0;
	menu_row row;
	ld_rectf rect;
	(void)d;
	switch (action->kind)
	{
	case UI_DO_DISMISS:
	case UI_DO_COLLAPSE: (void)ui_emit(ic, UI_EV_CANCEL, 0); return DD_OK;
	case UI_DO_SCROLL:
		if (ui_scroller_by(&s->scroll, action->delta))
		{
			ui_ctx_dirty(c);
		}
		return DD_OK;
	case UI_DO_PRESS:
	case UI_DO_EXPAND:
	case UI_DO_SELECT:
		if (!menu_find(c, s, action, &index, &row, &rect) || !menu_selectable(&row))
		{
			return DD_NOT_FOUND;
		}
		if (action->kind == UI_DO_SELECT)
		{
			menu_hot(ic, s, index + 1);
			return DD_OK;
		}
		if (row.disabled)
		{
			return DD_ACCESS_DENIED;
		}
		if (action->kind == UI_DO_EXPAND && row.kind != MENU_ROW_SUBMENU)
		{
			return DD_UNSUPPORTED;
		}
		menu_hot(ic, s, index + 1);
		menu_activate(ic, s, index);
		return DD_OK;
	default: return DD_UNSUPPORTED;
	}
}

static void menu_close(ui_ctx* c, const ui_def* d, void* state)
{
	ui_menu_state* s = (ui_menu_state*)state;
	(void)d;
	if (s->open != 0)
	{
		ui_popup_close(c);
		s->open = 0;
	}
}

static const ui_kind_ops menu_ops = {
	.kind = UI_MENU,
	.state_size = sizeof(ui_menu_state),
	.state_align = _Alignof(ui_menu_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS | UI_KIND_WHEEL,
	.role = UI_ROLE_MENU,
	.init = menu_init,
	.update = menu_update,
	.measure = menu_measure,
	.arrange = menu_arrange,
	.paint = menu_paint,
	.input = menu_input,
	.popup = menu_popup,
	.tick = menu_tick,
	.reveal = menu_reveal,
	.snapshot = menu_snapshot,
	.act = menu_act,
	.close = menu_close,
};

const ui_kind_ops* ui_ops_menu(void)
{
	return &menu_ops;
}

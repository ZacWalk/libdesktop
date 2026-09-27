// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the entry kinds: the edit - one line of text in its buffer, with its undo, its completions asked of the
// view and listed in a popup, and its value checked by the view before it is committed - the number, typed or stepped
// and held to its range and step, the dropdown, whose choices are its rows or a binding's records, and the colour,
// picked by its hue, saturation, brightness and alpha in a picker of its own, a popup below its swatch.

#include "controls_internal.h"

#include "libdesktop/text/case.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"

#include <math.h>

enum
{
	ENTRY_LABEL = 256,      /* the bytes of a choice's label once its & is read */
	NUMBER_PAGE = 10,       /* the steps Page Up and Page Down take */
	DROPDOWN_MEASURED = 64, /* the bound choices a dropdown measures to find its width */
	DROPDOWN_LISTED = 256,  /* the bound choices the snapshot lists */
	COLOR_FIELD = 150,      /* the picker's field of saturation and brightness, in dips high */
	COLOR_BAR = 14,         /* the hue's and the alpha's bars */
	COLOR_WIDTH = 216,      /* the narrowest the picker is */
	COLOR_CHECKER = 7       /* a square of the checks that show through what is transparent */
};

static const double number_delay = 0.4;   /* seconds a spin button is held before it repeats */
static const double number_repeat = 0.05; /* seconds between its repeats */

/* ---- Shared ------------------------------------------------------------------------------------------------- */

/* An entry's ground and border: the accent's where it has the keyboard, the error's where its value was refused. */
static void entry_frame_theme(ui_paint* p, const ui_theme* t, ld_rectf b, bool ground_of_button)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_control* control = ui_ctx_control(c);
	const bool disabled = ui_ctx_disabled(c);
	const bool invalid = control != NULL && (control->live & UI_INVALID) != 0;
	ui_ctrl_paint_entry_frame(p, t, b, ground_of_button, disabled, ui_ctx_focused(c), ui_ctx_hot(c) && !disabled,
	                          invalid, true);
}

static void entry_frame(ui_paint* p, ld_rectf b, bool ground_of_button)
{
	entry_frame_theme(p, ui_paint_base(p)->theme, b, ground_of_button);
}

/* One line of the body face's height, centred across b between left and right. */
static ld_rectf entry_line_box(ui_ctx* c, ld_rectf b, float left, float right)
{
	float line = ui_text_line_height(c, UI_FACE_BODY);
	return ui_rectf(left, b.y + (b.height - line) * 0.5f, ui_maxf(0.0f, right - left), line);
}

/* Whether text begins with prefix, letters compared without regard to case. */
static bool entry_starts_with(dd_string text, dd_string prefix)
{
	size_t at = 0;
	size_t from = 0;
	while (from < prefix.len)
	{
		uint32_t a;
		uint32_t b;
		if (at >= text.len)
		{
			return false;
		}
		a = txt_utf8_pop(text, &at);
		b = txt_utf8_pop(prefix, &from);
		if (txt_to_lower(a) != txt_to_lower(b))
		{
			return false;
		}
	}
	return true;
}

/* A label with its & read, in storage. */
static dd_string entry_label(const ui_ctx* c, const ui_def* d, dd_slice_u8 storage)
{
	return ui_mnemonic_parse(ui_def_label(c, d), storage).text;
}

static dd_string entry_keep(const ui_ctx* c, dd_string text)
{
	return dd_arena_string(c->scratch, text);
}

/* ---- UI_EDIT ------------------------------------------------------------------------------------------------ */

static bool edit_is_multiline(const ui_def* d)
{
	return d->style == UI_EDIT_MULTILINE;
}

static uint32_t edit_line_flags(const ui_def* d, const ui_control* control)
{
	uint32_t flags = edit_is_multiline(d) ? (uint32_t)UI_LINE_MULTILINE : 0u;
	if ((control->flags & UI_PASSWORD) != 0 && !edit_is_multiline(d))
	{
		flags |= UI_LINE_PASSWORD;
	}
	if ((control->flags & UI_READ_ONLY) != 0)
	{
		flags |= UI_LINE_READ_ONLY;
	}
	return flags;
}

static dd_string edit_text(const ui_ctx* c, const ui_def* d, const ui_edit_state* s)
{
	return ui_line_text(&s->line, ui_def_buffer(c, d));
}

typedef struct edit_ml_geo
{
	ld_rectf viewport;
	ld_rectf box;
	float content;
} edit_ml_geo;

static float edit_ml_pad_x(const ui_ctx* c, const ui_def* d)
{
	return (float)c->theme->metrics.pad_x + (float)d->pad + (float)d->pad_x;
}

static float edit_ml_pad_y(const ui_ctx* c, const ui_def* d)
{
	return (float)c->theme->metrics.pad_y + (float)d->pad + (float)d->pad_y;
}

static edit_ml_geo edit_ml_geometry(ui_ctx* c, const ui_def* d, ui_edit_state* s, ld_rectf bounds, bool set)
{
	const dd_slice_u8 buffer = ui_def_buffer(c, d);
	const uint32_t flags = edit_line_flags(d, &s->control);
	const float px = edit_ml_pad_x(c, d);
	const float py = edit_ml_pad_y(c, d);
	const float line = ui_text_line_height(c, UI_FACE_BODY);
	float width = ui_maxf(1.0f, bounds.width - 2.0f * px);
	const float height = ui_maxf(0.0f, bounds.height - 2.0f * py);
	const float bar = (float)c->theme->metrics.scroll_bar;
	ld_sizef content;
	edit_ml_geo g;
	uint64_t key = ui_hash_bytes(s->text_hash, dd_view_of(&width, sizeof width));
	key = ui_hash_bytes(key, dd_view_of(&height, sizeof height));
	key = ui_hash_bytes(key, dd_view_of(&bar, sizeof bar));
	{
		const uint64_t more[4] = {s->line.revision, s->line.len, ui_font(c, UI_FACE_BODY), flags};
		key = ui_hash_bytes(key, dd_view_of(more, sizeof more)) | 1u;
	}
	if (s->laid_key == key)
	{
		width = s->laid_width;
		content = ui_sizef(width, s->laid_content);
	}
	else
	{
		content = ui_line_measure(c, &s->line, buffer, UI_FACE_BODY, flags, width);
		if (content.height > height)
		{
			width = ui_maxf(1.0f, width - bar);
			content = ui_line_measure(c, &s->line, buffer, UI_FACE_BODY, flags, width);
		}
		s->laid_key = key;
		s->laid_width = width;
		s->laid_content = content.height;
	}
	g.viewport = ui_rectf(bounds.x + px, bounds.y + py, width, height);
	g.content = content.height;
	if (set)
	{
		ui_scroller_set(&s->scroll, ui_sizef(width, content.height), ui_sizef(width, height), (uint8_t)UI_AXIS_Y);
		s->lines = line > 0.0f ? (uint32_t)(content.height / line + 0.5f) : 0;
	}
	g.box = ui_rectf(g.viewport.x, g.viewport.y - (float)s->scroll.offset.y, width, ui_maxf(content.height, height));
	return g;
}

static ld_rectf edit_ml_caret(ui_ctx* c, const ui_edit_state* s, dd_slice_u8 buffer, float width, float content)
{
	const dd_string text = ui_line_text(&s->line, buffer);
	const float line = ui_text_line_height(c, UI_FACE_BODY);
	const float scale = c->scale > 0.0f ? c->scale : 1.0f;
	const bool after_break = s->line.caret == text.len && text.len != 0 && text.p[text.len - 1] == '\n';
	if (text.len != 0 && !after_break)
	{
		const draw_text_layout* layout = ui_text_layout(c, UI_FACE_BODY, text, width, 0.0f, (uint32_t)UI_JUSTIFY_START,
		                                                true);
		float x = 0.0f;
		float top = 0.0f;
		float height = 0.0f;
		if (layout != NULL && ui_text_caret(layout, s->line.caret, &x, &top, &height))
		{
			return ui_rectf(x / scale, top / scale, 1.0f, height / scale);
		}
	}
	return ui_rectf(0.0f, ui_maxf(0.0f, (text.len != 0 ? content : line) - line), 1.0f, line);
}

static bool edit_ml_reveal_caret(ui_ctx* c, const ui_def* d, ui_edit_state* s)
{
	const edit_ml_geo g = edit_ml_geometry(c, d, s, s->control.bounds, true);
	const ld_rectf caret = edit_ml_caret(c, s, ui_def_buffer(c, d), g.viewport.width, g.content);
	if (ui_scroller_reveal(&s->scroll, caret))
	{
		ui_ctx_dirty(c);
		return true;
	}
	return false;
}

/* The search style's magnifier, at the left, and its button that clears it, at the right while it holds text. */
static ld_rectf edit_magnifier(const ui_ctx* c, ld_rectf b)
{
	float size = (float)c->theme->metrics.icon;
	return ui_rectf(b.x + (float)c->theme->metrics.pad_x * 0.75f, b.y + (b.height - size) * 0.5f, size, size);
}

static ld_rectf edit_clear(const ui_ctx* c, ld_rectf b)
{
	float size = (float)c->theme->metrics.icon;
	return ui_rectf(b.x + b.width - size - (float)c->theme->metrics.unit * 1.5f, b.y + (b.height - size) * 0.5f, size,
	                size);
}

static bool edit_clearable(const ui_ctx* c, const ui_def* d, const ui_edit_state* s)
{
	return d->style == UI_EDIT_SEARCH && s->line.len != 0 && (s->control.flags & UI_READ_ONLY) == 0 &&
	       !ui_ctx_disabled(c);
}

/* Where the text lies. */
static ld_rectf edit_box(ui_ctx* c, const ui_def* d, const ui_edit_state* s)
{
	const ui_metrics* m = &c->theme->metrics;
	ld_rectf b = s->control.bounds;
	float left = b.x + (float)m->pad_x;
	float right = b.x + b.width - (float)m->pad_x;
	if (d->style == UI_EDIT_SEARCH)
	{
		ld_rectf glass = edit_magnifier(c, b);
		left = glass.x + glass.width + (float)m->gap;
		if (edit_clearable(c, d, s))
		{
			right = edit_clear(c, b).x - (float)m->unit;
		}
	}
	return entry_line_box(c, b, left, right);
}

static const char* edit_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->style > UI_EDIT_PICK)
	{
		return "an edit's style is a UI_EDIT_*";
	}
	if (edit_is_multiline(d) && d->capacity < 2)
	{
		return "a multiline edit's buffer holds its text and a zero after it: two bytes at least";
	}
	return NULL;
}

static uint64_t edit_text_hash(dd_string text)
{
	return ui_hash_bytes(0, dd_string_bytes(text));
}

static void edit_remember_text(const ui_ctx* c, const ui_def* d, ui_edit_state* s)
{
	s->text_hash = edit_text_hash(edit_text(c, d, s));
}

static void edit_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_edit_state* s = (ui_edit_state*)state;
	ui_line_reset(&s->line, ui_def_buffer(c, d));
	edit_remember_text(c, d, s);
	s->completion = 0;
	ui_ctx_dirty(c);
}

static void edit_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_edit_state* s = (ui_edit_state*)state;
	const dd_string current = ui_def_text(c, d);
	if (current.len != s->line.len || edit_text_hash(current) != s->text_hash)
	{
		ui_line_reset(&s->line, ui_def_buffer(c, d));
		edit_remember_text(c, d, s);
		if (edit_is_multiline(d))
		{
			ui_ctx_relayout(c);
		}
	}
	ui_ctrl_live(&s->control, UI_INVALID, false);
	ui_ctx_dirty(c);
}

static void edit_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_edit_state* s = (const ui_edit_state*)state;
	if (edit_is_multiline(d))
	{
		const float px = edit_ml_pad_x(c, d);
		const float py = edit_ml_pad_y(c, d);
		const float line = ui_text_line_height(c, UI_FACE_BODY);
		const float width = isfinite(avail.width) ? ui_maxf(1.0f, avail.width - 2.0f * px) : 20.0f * line;
		const ld_sizef content = ui_line_measure(c, &s->line, ui_def_buffer(c, d), UI_FACE_BODY,
		                                         edit_line_flags(d, &s->control), width);
		*out = ui_sizef(width + 2.0f * px, ui_maxf(content.height, 3.0f * line) + 2.0f * py);
		return;
	}
	*out = ui_sizef((float)c->theme->metrics.control * 7.0f, (float)c->theme->metrics.control);
}

static void edit_arrange(ui_layout* l, const ui_def* d, void* state, ld_rectf bounds)
{
	if (edit_is_multiline(d))
	{
		(void)edit_ml_geometry(ui_layout_base(l), d, (ui_edit_state*)state, bounds, true);
	}
}

static void edit_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* theme = c->theme;
	const ui_theme* t = theme;
	ui_theme light;
	const bool force_light = (d->flags & UI_EDIT_LIGHT) != 0 && theme->dark != 0;
	ui_edit_state* s = (ui_edit_state*)state;
	ld_rectf b = s->control.bounds;
	bool disabled = ui_ctx_disabled(c);
	ui_color ink;
	if (edit_is_multiline(d))
	{
		const edit_ml_geo g = edit_ml_geometry(c, d, s, b, false);
		const ui_color border = ui_ctx_focused(c) ? theme->accent
		                                          : (ui_ctx_hot(c) ? theme->border_hover : theme->border);
		ui_paint_round(p, b, 0.0f, theme->edit);
		ui_paint_border(p, b, (float)theme->metrics.border, 0.0f, border);
		if (ui_paint_clip_push(p, g.viewport))
		{
			s->line.scroll = 0.0f;
			ui_line_paint(p, &s->line, ui_def_buffer(c, d), g.box, UI_FACE_BODY, edit_line_flags(d, &s->control),
			              disabled ? theme->text_disabled : theme->edit_text, ui_def_label(c, d));
			ui_paint_clip_pop(p);
		}
		ui_scroller_paint(p, &s->scroll, ui_rectf_inset(b, (float)theme->metrics.border));
		ui_paint_focus_ring(p, b, 0.0f);
		return;
	}
	if (force_light)
	{
		ui_theme_defaults(false, &light);
		light.metrics = theme->metrics;
		t = &light;
	}
	ink = disabled ? t->text_disabled : t->edit_text;
	entry_frame_theme(p, t, b, false);
	if (d->style == UI_EDIT_SEARCH)
	{
		ld_rectf glass = edit_magnifier(c, b);
		ui_color muted = disabled ? t->text_disabled : t->text_muted;
		if (d->icon != 0)
		{
			ui_paint_icon(p, glass, d->icon, UI_FACE_ICONS, muted);
		}
		else
		{
			ld_rectf ring = ui_rectf(glass.x + 1.0f, glass.y + 1.0f, glass.width * 0.62f, glass.height * 0.62f);
			float w = ui_maxf(1.0f, glass.width / 12.0f);
			ui_paint_border(p, ring, w * 1.5f, ring.width * 0.5f, muted);
			ui_paint_line(p, ui_pointf(ring.x + ring.width * 0.85f, ring.y + ring.height * 0.85f),
			              ui_pointf(glass.x + glass.width - 1.5f, glass.y + glass.height - 1.5f), w * 1.8f, muted);
		}
		if (edit_clearable(c, d, s))
		{
			ui_paint_cross(p, ui_rectf_inset(edit_clear(c, b), (float)t->metrics.unit), muted);
		}
	}
	ui_line_paint_theme(p, t, &s->line, ui_def_buffer(c, d), edit_box(c, d, s), UI_FACE_BODY,
	                    edit_line_flags(d, &s->control), ink, ui_def_label(c, d));
}

/* Whether the view takes text: not where it is required and empty, nor where UI_Q_VALIDATE refuses it. */
static bool edit_valid(ui_ctx* c, const ui_edit_state* s, dd_string text)
{
	ui_event q;
	const ui_reply* answer = NULL;
	if ((s->control.flags & UI_REQUIRED) != 0 && text.len == 0)
	{
		return false;
	}
	memset(&q, 0, sizeof q);
	q.type = UI_Q_VALIDATE;
	q.in.text = text;
	if (ui_query(c, &q, &answer) == UI_ANSWERED && answer != NULL)
	{
		return ui_answer_bool(answer, true);
	}
	return true;
}

/* Asks the view what the text may complete to, and lists it below the edit; closes the list where it says nothing.
   False where the view does not answer: it completes nothing. */
static bool edit_complete(ui_input_ctx* ic, const ui_def* d, ui_edit_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	ui_event q;
	const ui_reply* answer = NULL;
	size_t n = 0;
	bool answered;
	if ((s->control.flags & (UI_PASSWORD | UI_READ_ONLY)) != 0)
	{
		return false;
	}
	memset(&q, 0, sizeof q);
	q.type = UI_Q_COMPLETIONS;
	q.in.text = edit_text(c, d, s);
	s->asked_at = c->now;
	s->completion = 0;
	answered = ui_query(c, &q, &answer) == UI_ANSWERED;
	if (answered && answer != NULL)
	{
		n = ui_answer_choices(answer);
	}
	if (n == 0)
	{
		ui_popup_close(c);
		ui_ctx_dirty(c);
		return answered;
	}
	for (size_t i = 0; i < n && s->completion == 0; ++i)
	{
		if ((ui_answer_choice(answer, i).flags & UI_CHOICE_DEFAULT) != 0)
		{
			s->completion = (uint32_t)i + 1;
		}
	}
	if (ui_popup_list(ic, s->control.bounds, s->completion) != DD_OK)
	{
		s->completion = 0;
		return true; /* the window's popups are all open: the edit goes on without its list */
	}
	for (size_t i = 0; i < n; ++i)
	{
		ui_choice choice = ui_answer_choice(answer, i);
		if (ui_popup_add(ic, &choice) != DD_OK)
		{
			break;
		}
	}
	ui_ctx_dirty(c);
	return true;
}

/* The text changed as the user typed: the view hears it, a refusal is lifted once the text passes, and a path asks
   for its completions. */
static void edit_changed(ui_input_ctx* ic, const ui_def* d, ui_edit_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	dd_string text = edit_text(c, d, s);
	if ((s->control.live & UI_INVALID) != 0 && edit_valid(c, s, text))
	{
		ui_ctrl_live(&s->control, UI_INVALID, false);
	}
	ui_ctx_dirty(c);
	(void)ui_emit_text(ic, UI_EV_CHANGE, 0, edit_text(c, d, s));
	if (d->style == UI_EDIT_PATH || d->style == UI_EDIT_PICK || ui_popup_is_open(c))
	{
		(void)edit_complete(ic, d, s);
	}
}

/* Commits the text where the view takes it: UI_EV_COMMIT, with the item of the completion chosen (0: none); else it is
   marked refused and stays to be mended. */
static bool edit_commit_item(ui_input_ctx* ic, const ui_def* d, ui_edit_state* s, uint64_t item)
{
	ui_ctx* c = ui_input_base(ic);
	dd_string text = edit_text(c, d, s);
	ui_popup_close(c);
	ui_ctx_dirty(c);
	if (!edit_valid(c, s, text))
	{
		ui_ctrl_live(&s->control, UI_INVALID, true);
		return false;
	}
	ui_ctrl_live(&s->control, UI_INVALID, false);
	s->line.modified = 0;
	(void)ui_emit_text(ic, UI_EV_COMMIT, item, edit_text(c, d, s));
	return true;
}

static bool edit_commit(ui_input_ctx* ic, const ui_def* d, ui_edit_state* s)
{
	return edit_commit_item(ic, d, s, 0);
}

/* Replaces the whole text, as one step of its undo, and the view hears the change. */
static void edit_replace(ui_input_ctx* ic, const ui_def* d, ui_edit_state* s, dd_string text)
{
	ui_ctx* c = ui_input_base(ic);
	ui_line_set(&s->line, ui_def_buffer(c, d), ui_def_extra(c, d), text);
	edit_remember_text(c, d, s);
	s->line.modified = 1;
	edit_changed(ic, d, s);
}

/* The keys that work an open list stay with the edit: true where one was taken. Enter and Tab with no row chosen
   by the keyboard go on to the edit, which commits, or to the window, which moves the keyboard on. */
static bool edit_list_key(ui_input_ctx* ic, const ui_def* d, ui_edit_state* s, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	if (!ui_popup_is_open(c) || !ui_key_plain(in))
	{
		return false;
	}
	switch (in->key)
	{
	case UI_KEY_DOWN: return ui_popup_step(ic, 1);
	case UI_KEY_UP: return ui_popup_step(ic, -1);
	case UI_KEY_PAGE_DOWN: return ui_popup_step(ic, 8);
	case UI_KEY_PAGE_UP: return ui_popup_step(ic, -8);
	case UI_KEY_ENTER:
	case UI_KEY_TAB: return s->completion != 0 && ui_popup_choose(ic);
	case UI_KEY_ESCAPE:
		ui_popup_close(c);
		s->completion = 0;
		ui_ctx_dirty(c);
		return d->style != UI_EDIT_PICK;
	default: return false;
	}
}

static bool edit_ml_after(ui_input_ctx* ic, const ui_def* d, ui_edit_state* s, uint32_t did)
{
	ui_ctx* c = ui_input_base(ic);
	if ((did & (uint32_t)UI_LINE_CHANGED) != 0)
	{
		edit_remember_text(c, d, s);
		s->line.modified = 1;
		ui_ctx_relayout(c);
		(void)ui_emit_text(ic, (uint16_t)UI_EV_CHANGE, 0, edit_text(c, d, s));
	}
	if ((did & ((uint32_t)UI_LINE_CHANGED | (uint32_t)UI_LINE_MOVED)) != 0)
	{
		s->line.blink = c->now;
		if (edit_ml_reveal_caret(c, d, s) && (edit_line_flags(d, &s->control) & (uint32_t)UI_LINE_READ_ONLY) == 0)
		{
			const edit_ml_geo g = edit_ml_geometry(c, d, s, s->control.bounds, false);
			ui_line_ime(ic, &s->line, ui_def_buffer(c, d), g.box, UI_FACE_BODY, edit_line_flags(d, &s->control));
		}
		ui_ctx_dirty(c);
	}
	if ((did & (uint32_t)UI_LINE_COMMIT) != 0)
	{
		s->line.modified = 0;
		(void)ui_emit_text(ic, (uint16_t)UI_EV_COMMIT, 0, edit_text(c, d, s));
	}
	if ((did & (uint32_t)UI_LINE_CANCEL) != 0)
	{
		(void)ui_emit(ic, (uint16_t)UI_EV_CANCEL, 0);
	}
	return (did & (uint32_t)UI_LINE_TAKEN) != 0;
}

static bool edit_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_edit_state* s = (ui_edit_state*)state;
	uint32_t flags = edit_line_flags(d, &s->control);
	uint32_t did;
	if (ui_ctx_disabled(c))
	{
		return false;
	}
	if (edit_is_multiline(d))
	{
		const ld_rectf bars = ui_rectf_inset(s->control.bounds, (float)c->theme->metrics.border);
		const edit_ml_geo g = edit_ml_geometry(c, d, s, s->control.bounds, true);
		const uint16_t mods = (uint16_t)(in->mods & UI_MOD_MASK);
		switch (in->kind)
		{
		case UI_IN_WHEEL:
		case UI_IN_POINTER_DOWN:
		case UI_IN_POINTER_MOVE:
		case UI_IN_POINTER_UP:
			if (ui_scroller_input(ic, &s->scroll, bars, in))
			{
				ui_ctx_dirty(c);
				return true;
			}
			if (in->kind == (uint16_t)UI_IN_WHEEL)
			{
				return false;
			}
			if (in->kind == (uint16_t)UI_IN_POINTER_MOVE)
			{
				ui_input_cursor(ic, UI_CURSOR_TEXT);
			}
			if (in->kind == (uint16_t)UI_IN_POINTER_DOWN)
			{
				ui_input_focus(ic);
			}
			break;
		case UI_IN_CAPTURE_LOST:
			if (ui_scroller_input(ic, &s->scroll, bars, in))
			{
				ui_ctx_dirty(c);
			}
			break;
		case UI_IN_FOCUS:
			if (in->value == 0)
			{
				/* The line lets go of a composition: its text stays, and what is typed next does not replace it. */
				(void)ui_line_input(ic, &s->line, ui_def_buffer(c, d), ui_def_extra(c, d), g.box, UI_FACE_BODY, flags,
				                    in);
			}
			if (in->value == 0 && s->line.modified != 0)
			{
				s->line.modified = 0;
				(void)ui_emit_text(ic, (uint16_t)UI_EV_COMMIT, 0, edit_text(c, d, s));
			}
			if (in->value != 0)
			{
				(void)edit_ml_reveal_caret(c, d, s);
				if ((flags & (uint32_t)UI_LINE_READ_ONLY) == 0)
				{
					const edit_ml_geo revealed = edit_ml_geometry(c, d, s, s->control.bounds, false);
					ui_line_ime(ic, &s->line, ui_def_buffer(c, d), revealed.box, UI_FACE_BODY, flags);
				}
			}
			s->line.blink = c->now;
			ui_ctx_dirty(c);
			return false;
		case UI_IN_KEY_DOWN:
			if (in->key == (uint16_t)UI_KEY_ENTER && (mods == (uint16_t)UI_MOD_CTRL || mods == (uint16_t)UI_MOD_META))
			{
				s->line.modified = 0;
				(void)ui_emit_text(ic, (uint16_t)UI_EV_COMMIT, 0, edit_text(c, d, s));
				return true;
			}
			break;
		default: break;
		}
		did = ui_line_input(ic, &s->line, ui_def_buffer(c, d), ui_def_extra(c, d), g.box, UI_FACE_BODY, flags, in);
		if (edit_ml_after(ic, d, s, did))
		{
			return true;
		}
		if (in->kind == (uint16_t)UI_IN_KEY_DOWN &&
		    (in->key == (uint16_t)UI_KEY_PAGE_UP || in->key == (uint16_t)UI_KEY_PAGE_DOWN) && ui_key_plain(in) &&
		    ui_scroller_input(ic, &s->scroll, bars, in))
		{
			ui_ctx_dirty(c);
			return true;
		}
		return false;
	}
	if (in->kind == UI_IN_WHEEL)
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			ui_popup_close(c);
			s->completion = 0;
			(void)ui_line_input(ic, &s->line, ui_def_buffer(c, d), ui_def_extra(c, d), edit_box(c, d, s), UI_FACE_BODY,
			                    flags, in);
			if (s->line.modified != 0)
			{
				(void)edit_commit(ic, d, s);
			}
		}
		else
		{
			if (in->via == UI_VIA_KEY || c->via == UI_VIA_KEY)
			{
				s->line.anchor = 0;
				s->line.caret = s->line.len;
			}
			if ((flags & UI_LINE_READ_ONLY) == 0)
			{
				ui_line_ime(ic, &s->line, ui_def_buffer(c, d), edit_box(c, d, s), UI_FACE_BODY, flags);
			}
		}
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_DOWN:
		if (in->button == UI_POINTER_LEFT && edit_clearable(c, d, s) &&
		    ld_rectf_contains(edit_clear(c, s->control.bounds), in->at))
		{
			ui_input_focus(ic);
			edit_replace(ic, d, s, ui_ctrl_empty());
			return true;
		}
		ui_input_focus(ic);
		break;
	case UI_IN_POINTER_MOVE:
		if (ld_rectf_contains(edit_box(c, d, s), in->at))
		{
			ui_input_cursor(ic, UI_CURSOR_TEXT);
		}
		break;
	case UI_IN_KEY_DOWN:
		if (edit_list_key(ic, d, s, in))
		{
			return true;
		}
		if (ui_key_chord(in) == (uint16_t)(UI_MOD_CTRL | UI_KEY_SPACE) ||
		    (in->key == UI_KEY_DOWN && ui_key_plain(in) && !ui_popup_is_open(c)))
		{
			/* Down that finds no completions goes on to the view as UI_EV_KEY, as Up does: a list of its own under
			   the edit can follow both. */
			return edit_complete(ic, d, s) || in->key != UI_KEY_DOWN;
		}
		break;
	default: break;
	}
	did = ui_line_input(ic, &s->line, ui_def_buffer(c, d), ui_def_extra(c, d), edit_box(c, d, s), UI_FACE_BODY, flags,
	                    in);
	if ((did & UI_LINE_CHANGED) != 0)
	{
		edit_remember_text(c, d, s);
		s->line.modified = 1;
		edit_changed(ic, d, s);
	}
	if ((did & UI_LINE_COMMIT) != 0)
	{
		(void)edit_commit(ic, d, s);
	}
	if ((did & UI_LINE_CANCEL) != 0)
	{
		if (ui_popup_is_open(c))
		{
			ui_popup_close(c);
		}
		else
		{
			s->line.modified = 0; /* a cancelled edit is not committed when the keyboard leaves it */
			(void)ui_emit(ic, UI_EV_CANCEL, 0);
		}
	}
	if ((did & (UI_LINE_CHANGED | UI_LINE_MOVED)) != 0)
	{
		ui_ctx_dirty(c);
	}
	return (did & UI_LINE_TAKEN) != 0;
}

static bool edit_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_edit_state* s = (ui_edit_state*)state;
	uint32_t did = ui_line_command(ic, &s->line, ui_def_buffer(c, d), ui_def_extra(c, d),
	                               edit_line_flags(d, &s->control), command, run);
	if (!run)
	{
		return did != 0;
	}
	if (edit_is_multiline(d))
	{
		return edit_ml_after(ic, d, s, did | (did != 0 ? (uint32_t)UI_LINE_TAKEN : 0u));
	}
	if ((did & UI_LINE_CHANGED) != 0)
	{
		edit_remember_text(c, d, s);
		s->line.modified = 1;
		edit_changed(ic, d, s);
	}
	if ((did & (UI_LINE_CHANGED | UI_LINE_MOVED)) != 0)
	{
		ui_ctx_dirty(c);
	}
	return did != 0;
}

static void edit_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	(void)key;
	if (edit_is_multiline(d))
	{
		(void)edit_ml_reveal_caret(c, d, (ui_edit_state*)state);
	}
}

static void edit_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                       const ui_choice* choice)
{
	ui_ctx* c = ui_input_base(ic);
	ui_edit_state* s = (ui_edit_state*)state;
	uint64_t item;
	bool whole;
	switch (news)
	{
	case UI_POPUP_CHOSEN:
		s->completion = 0;
		if (choice == NULL)
		{
			break;
		}
		ui_line_set(&s->line, ui_def_buffer(c, d), ui_def_extra(c, d), choice->text);
		edit_remember_text(c, d, s);
		s->line.modified = 1;
		ui_ctx_dirty(c);
		/* What the view does as it hears the choice may close the list that holds it. */
		item = choice->item;
		whole = d->style != UI_EDIT_PATH || (choice->flags & UI_CHOICE_WHOLE) != 0;
		(void)ui_emit_text(ic, UI_EV_CHANGE, item, edit_text(c, d, s));
		if (whole)
		{
			(void)edit_commit_item(ic, d, s, item);
		}
		else
		{
			(void)edit_complete(ic, d, s);
		}
		break;
	case UI_POPUP_HOT: s->completion = row + 1; break;
	case UI_POPUP_DISMISSED:
		s->completion = 0;
		ui_ctx_dirty(c);
		break;
	default: break;
	}
}

static void edit_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_edit_state* s = (const ui_edit_state*)state;
	const uint64_t flags = s->control.flags;
	if ((flags & UI_PASSWORD) != 0 && !edit_is_multiline(d))
	{
		node->state |= UI_STATE_PASSWORD;
	}
	else
	{
		node->text = edit_text(c, d, s);
	}
	if (edit_is_multiline(d))
	{
		node->state |= UI_STATE_MULTILINE;
		if (s->scroll.content.height > (double)s->scroll.viewport.height)
		{
			node->state |= UI_STATE_SCROLLABLE;
			node->actions |= UI_CAN_SCROLL;
		}
	}
	if ((flags & UI_READ_ONLY) != 0)
	{
		node->state |= UI_STATE_READ_ONLY;
	}
	else
	{
		node->actions |= UI_CAN_SET_TEXT;
	}
	if ((flags & UI_REQUIRED) != 0)
	{
		node->state |= UI_STATE_REQUIRED;
	}
	if ((s->control.live & UI_INVALID) != 0)
	{
		ui_event q;
		const ui_reply* answer = NULL;
		node->state |= UI_STATE_INVALID;
		memset(&q, 0, sizeof q);
		q.type = UI_Q_VALIDATE;
		q.in.text = edit_text(c, d, s);
		if (ui_query(c, &q, &answer) == UI_ANSWERED && answer != NULL)
		{
			node->hint = entry_keep(c, ui_answer_text(answer));
		}
	}
	if (ui_popup_is_open(c))
	{
		node->state |= UI_STATE_EXPANDED;
	}
	node->actions |= UI_CAN_FOCUS;
}

static dd_status edit_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_edit_state* s = (ui_edit_state*)state;
	if (action->kind == UI_DO_FOCUS)
	{
		ui_input_focus(ic);
		return DD_OK;
	}
	if (edit_is_multiline(d) && action->kind == UI_DO_SCROLL)
	{
		(void)edit_ml_geometry(c, d, s, s->control.bounds, true);
		if (ui_scroller_by(&s->scroll, action->delta))
		{
			ui_ctx_dirty(c);
		}
		return DD_OK;
	}
	if (action->kind == UI_DO_EXPAND && !edit_is_multiline(d))
	{
		(void)edit_complete(ic, d, s);
		return ui_popup_is_open(c) ? DD_OK : DD_NOT_FOUND;
	}
	if (action->kind != UI_DO_SET_TEXT)
	{
		return DD_UNSUPPORTED;
	}
	if ((s->control.flags & UI_READ_ONLY) != 0 || ui_ctx_disabled(c))
	{
		return DD_ACCESS_DENIED;
	}
	if (!txt_utf8_valid(action->text))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (edit_is_multiline(d))
	{
		const dd_slice_u8 buffer = ui_def_buffer(c, d);
		dd_string text;
		ui_line_set(&s->line, buffer, ui_def_extra(c, d), action->text);
		text = ui_line_text(&s->line, buffer);
		s->text_hash = edit_text_hash(text);
		ui_ctx_relayout(c);
		ui_ctx_dirty(c);
		(void)ui_emit_text(ic, (uint16_t)UI_EV_CHANGE, 0, text);
		s->line.modified = 0;
		(void)ui_emit_text(ic, (uint16_t)UI_EV_COMMIT, 0, text);
		return DD_OK;
	}
	edit_replace(ic, d, s, action->text);
	return edit_commit(ic, d, s) ? DD_OK : DD_INVALID_ARGUMENT;
}

static void edit_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_popup_close(c);
}

static const ui_kind_ops edit_ops = {
	.kind = UI_EDIT,
	.state_size = sizeof(ui_edit_state),
	.state_align = _Alignof(ui_edit_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_BUFFER | UI_KIND_HOVER | UI_KIND_WHEEL | UI_KIND_TEXT_INPUT,
	.role = UI_ROLE_EDIT,
	.check = edit_check,
	.init = edit_init,
	.update = edit_update,
	.measure = edit_measure,
	.arrange = edit_arrange,
	.paint = edit_paint,
	.input = edit_input,
	.command = edit_command,
	.popup = edit_popup,
	.reveal = edit_reveal,
	.snapshot = edit_snapshot,
	.act = edit_act,
	.close = edit_close,
};

const ui_kind_ops* ui_ops_edit(void)
{
	return &edit_ops;
}

/* ---- UI_NUMBER ---------------------------------------------------------------------------------------------- */

static bool number_ranged(const ui_def* d)
{
	return d->max > d->min;
}

/* The decimals the step has, which the value is written to; -1 for no step: up to six, with no zeros after. */
static int32_t number_digits(const ui_def* d)
{
	double step = d->step;
	int32_t digits = 0;
	if (!(step > 0.0))
	{
		return -1;
	}
	while (digits < 6 && fabs(step - floor(step + 0.5)) > 1e-9 * (step > 1.0 ? step : 1.0))
	{
		step *= 10.0;
		digits += 1;
	}
	return digits;
}

/* A value held to the range and put on a step, from min (or 0 where it has no range). */
static double number_snap(const ui_def* d, double value)
{
	double base = number_ranged(d) ? d->min : 0.0;
	if (isnan(value))
	{
		value = base;
	}
	if (d->step > 0.0)
	{
		value = base + floor((value - base) / d->step + 0.5) * d->step;
	}
	if (number_ranged(d))
	{
		value = ui_clampd(value, d->min, d->max);
	}
	return value == 0.0 ? 0.0 : value;
}

static dd_slice_u8 number_buffer(ui_number_state* s)
{
	return dd_slice_of(s->text, sizeof s->text);
}

/* Writes the value as text, the caret at its end, and drops what was being typed. */
static void number_show(ui_number_state* s, const ui_def* d)
{
	uint8_t storage[TXT_NUMBER_DOUBLE_TEXT_MAX];
	dd_string text = ui_ctrl_empty();
	size_t n;
	if (txt_number_double_text(s->value, number_digits(d), dd_slice_u8_make(storage, sizeof storage), &text) != DD_OK)
	{
		text = ui_ctrl_empty();
	}
	n = text.len < sizeof s->text - 1 ? text.len : sizeof s->text - 1;
	if (n != 0)
	{
		memcpy(s->text, text.p, n);
	}
	s->text[n] = '\0';
	ui_line_reset(&s->line, number_buffer(s));
	s->editing = 0;
	ui_ctrl_live(&s->control, UI_INVALID, false);
}

/* The number text names, white space round it and a plus sign before it allowed. */
static bool number_parse(dd_string text, double* out)
{
	text = txt_str_trim(text);
	if (text.len != 0 && text.p[0] == '+')
	{
		text = ld_string_sub(text, 1, text.len - 1);
	}
	return text.len != 0 && txt_number_parse_double(text, out);
}

/* The spin buttons, a column at the right: the upper steps up, the lower down. */
static ld_rectf number_spin(const ui_ctx* c, ld_rectf b)
{
	float w = ui_minf((float)c->theme->metrics.icon + (float)c->theme->metrics.unit, b.width * 0.5f);
	return ui_rectf(b.x + b.width - w, b.y, w, b.height);
}

static uint8_t number_spin_at(const ui_ctx* c, const ui_def* d, ld_rectf b, ld_pointf at)
{
	ld_rectf spin = number_spin(c, b);
	if (d->style != UI_NUMBER_SPIN || !ld_rectf_contains(spin, at))
	{
		return 0;
	}
	return at.y < spin.y + spin.height * 0.5f ? 1 : 2;
}

static ld_rectf number_box(ui_ctx* c, const ui_def* d, ld_rectf b)
{
	float right = d->style == UI_NUMBER_SPIN ? number_spin(c, b).x - (float)c->theme->metrics.unit
	                                         : b.x + b.width - (float)c->theme->metrics.pad_x;
	return entry_line_box(c, b, b.x + (float)c->theme->metrics.pad_x, right);
}

static const char* number_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->style > UI_NUMBER_PLAIN)
	{
		return "a number's style is UI_NUMBER_SPIN or UI_NUMBER_PLAIN";
	}
	if (!isfinite(d->min) || !isfinite(d->max) || !isfinite(d->step))
	{
		return "a number's min, max and step are finite";
	}
	if ((d->min != 0.0 || d->max != 0.0) && !(d->max > d->min))
	{
		return "a number's max is above its min";
	}
	if (!(d->step >= 0.0))
	{
		return "a number's step is not negative";
	}
	return NULL;
}

static void number_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_number_state* s = (ui_number_state*)state;
	s->value = number_snap(d, s->value);
	s->spin = 0;
	s->spinning = 0;
	number_show(s, d);
	ui_ctx_dirty(c);
}

/* The application wrote the value, or something beside it: a held spin button goes on from there, to its commit. */
static void number_update(ui_ctx* c, const ui_def* d, void* state)
{
	ui_number_state* s = (ui_number_state*)state;
	s->value = number_snap(d, s->value);
	number_show(s, d);
	ui_ctx_dirty(c);
}

static void number_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	(void)d;
	(void)state;
	(void)avail;
	*out = ui_sizef((float)c->theme->metrics.control * 4.0f, (float)c->theme->metrics.control);
}

static void number_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	ui_number_state* s = (ui_number_state*)state;
	ld_rectf b = s->control.bounds;
	bool disabled = ui_ctx_disabled(c);
	entry_frame(p, b, false);
	if (d->style == UI_NUMBER_SPIN)
	{
		ld_rectf spin = number_spin(c, b);
		ld_rectf up = ui_rectf(spin.x, spin.y, spin.width, spin.height * 0.5f);
		ld_rectf down = ui_rectf(spin.x, spin.y + spin.height * 0.5f, spin.width, spin.height * 0.5f);
		ui_color ink = disabled ? t->text_disabled : t->text_muted;
		bool hot = ui_ctx_hot(c) && !disabled;
		if (hot && s->spin != 0)
		{
			ui_paint_round(p, ui_rectf_inset(s->spin == 1 ? up : down, 1.0f), (float)t->metrics.radius,
			               s->spinning == s->spin ? t->button_pressed : t->button_hover);
		}
		ui_paint_chevron(p, ui_rectf_inset(up, up.height * 0.22f), UI_TOP, hot && s->spin == 1 ? t->text : ink);
		ui_paint_chevron(p, ui_rectf_inset(down, down.height * 0.22f), UI_BOTTOM, hot && s->spin == 2 ? t->text : ink);
	}
	ui_line_paint(p, &s->line, number_buffer(s), number_box(c, d, b), UI_FACE_BODY,
	              UI_LINE_NUMERIC | ((s->control.flags & UI_READ_ONLY) != 0 ? (uint32_t)UI_LINE_READ_ONLY : 0u),
	              disabled ? t->text_disabled : t->edit_text, ui_def_label(c, d));
}

/* The value set by the user: shown, and heard as UI_EV_CHANGE where it moved, and UI_EV_COMMIT where it is done. */
static void number_set(ui_input_ctx* ic, const ui_def* d, ui_number_state* s, double value, bool commit)
{
	ui_ctx* c = ui_input_base(ic);
	bool moved;
	value = number_snap(d, value);
	moved = value != s->value;
	s->value = value;
	number_show(s, d);
	ui_ctx_dirty(c);
	if (moved)
	{
		(void)ui_emit_number(ic, UI_EV_CHANGE, 0, value);
	}
	if (commit)
	{
		(void)ui_emit_number(ic, UI_EV_COMMIT, 0, value);
	}
}

/* Steps by steps of the row's step (1 where it has none), from what is typed where that is a number. */
static void number_step(ui_input_ctx* ic, const ui_def* d, ui_number_state* s, double steps, bool commit)
{
	double from = s->value;
	double typed;
	if (s->editing != 0 && number_parse(ui_line_text(&s->line, number_buffer(s)), &typed))
	{
		from = number_snap(d, typed);
	}
	number_set(ic, d, s, from + steps * (d->step > 0.0 ? d->step : 1.0), commit);
}

/* What was typed, committed: a number is held to the range and step; anything else is marked refused. */
static bool number_commit(ui_input_ctx* ic, const ui_def* d, ui_number_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	double value;
	if (!number_parse(ui_line_text(&s->line, number_buffer(s)), &value))
	{
		ui_ctrl_live(&s->control, UI_INVALID, true);
		ui_ctx_dirty(c);
		return false;
	}
	number_set(ic, d, s, value, true);
	return true;
}

static bool number_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_number_state* s = (ui_number_state*)state;
	ld_rectf b = s->control.bounds;
	bool read_only = (s->control.flags & UI_READ_ONLY) != 0;
	uint32_t flags = UI_LINE_NUMERIC | (read_only ? (uint32_t)UI_LINE_READ_ONLY : 0u);
	uint32_t did;
	bool pass_on = false;
	if (in->kind == UI_IN_CAPTURE_LOST)
	{
		if (s->spinning != 0)
		{
			s->spinning = 0;
			number_set(ic, d, s, s->value, true);
		}
		return true;
	}
	if (ui_ctx_disabled(c))
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			if (s->editing != 0 && !number_commit(ic, d, s))
			{
				number_show(s, d);
			}
		}
		else
		{
			if (in->via == UI_VIA_KEY || c->via == UI_VIA_KEY)
			{
				s->line.anchor = 0;
				s->line.caret = s->line.len;
			}
			if (!read_only)
			{
				ui_line_ime(ic, &s->line, number_buffer(s), number_box(c, d, b), UI_FACE_BODY, flags);
			}
		}
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_MOVE:
	{
		uint8_t spin = number_spin_at(c, d, b, in->at);
		if (spin != s->spin)
		{
			s->spin = spin;
			ui_ctx_dirty(c);
		}
		if (s->spinning != 0)
		{
			return true;
		}
		if (spin == 0 && ld_rectf_contains(number_box(c, d, b), in->at))
		{
			ui_input_cursor(ic, UI_CURSOR_TEXT);
		}
		break;
	}
	case UI_IN_POINTER_DOWN:
	{
		uint8_t spin = number_spin_at(c, d, b, in->at);
		ui_input_focus(ic);
		if (in->button == UI_POINTER_LEFT && spin != 0 && !read_only)
		{
			s->spin = spin;
			s->spinning = spin;
			s->repeat_at = c->now + number_delay;
			ui_ctx_wake(c, s->repeat_at);
			ui_input_capture(ic);
			number_step(ic, d, s, spin == 1 ? 1.0 : -1.0, false);
			return true;
		}
		break;
	}
	case UI_IN_POINTER_UP:
		if (in->button == UI_POINTER_LEFT && s->spinning != 0)
		{
			s->spinning = 0;
			ui_input_release(ic);
			number_set(ic, d, s, s->value, true);
			return true;
		}
		break;
	case UI_IN_CAPTURE_LOST: return true;
	case UI_IN_WHEEL:
		if (!ui_ctx_focused(c) || read_only || in->delta.y == 0.0f)
		{
			return false;
		}
		number_step(ic, d, s, in->delta.y < 0.0f ? 1.0 : -1.0, true);
		return true;
	case UI_IN_KEY_DOWN:
		if (ui_key_plain(in) && !read_only)
		{
			switch (in->key)
			{
			case UI_KEY_UP: number_step(ic, d, s, 1.0, true); return true;
			case UI_KEY_DOWN: number_step(ic, d, s, -1.0, true); return true;
			case UI_KEY_PAGE_UP: number_step(ic, d, s, (double)NUMBER_PAGE, true); return true;
			case UI_KEY_PAGE_DOWN: number_step(ic, d, s, -(double)NUMBER_PAGE, true); return true;
			default: break;
			}
		}
		break;
	default: break;
	}
	did = ui_line_input(ic, &s->line, number_buffer(s), dd_slice_u8_make(NULL, 0), number_box(c, d, b), UI_FACE_BODY,
	                    flags, in);
	if ((did & UI_LINE_CHANGED) != 0)
	{
		s->editing = 1;
		s->line.modified = 1;
	}
	if ((did & UI_LINE_COMMIT) != 0)
	{
		/* Enter goes on to the view once the number stands, for its default button; a refused one keeps it. */
		pass_on = number_commit(ic, d, s) && in->kind == (uint16_t)UI_IN_KEY_DOWN && in->key == (uint16_t)UI_KEY_ENTER;
	}
	if ((did & UI_LINE_CANCEL) != 0)
	{
		if (s->editing != 0)
		{
			number_show(s, d);
		}
		else
		{
			(void)ui_emit(ic, UI_EV_CANCEL, 0);
		}
	}
	if ((did & (UI_LINE_CHANGED | UI_LINE_MOVED | UI_LINE_CANCEL)) != 0)
	{
		ui_ctx_dirty(c);
	}
	return !pass_on && (did & UI_LINE_TAKEN) != 0;
}

static bool number_command(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t command, bool run)
{
	ui_ctx* c = ui_input_base(ic);
	ui_number_state* s = (ui_number_state*)state;
	uint32_t flags = UI_LINE_NUMERIC | ((s->control.flags & UI_READ_ONLY) != 0 ? (uint32_t)UI_LINE_READ_ONLY : 0u);
	uint32_t did = ui_line_command(ic, &s->line, number_buffer(s), dd_slice_u8_make(NULL, 0), flags, command, run);
	(void)d;
	if (run && (did & UI_LINE_CHANGED) != 0)
	{
		s->editing = 1;
		s->line.modified = 1;
	}
	if (run && did != 0)
	{
		ui_ctx_dirty(c);
	}
	return did != 0;
}

/* A held spin button steps again each repeat, and the view hears UI_EV_CHANGE as it moves; what it reached is committed
   when it is let go. */
static bool number_tick(ui_ctx* c, const ui_def* d, void* state, double now)
{
	ui_number_state* s = (ui_number_state*)state;
	if (s->spinning == 0)
	{
		return false;
	}
	if (ui_ctx_disabled(c) || (s->control.flags & UI_READ_ONLY) != 0)
	{
		s->spinning = 0;
		ui_ctx_dirty(c);
		return false;
	}
	if (now >= s->repeat_at)
	{
		double was = s->value;
		s->value = number_snap(d, s->value + (s->spinning == 1 ? 1.0 : -1.0) * (d->step > 0.0 ? d->step : 1.0));
		number_show(s, d);
		s->repeat_at = now + number_repeat;
		ui_ctx_dirty(c);
		if (s->value != was)
		{
			ui_event e;
			memset(&e, 0, sizeof e);
			e.type = UI_EV_CHANGE;
			e.in.number = s->value;
			ui_ctx_post(c, &e);
		}
	}
	ui_ctx_wake(c, s->repeat_at);
	return true;
}

static void number_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	const ui_number_state* s = (const ui_number_state*)state;
	(void)sc;
	node->value = s->value;
	if (number_ranged(d))
	{
		node->min = d->min;
		node->max = d->max;
	}
	node->text = dd_string_make((const uint8_t*)s->text, s->line.len);
	if ((s->control.live & UI_INVALID) != 0)
	{
		node->state |= UI_STATE_INVALID;
	}
	if ((s->control.flags & UI_READ_ONLY) != 0)
	{
		node->state |= UI_STATE_READ_ONLY;
	}
	else
	{
		node->actions |= UI_CAN_SET_VALUE | UI_CAN_SET_TEXT;
	}
	node->actions |= UI_CAN_FOCUS;
}

static dd_status number_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_number_state* s = (ui_number_state*)state;
	double value;
	if (action->kind != UI_DO_SET_VALUE && action->kind != UI_DO_SET_TEXT)
	{
		return DD_UNSUPPORTED;
	}
	if ((s->control.flags & UI_READ_ONLY) != 0 || ui_ctx_disabled(ui_input_base(ic)))
	{
		return DD_ACCESS_DENIED;
	}
	if (action->kind == UI_DO_SET_TEXT)
	{
		if (!number_parse(action->text, &value))
		{
			return DD_INVALID_ARGUMENT;
		}
	}
	else
	{
		value = action->number;
	}
	if (!isfinite(value))
	{
		return DD_INVALID_ARGUMENT;
	}
	number_set(ic, d, s, value, true);
	return DD_OK;
}

static const ui_kind_ops number_ops = {
	.kind = UI_NUMBER,
	.state_size = sizeof(ui_number_state),
	.state_align = _Alignof(ui_number_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS | UI_KIND_WHEEL | UI_KIND_TEXT_INPUT,
	.role = UI_ROLE_SPIN_BOX,
	.check = number_check,
	.init = number_init,
	.update = number_update,
	.measure = number_measure,
	.paint = number_paint,
	.input = number_input,
	.command = number_command,
	.tick = number_tick,
	.snapshot = number_snapshot,
	.act = number_act,
};

const ui_kind_ops* ui_ops_number(void)
{
	return &number_ops;
}

/* ---- UI_DROPDOWN -------------------------------------------------------------------------------------------- */

static bool dropdown_bound(const ui_dropdown_state* s)
{
	return s->bound != 0 || (s->binding.records != NULL && s->binding.fields != NULL);
}

static uint32_t dropdown_count(const ui_def* d, const ui_dropdown_state* s)
{
	return dropdown_bound(s) ? ui_binding_count(&s->binding) : d->children;
}

/* Choice i: its text, written into storage where its & is read, its key - a static choice's id, a record's key - and
   whether it may be chosen. */
static dd_string dropdown_choice(const ui_ctx* c, const ui_def* d, const ui_dropdown_state* s, uint32_t i,
                                 dd_slice_u8 storage, uint64_t* key, bool* enabled)
{
	*key = 0;
	*enabled = true;
	if (dropdown_bound(s))
	{
		const ui_field* title = ui_binding_field(&s->binding, UI_USE_TITLE, 0);
		const uint8_t* record;
		if (i >= ui_binding_count(&s->binding))
		{
			return ui_ctrl_empty();
		}
		record = ui_binding_at(&s->binding, ui_binding_record(&s->binding, i));
		*key = ui_record_key(&s->binding, record);
		return title != NULL ? ui_field_string(c, &s->binding, title, record) : ui_ctrl_empty();
	}
	{
		uint32_t row = ui_def_child(ui_def_list_make(c->defs, c->count), c->row, i);
		if (row >= c->count)
		{
			return ui_ctrl_empty();
		}
		*key = c->defs[row].id;
		*enabled = (c->defs[row].flags & UI_DISABLED) == 0;
		(void)d;
		return entry_label(c, &c->defs[row], storage);
	}
}

/* The position of the choice the state holds, or the count for none. */
static uint32_t dropdown_index(const ui_ctx* c, const ui_def* d, const ui_dropdown_state* s)
{
	if (dropdown_bound(s))
	{
		uint32_t at = ui_binding_find(&s->binding, s->key, s->value);
		return at != UINT32_MAX ? at : ui_binding_count(&s->binding);
	}
	{
		uint32_t row = ui_def_choice(ui_def_list_make(c->defs, c->count), c->row, s->value);
		uint32_t n;
		for (n = 0; n < d->children; ++n)
		{
			if (ui_def_child(ui_def_list_make(c->defs, c->count), c->row, n) == row)
			{
				return n;
			}
		}
		return d->children;
	}
}

static ld_rectf dropdown_chevron(const ui_ctx* c, ld_rectf b)
{
	float w = (float)c->theme->metrics.icon * 0.75f;
	return ui_rectf(b.x + b.width - (float)c->theme->metrics.pad_x - w, b.y + (b.height - w) * 0.5f, w, w);
}

static const char* dropdown_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	for (uint32_t n = 0; n < d->children; ++n)
	{
		uint32_t r = ui_def_child(ui_def_list_make(k->defs, k->count), k->row, n);
		if (r >= k->count || k->defs[r].kind != UI_LABEL || k->defs[r].id == 0)
		{
			return "a dropdown's choices are UI_LABEL rows, each with its id";
		}
	}
	return NULL;
}

static void dropdown_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void dropdown_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_metrics* m = &c->theme->metrics;
	const ui_dropdown_state* s = (const ui_dropdown_state*)state;
	uint32_t n = dropdown_count(d, s);
	float widest = (float)m->control * 3.0f;
	uint8_t storage[ENTRY_LABEL];
	(void)avail;
	if (n > DROPDOWN_MEASURED)
	{
		n = DROPDOWN_MEASURED;
	}
	for (uint32_t i = 0; i < n; ++i)
	{
		uint64_t key;
		bool enabled;
		dd_string text = dropdown_choice(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &key, &enabled);
		widest = ui_maxf(widest, ui_text_size(c, UI_FACE_BODY, text, INFINITY, false).width);
	}
	*out = ui_sizef(widest + 2.0f * (float)m->pad_x + (float)m->gap + (float)m->icon * 0.75f, (float)m->control);
}

static void dropdown_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_dropdown_state* s = (const ui_dropdown_state*)state;
	ld_rectf b = s->control.bounds;
	ld_rectf chevron = dropdown_chevron(c, b);
	bool disabled = ui_ctx_disabled(c);
	uint32_t at = dropdown_index(c, d, s);
	uint8_t storage[ENTRY_LABEL];
	dd_string text;
	ui_color ink = disabled ? t->text_disabled : t->button_text;
	uint64_t key;
	bool enabled;
	entry_frame(p, b, true);
	if (at < dropdown_count(d, s))
	{
		text = dropdown_choice(c, d, s, at, dd_slice_u8_make(storage, sizeof storage), &key, &enabled);
	}
	else
	{
		text = entry_label(c, d, dd_slice_u8_make(storage, sizeof storage));
		ink = disabled ? t->text_disabled : t->placeholder;
	}
	(void)ui_paint_text(p, entry_line_box(c, b, b.x + (float)t->metrics.pad_x, chevron.x - (float)t->metrics.gap),
	                    UI_FACE_BODY, text, ink, UI_JUSTIFY_START, false);
	ui_paint_chevron(p, chevron, ui_popup_is_open(c) ? UI_TOP : UI_BOTTOM, disabled ? t->text_disabled : t->text_muted);
}

/* Chooses choice i: the state holds it, and the view hears UI_EV_SELECT - in.value the choice's id, or its position
   among the records, and item its key - where it changed. */
static void dropdown_select(ui_input_ctx* ic, const ui_def* d, ui_dropdown_state* s, uint32_t i)
{
	ui_ctx* c = ui_input_base(ic);
	uint8_t storage[ENTRY_LABEL];
	uint64_t key;
	bool enabled;
	uint32_t value;
	if (i >= dropdown_count(d, s))
	{
		return;
	}
	(void)dropdown_choice(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &key, &enabled);
	if (!enabled)
	{
		return;
	}
	value = dropdown_bound(s) ? i : (uint32_t)key;
	ui_ctx_dirty(c);
	if (value == s->value && (!dropdown_bound(s) || key == s->key))
	{
		return;
	}
	s->value = value;
	s->key = dropdown_bound(s) ? key : 0;
	(void)ui_emit_value(ic, UI_EV_SELECT, key, (int64_t)value);
}

/* The enabled choice step places from i, held to the ends; the count for none. */
static uint32_t dropdown_step(const ui_ctx* c, const ui_def* d, const ui_dropdown_state* s, uint32_t i, int32_t step)
{
	uint32_t n = dropdown_count(d, s);
	uint32_t at = i;
	uint8_t storage[ENTRY_LABEL];
	while (n != 0)
	{
		uint64_t key;
		bool enabled;
		if (step < 0)
		{
			if (at == 0 || at > n)
			{
				return n;
			}
			at -= 1;
		}
		else
		{
			at = at >= n ? 0 : at + 1;
			if (at >= n)
			{
				return n;
			}
		}
		(void)dropdown_choice(c, d, s, at, dd_slice_u8_make(storage, sizeof storage), &key, &enabled);
		if (enabled)
		{
			return at;
		}
	}
	return n;
}

/* Lists the choices below the dropdown, the one it holds the keyboard's row. */
static void dropdown_open(ui_input_ctx* ic, const ui_def* d, ui_dropdown_state* s)
{
	ui_ctx* c = ui_input_base(ic);
	uint32_t n = dropdown_count(d, s);
	uint32_t at = dropdown_index(c, d, s);
	uint8_t storage[ENTRY_LABEL];
	if (n == 0)
	{
		return;
	}
	if (ui_popup_list(ic, s->control.bounds, at < n ? at + 1 : 0) != DD_OK)
	{
		return; /* the window's popups are all open: the dropdown stays closed */
	}
	for (uint32_t i = 0; i < n; ++i)
	{
		ui_choice choice;
		uint64_t key;
		bool enabled;
		memset(&choice, 0, sizeof choice);
		choice.text = dropdown_choice(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &key, &enabled);
		choice.item = key;
		choice.flags = (enabled ? 0u : (uint32_t)UI_CHOICE_DISABLED) | (i == at ? (uint32_t)UI_CHOICE_CHECKED : 0u);
		if (ui_popup_add(ic, &choice) != DD_OK)
		{
			break;
		}
	}
	ui_ctx_dirty(c);
}

/* Type-ahead: the letters typed within the theme's wait choose the next choice they begin. */
static void dropdown_type(ui_input_ctx* ic, const ui_def* d, ui_dropdown_state* s, dd_string text)
{
	ui_ctx* c = ui_input_base(ic);
	uint32_t n = dropdown_count(d, s);
	uint32_t from = dropdown_index(c, d, s);
	uint8_t storage[ENTRY_LABEL];
	dd_string typed;
	bool single_char;
	if (n == 0)
	{
		return;
	}
	if (c->now - s->typed_at > (double)c->theme->metrics.type_ahead / 1000.0)
	{
		s->typed_len = 0;
	}
	s->typed_at = c->now;
	for (size_t at = 0; at < text.len;)
	{
		const size_t next = txt_utf8_next(text, at);
		const size_t step = next > at ? next - at : 1u;
		if ((size_t)s->typed_len + step > sizeof s->typed)
		{
			break;
		}
		memcpy(s->typed + s->typed_len, text.p + at, step);
		s->typed_len = (uint8_t)(s->typed_len + (uint8_t)step);
		at += step;
	}
	typed = dd_string_make(s->typed, s->typed_len);
	single_char = typed.len != 0 && txt_utf8_next(typed, 0) == typed.len;
	for (uint32_t k = 0; k < n; ++k)
	{
		/* The first letter alone moves on from the choice held; more letters look from it. */
		uint32_t i = (from < n ? from : 0) + k + (single_char ? 1u : 0u);
		uint64_t key;
		bool enabled;
		dd_string choice;
		i %= n;
		choice = dropdown_choice(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &key, &enabled);
		if (enabled && entry_starts_with(choice, typed))
		{
			dropdown_select(ic, d, s, i);
			return;
		}
	}
}

/* A key while the dropdown has the keyboard. Open: the keys that work its list stay with it, and Escape, Alt+Up and F4
   close it. Closed: Alt+Down, F4, Space and Enter open it, and the arrows, Home and End choose without it. */
static bool dropdown_key(ui_input_ctx* ic, const ui_def* d, ui_dropdown_state* s, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	uint32_t n = dropdown_count(d, s);
	uint32_t at = dropdown_index(c, d, s);
	bool alt = (in->mods & UI_MOD_ALT) != 0;
	bool plain = ui_key_plain(in);
	uint32_t to;
	if (ui_popup_is_open(c))
	{
		if (in->key == UI_KEY_ESCAPE || (alt && in->key == UI_KEY_UP) || in->key == UI_KEY_F1 + 3)
		{
			ui_popup_close(c);
			ui_ctx_dirty(c);
			return true;
		}
		if (!plain)
		{
			return false;
		}
		if (in->key == UI_KEY_DOWN || in->key == UI_KEY_UP)
		{
			return ui_popup_step(ic, in->key == UI_KEY_DOWN ? 1 : -1);
		}
		if (in->key == UI_KEY_PAGE_DOWN || in->key == UI_KEY_PAGE_UP)
		{
			return ui_popup_step(ic, in->key == UI_KEY_PAGE_DOWN ? 8 : -8);
		}
		if (in->key == UI_KEY_ENTER || in->key == UI_KEY_SPACE)
		{
			return ui_popup_choose(ic);
		}
		return false;
	}
	if ((alt && in->key == UI_KEY_DOWN) ||
	    (plain && (in->key == UI_KEY_F1 + 3 || in->key == UI_KEY_SPACE || in->key == UI_KEY_ENTER)))
	{
		dropdown_open(ic, d, s);
		return true;
	}
	if (!plain || n == 0)
	{
		return false;
	}
	if (in->key == UI_KEY_DOWN || in->key == UI_KEY_RIGHT)
	{
		to = dropdown_step(c, d, s, at >= n ? n : at, 1);
	}
	else if (in->key == UI_KEY_UP || in->key == UI_KEY_LEFT)
	{
		to = dropdown_step(c, d, s, at, -1);
	}
	else if (in->key == UI_KEY_HOME || in->key == UI_KEY_END)
	{
		to = dropdown_step(c, d, s, n, in->key == UI_KEY_HOME ? 1 : -1);
	}
	else
	{
		return false;
	}
	dropdown_select(ic, d, s, to);
	return true;
}

static bool dropdown_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_dropdown_state* s = (ui_dropdown_state*)state;
	bool open = ui_popup_is_open(c);
	uint32_t at = dropdown_index(c, d, s);
	if (ui_ctx_disabled(c))
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			ui_popup_close(c);
		}
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_DOWN:
		if (in->button != UI_POINTER_LEFT)
		{
			return false;
		}
		if ((s->control.flags & UI_NO_FOCUS) == 0)
		{
			ui_input_focus(ic);
		}
		if (open)
		{
			ui_popup_close(c);
			ui_ctx_dirty(c);
		}
		else
		{
			dropdown_open(ic, d, s);
		}
		return true;
	case UI_IN_WHEEL:
		if (!ui_ctx_focused(c) || open || in->delta.y == 0.0f)
		{
			return false;
		}
		dropdown_select(ic, d, s, dropdown_step(c, d, s, at, in->delta.y < 0.0f ? -1 : 1));
		return true;
	case UI_IN_TEXT:
		if (open || in->text.len == 0 || in->text.p[0] < 0x20)
		{
			return open;
		}
		dropdown_type(ic, d, s, in->text);
		return true;
	case UI_IN_KEY_DOWN: return dropdown_key(ic, d, s, in);
	default: return false;
	}
}

static void dropdown_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                           const ui_choice* choice)
{
	ui_ctx* c = ui_input_base(ic);
	ui_dropdown_state* s = (ui_dropdown_state*)state;
	(void)choice;
	if (news == UI_POPUP_CHOSEN)
	{
		dropdown_select(ic, d, s, row);
	}
	else if (news == UI_POPUP_HOT)
	{
		s->hot = row + 1;
	}
	ui_ctx_dirty(c);
}

static dd_status dropdown_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_dropdown_state* s = (ui_dropdown_state*)state;
	(void)d;
	switch (bound->kind)
	{
	case UI_BOUND_NONE:
		memset(&s->binding, 0, sizeof s->binding);
		s->bound = 0;
		s->key = 0;
		break;
	case UI_BOUND_RECORDS:
	{
		uint32_t at;
		if (ui_binding_field(&bound->as.records, UI_USE_TITLE, 0) == NULL)
		{
			return DD_INVALID_ARGUMENT;
		}
		s->binding = bound->as.records;
		s->bound = 1;
		at = ui_binding_find(&s->binding, s->key, s->value);
		if (at == UINT32_MAX)
		{
			s->value = 0;
			s->key = 0;
			if (ui_binding_count(&s->binding) != 0)
			{
				s->key = ui_record_key(&s->binding, ui_binding_at(&s->binding, ui_binding_record(&s->binding, 0)));
			}
		}
		else
		{
			s->value = at;
		}
		break;
	}
	case UI_BOUND_TEXT:
	case UI_BOUND_DOCUMENT:
	case UI_BOUND_DIFF:
	case UI_BOUND_BYTES:
	case UI_BOUND_PIXELS:
	case UI_BOUND_FORM: return DD_INVALID_ARGUMENT;
	}
	ui_popup_close(c);
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
	return DD_OK;
}

static void dropdown_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	(void)d;
	(void)state;
	(void)key;
	ui_ctx_relayout(c);
	ui_ctx_dirty(c);
}

static void dropdown_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_dropdown_state* s = (const ui_dropdown_state*)state;
	uint32_t n = dropdown_count(d, s);
	uint32_t at = dropdown_index(c, d, s);
	uint8_t storage[ENTRY_LABEL];
	node->value = (double)s->value;
	node->state |= UI_STATE_EXPANDABLE;
	node->actions |= UI_CAN_SELECT | UI_CAN_EXPAND | UI_CAN_COLLAPSE;
	if (ui_popup_is_open(c))
	{
		node->state |= UI_STATE_EXPANDED;
	}
	if (n > DROPDOWN_LISTED)
	{
		n = DROPDOWN_LISTED;
	}
	for (uint32_t i = 0; i < n; ++i)
	{
		ui_snapshot_entry choice;
		uint64_t key;
		bool enabled;
		dd_string text = dropdown_choice(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &key, &enabled);
		memset(&choice, 0, sizeof choice);
		choice.key = key;
		choice.role = UI_ROLE_LIST_ITEM;
		choice.name = text;
		choice.value = (double)i;
		choice.bounds = node->bounds;
		choice.state = UI_STATE_OFFSCREEN;
		choice.actions = UI_CAN_SELECT;
		if (i == at)
		{
			choice.state |= UI_STATE_SELECTED;
			node->text = entry_keep(c, text);
		}
		if (!enabled)
		{
			choice.state |= UI_STATE_DISABLED;
		}
		(void)ui_snapshot_add(sc, &choice);
	}
}

static dd_status dropdown_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_dropdown_state* s = (ui_dropdown_state*)state;
	uint32_t n = dropdown_count(d, s);
	uint8_t storage[ENTRY_LABEL];
	switch (action->kind)
	{
	case UI_DO_SELECT:
	{
		uint64_t want = action->key;
		bool by_position = false;
		if (want == 0 && action->number >= 0.0 && action->number <= 4294967295.0)
		{
			want = (uint64_t)action->number;
			by_position = dropdown_bound(s);
		}
		for (uint32_t i = 0; i < n; ++i)
		{
			uint64_t key;
			bool enabled;
			(void)dropdown_choice(c, d, s, i, dd_slice_u8_make(storage, sizeof storage), &key, &enabled);
			if (by_position ? (uint64_t)i == want : key == want)
			{
				if (!enabled)
				{
					return DD_ACCESS_DENIED;
				}
				dropdown_select(ic, d, s, i);
				return DD_OK;
			}
		}
		return DD_NOT_FOUND;
	}
	case UI_DO_EXPAND:
		if (!ui_popup_is_open(c))
		{
			dropdown_open(ic, d, s);
		}
		return DD_OK;
	case UI_DO_COLLAPSE:
		ui_popup_close(c);
		ui_ctx_dirty(c);
		return DD_OK;
	default: return DD_UNSUPPORTED;
	}
}

static void dropdown_close(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	(void)state;
	ui_popup_close(c);
}

static const ui_kind_ops dropdown_ops = {
	.kind = UI_DROPDOWN,
	.state_size = sizeof(ui_dropdown_state),
	.state_align = _Alignof(ui_dropdown_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_CHOICES | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS | UI_KIND_BINDS |
             UI_KIND_WHEEL,
	.role = UI_ROLE_COMBO_BOX,
	.check = dropdown_check,
	.update = dropdown_update,
	.measure = dropdown_measure,
	.paint = dropdown_paint,
	.input = dropdown_input,
	.popup = dropdown_popup,
	.bind = dropdown_bind,
	.changed = dropdown_changed,
	.snapshot = dropdown_snapshot,
	.act = dropdown_act,
	.close = dropdown_close,
};

const ui_kind_ops* ui_ops_dropdown(void)
{
	return &dropdown_ops;
}

/* ---- UI_COLOR ----------------------------------------------------------------------------------------------- */

/* Where the colour's parts lie: in the view, its row with the swatch and the text; in the picker, a popup of the
   control's own, the field of saturation (across) and brightness (up), the hue's bar and the alpha's. */
typedef struct color_parts
{
	ld_rectf row;
	ld_rectf swatch;
	ld_rectf text;
} color_parts;

typedef struct color_picker
{
	ld_rectf field;
	ld_rectf hue;
	ld_rectf alpha;
} color_picker;

enum
{
	COLOR_PART_NONE = 0,
	COLOR_PART_FIELD = 1, /* as ui_color_state.dragging names them */
	COLOR_PART_HUE = 2,
	COLOR_PART_ALPHA = 3
};

static uint32_t color_channel(ui_color v, uint32_t shift)
{
	return (v >> shift) & 0xFFu;
}

static uint32_t color_byte(float f)
{
	return (uint32_t)(ui_clampf(f, 0.0f, 1.0f) * 255.0f + 0.5f);
}

/* A colour's hue, saturation and brightness; a grey leaves the hue as it was. */
static void color_to_hsv(ui_color v, float* hue, float* saturation, float* brightness)
{
	float r = (float)color_channel(v, 0) / 255.0f;
	float g = (float)color_channel(v, 8) / 255.0f;
	float b = (float)color_channel(v, 16) / 255.0f;
	float hi = ui_maxf(r, ui_maxf(g, b));
	float lo = ui_minf(r, ui_minf(g, b));
	float span = hi - lo;
	float h;
	*brightness = hi;
	*saturation = hi > 0.0f ? span / hi : 0.0f;
	if (span <= 0.0f)
	{
		return;
	}
	if (hi == r)
	{
		h = (g - b) / span;
	}
	else if (hi == g)
	{
		h = 2.0f + (b - r) / span;
	}
	else
	{
		h = 4.0f + (r - g) / span;
	}
	h *= 60.0f;
	*hue = h < 0.0f ? h + 360.0f : h;
}

static ui_color color_from_hsv(float hue, float saturation, float brightness, float alpha)
{
	float h = fmodf(hue, 360.0f);
	float chroma;
	float x;
	float m;
	float r = 0.0f;
	float g = 0.0f;
	float b = 0.0f;
	if (h < 0.0f)
	{
		h += 360.0f;
	}
	h /= 60.0f;
	chroma = ui_clampf(brightness, 0.0f, 1.0f) * ui_clampf(saturation, 0.0f, 1.0f);
	x = chroma * (1.0f - fabsf(fmodf(h, 2.0f) - 1.0f));
	m = ui_clampf(brightness, 0.0f, 1.0f) - chroma;
	switch ((uint32_t)h)
	{
	case 0:
		r = chroma;
		g = x;
		break;
	case 1:
		r = x;
		g = chroma;
		break;
	case 2:
		g = chroma;
		b = x;
		break;
	case 3:
		g = x;
		b = chroma;
		break;
	case 4:
		r = x;
		b = chroma;
		break;
	default:
		r = chroma;
		b = x;
		break;
	}
	return color_byte(r + m) | (color_byte(g + m) << 8) | (color_byte(b + m) << 16) | (color_byte(alpha) << 24);
}

/* The picker's place from the value, where they disagree: a value set by the application or the agent. */
static void color_sync(ui_color_state* s)
{
	ui_color shown = color_from_hsv(s->hue, s->saturation, s->brightness, 1.0f);
	if ((shown & 0x00FFFFFFu) != (s->value & 0x00FFFFFFu))
	{
		color_to_hsv(s->value, &s->hue, &s->saturation, &s->brightness);
	}
	s->alpha = (float)(s->value >> 24) / 255.0f;
}

/* #RRGGBB, with AA after it where the colour is not opaque, written into out (at least 9 bytes). */
static dd_string color_hex(ui_color v, dd_slice_u8 out)
{
	return ui_ctrl_hex_color_format(v, false, out);
}

/* #RRGGBB or #RRGGBBAA, the # optional and the digits in either case. */
static bool color_parse(dd_string text, ui_color* out)
{
	return ui_ctrl_hex_color_parse(text, out);
}

static void color_popup_size_save(ui_color_state* s, ld_sizef size)
{
	s->popup = size;
}

static ld_sizef color_picker_size(const ui_ctx* c, ld_rectf b);

static ld_sizef color_popup_size_load(const ui_ctx* c, const ui_color_state* s)
{
	const float w = s->popup.width;
	const float h = s->popup.height;
	if (w > 0.0f && h > 0.0f)
	{
		return ui_sizef(w, h);
	}
	return color_picker_size(c, s->control.bounds);
}

static color_parts color_lay(const ui_ctx* c, ld_rectf b)
{
	const ui_metrics* m = &c->theme->metrics;
	color_parts parts;
	float row = ui_minf((float)m->control, b.height);
	float size = ui_maxf(0.0f, row - 2.0f * (float)m->unit);
	float gap = (float)m->gap;
	parts.row = ui_rectf(b.x, b.y, b.width, row);
	parts.swatch = ui_rectf(b.x + (float)m->unit, b.y + (row - size) * 0.5f, size * 1.5f, size);
	parts.text = ui_rectf(parts.swatch.x + parts.swatch.width + gap, b.y,
	                      ui_maxf(0.0f, b.x + b.width - (parts.swatch.x + parts.swatch.width + gap)), row);
	return parts;
}

/* The room round the picker's parts inside its popup. */
static float color_pad(const ui_ctx* c)
{
	return 2.0f * (float)c->theme->metrics.unit;
}

/* The picker's popup for a control of bounds b: as wide as the control, and no narrower than COLOR_WIDTH. */
static ld_sizef color_picker_size(const ui_ctx* c, ld_rectf b)
{
	float gap = (float)c->theme->metrics.gap;
	return ui_sizef(ui_maxf(b.width, (float)COLOR_WIDTH),
	                2.0f * color_pad(c) + (float)COLOR_FIELD + 2.0f * gap + 2.0f * (float)COLOR_BAR);
}

/* The picker's parts in a popup of size, in its dips from its top-left. */
static color_picker color_picker_lay(const ui_ctx* c, ld_sizef size)
{
	float pad = color_pad(c);
	float gap = (float)c->theme->metrics.gap;
	float width = ui_maxf(0.0f, size.width - 2.0f * pad);
	color_picker k;
	k.field = ui_rectf(pad, pad, width, (float)COLOR_FIELD);
	k.hue = ui_rectf(pad, k.field.y + k.field.height + gap, width, (float)COLOR_BAR);
	k.alpha = ui_rectf(pad, k.hue.y + k.hue.height + gap, width, (float)COLOR_BAR);
	return k;
}

/* The part a press at at takes: each reaches a little beyond its edges, so that its ends are easy to hit. */
static uint32_t color_part_at(const color_picker* k, ld_pointf at)
{
	if (ld_rectf_contains(ui_rectf_inset(k->field, -2.0f), at))
	{
		return COLOR_PART_FIELD;
	}
	if (ld_rectf_contains(ui_rectf_inset(k->hue, -2.0f), at))
	{
		return COLOR_PART_HUE;
	}
	if (ld_rectf_contains(ui_rectf_inset(k->alpha, -2.0f), at))
	{
		return COLOR_PART_ALPHA;
	}
	return COLOR_PART_NONE;
}

/* A point in dips as the layer's pixels, which a gradient is drawn in. */
static ld_pointf color_px(const ui_ctx* c, float x, float y)
{
	return ui_pointf(ui_px(c, x), ui_px(c, y));
}

/* r filled with a gradient from colour c0 at from to c1 at to, points in dips. */
static void color_gradient(ui_paint* p, ld_rectf r, ld_pointf from, ui_color c0, ld_pointf to, ui_color c1)
{
	ui_ctx* c = ui_paint_base(p);
	ld_pointf corners[4];
	draw_pointf_view outline;
	draw_polygon_style style;
	corners[0] = color_px(c, r.x, r.y);
	corners[1] = color_px(c, r.x + r.width, r.y);
	corners[2] = color_px(c, r.x + r.width, r.y + r.height);
	corners[3] = color_px(c, r.x, r.y + r.height);
	outline.p = corners;
	outline.len = 4;
	memset(&style, 0, sizeof style);
	style.fill = draw_paint_linear(color_px(c, from.x, from.y), ui_color_draw(c0), color_px(c, to.x, to.y),
	                               ui_color_draw(c1));
	draw_list_polygon(ui_paint_recorder(p), outline, &style);
}

/* The checks that show through what is transparent. */
static void color_checker(ui_paint* p, ld_rectf r)
{
	float cell = (float)COLOR_CHECKER;
	ui_paint_rect(p, r, 0xFFFFFFFFu);
	for (uint32_t y = 0; (float)y * cell < r.height; ++y)
	{
		for (uint32_t x = (y & 1u); (float)x * cell < r.width; x += 2)
		{
			ld_rectf square = ui_rectf(r.x + (float)x * cell, r.y + (float)y * cell, cell, cell);
			ui_paint_rect(p, ld_rectf_intersect(square, r), 0xFFCCCCCCu);
		}
	}
}

/* A marker across a bar at x: a light bar edged in dark. */
static void color_bar_marker(ui_paint* p, ld_rectf bar, float x)
{
	ld_rectf mark = ui_rectf(x - 2.0f, bar.y - 1.0f, 4.0f, bar.height + 2.0f);
	ui_paint_round(p, mark, 1.0f, 0xFFFFFFFFu);
	ui_paint_border(p, mark, 1.0f, 1.0f, 0xFF404040u);
}

static void color_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_color_state* s = (ui_color_state*)state;
	(void)d;
	color_sync(s);
	s->dragging = 0;
	ui_ctx_dirty(c);
}

/* The application wrote the value: the swatch, and the picker where it shows, follow it, a drag in hand going on. */
static void color_update(ui_ctx* c, const ui_def* d, void* state)
{
	(void)d;
	color_sync((ui_color_state*)state);
	ui_ctx_dirty(c);
}

static void color_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	ui_ctx* c = ui_layout_base(l);
	const ui_metrics* m = &c->theme->metrics;
	float row = (float)m->control;
	float swatch = (row - 2.0f * (float)m->unit) * 1.5f;
	(void)d;
	(void)state;
	(void)avail;
	*out = ui_sizef((float)m->unit + swatch + (float)m->gap +
	                    ui_text_size(c, UI_FACE_BODY, dd_string_cstr("#DDDDDDDD"), INFINITY, false).width +
	                    (float)m->pad_x,
	                row);
}

static void color_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	const ui_color_state* s = (const ui_color_state*)state;
	color_parts parts = color_lay(c, s->control.bounds);
	bool disabled = ui_ctx_disabled(c);
	bool hot = ui_ctx_hot(c) && !disabled;
	float radius = (float)t->metrics.radius;
	uint8_t storage[16];
	(void)d;
	ui_paint_round(p, parts.row, radius,
	               disabled ? ui_ctrl_color_fade(t->button, 0.5f) : (hot ? t->button_hover : t->button));
	ui_paint_border(p, parts.row, (float)t->metrics.border, radius, ui_popup_is_open(c) ? t->accent : t->border);
	color_checker(p, parts.swatch);
	ui_paint_rect(p, parts.swatch, disabled ? ui_ctrl_color_fade(s->value, 0.5f) : s->value);
	ui_paint_border(p, parts.swatch, (float)t->metrics.border, 0.0f, t->border);
	(void)ui_paint_text(p, entry_line_box(c, parts.row, parts.text.x, parts.text.x + parts.text.width), UI_FACE_BODY,
	                    color_hex(s->value, dd_slice_u8_make(storage, sizeof storage)),
	                    disabled ? t->text_disabled : t->button_text, UI_JUSTIFY_START, false);
	ui_paint_focus_ring(p, parts.row, radius);
}

/* The picker, in its popup: the field of the hue's saturations and brightnesses, the bar of hues, and the bar of the
   colour from transparent to opaque over the checks, each with a marker where the colour is. */
static void color_popup_paint(ui_paint* p, const ui_def* d, void* state, ld_sizef size)
{
	ui_ctx* c = ui_paint_base(p);
	const ui_theme* t = c->theme;
	ui_color_state* s = (ui_color_state*)state;
	color_picker k = color_picker_lay(c, size);
	ld_rectf all = ui_rectf(0.0f, 0.0f, size.width, size.height);
	float radius = (float)t->metrics.radius;
	(void)d;
	color_popup_size_save(s, size);
	ui_paint_round(p, all, radius, t->popup);
	ui_paint_border(p, all, (float)t->metrics.border, radius, t->popup_border);
	{
		ld_rectf f = k.field;
		float mid_y = f.y + f.height * 0.5f;
		float mid_x = f.x + f.width * 0.5f;
		float x = f.x + f.width * ui_clampf(s->saturation, 0.0f, 1.0f);
		float y = f.y + f.height * (1.0f - ui_clampf(s->brightness, 0.0f, 1.0f));
		ui_paint_rect(p, f, color_from_hsv(s->hue, 1.0f, 1.0f, 1.0f));
		color_gradient(p, f, ui_pointf(f.x, mid_y), 0xFFFFFFFFu, ui_pointf(f.x + f.width, mid_y), 0x00FFFFFFu);
		color_gradient(p, f, ui_pointf(mid_x, f.y), 0x00000000u, ui_pointf(mid_x, f.y + f.height), 0xFF000000u);
		ui_paint_border(p, ui_rectf(x - 6.0f, y - 6.0f, 12.0f, 12.0f), 2.0f, 6.0f, 0xFFFFFFFFu);
		ui_paint_border(p, ui_rectf(x - 7.0f, y - 7.0f, 14.0f, 14.0f), 1.0f, 7.0f, 0xFF404040u);
	}
	{
		ld_rectf h = k.hue;
		float segment = h.width / 6.0f;
		for (uint32_t i = 0; i < 6; ++i)
		{
			ld_rectf part = ui_rectf(h.x + segment * (float)i, h.y, segment, h.height);
			color_gradient(p, part, ui_pointf(part.x, h.y), color_from_hsv(60.0f * (float)i, 1.0f, 1.0f, 1.0f),
			               ui_pointf(part.x + segment, h.y), color_from_hsv(60.0f * (float)(i + 1), 1.0f, 1.0f, 1.0f));
		}
		color_bar_marker(p, h, h.x + h.width * ui_clampf(s->hue / 360.0f, 0.0f, 1.0f));
	}
	{
		ld_rectf a = k.alpha;
		color_checker(p, a);
		color_gradient(p, a, ui_pointf(a.x, a.y), s->value & 0x00FFFFFFu, ui_pointf(a.x + a.width, a.y),
		               s->value | 0xFF000000u);
		color_bar_marker(p, a, a.x + a.width * ui_clampf(s->alpha, 0.0f, 1.0f));
	}
}

/* The value taken: the view hears UI_EV_CHANGE where it moved, and UI_EV_COMMIT where it is done. */
static void color_take(ui_input_ctx* ic, ui_color_state* s, ui_color value, bool commit)
{
	ui_ctx* c = ui_input_base(ic);
	ui_ctx_dirty(c);
	if (value != s->value)
	{
		s->value = value;
		(void)ui_emit_value(ic, UI_EV_CHANGE, 0, (int64_t)value);
	}
	if (commit)
	{
		(void)ui_emit_value(ic, UI_EV_COMMIT, 0, (int64_t)s->value);
	}
}

/* The picker's part being dragged follows the pointer, at a point of its popup. */
static void color_drag(ui_input_ctx* ic, ui_color_state* s, const color_picker* k, ld_pointf at)
{
	switch (s->dragging)
	{
	case COLOR_PART_FIELD:
		s->saturation = k->field.width > 0.0f ? ui_clampf((at.x - k->field.x) / k->field.width, 0.0f, 1.0f) : 0.0f;
		s->brightness = k->field.height > 0.0f ? 1.0f - ui_clampf((at.y - k->field.y) / k->field.height, 0.0f, 1.0f)
		                                       : 0.0f;
		break;
	case COLOR_PART_HUE:
		s->hue = k->hue.width > 0.0f ? ui_clampf((at.x - k->hue.x) / k->hue.width, 0.0f, 1.0f) * 359.9f : 0.0f;
		break;
	case COLOR_PART_ALPHA:
		s->alpha = k->alpha.width > 0.0f ? ui_clampf((at.x - k->alpha.x) / k->alpha.width, 0.0f, 1.0f) : 1.0f;
		break;
	default: return;
	}
	color_take(ic, s, color_from_hsv(s->hue, s->saturation, s->brightness, s->alpha), false);
}

/* Opens the picker below the control, from the value it has now - what Escape goes back to - or closes it. */
static void color_open(ui_input_ctx* ic, ui_color_state* s, bool open)
{
	ui_ctx* c = ui_input_base(ic);
	if (ui_popup_is_open(c) == open)
	{
		return;
	}
	ui_ctx_dirty(c);
	s->dragging = 0;
	if (!open)
	{
		ui_popup_close(c);
		return;
	}
	s->before = s->value;
	color_sync(s);
	{
		const ld_sizef want = color_picker_size(c, s->control.bounds);
		color_popup_size_save(s, want);
		(void)ui_popup_custom(ic, s->control.bounds, want); /* DD_LIMIT: none shows */
	}
}

/* A value the application's tables or the agent named: the picker follows it. */
static void color_set(ui_input_ctx* ic, ui_color_state* s, ui_color value)
{
	ui_color was = s->value;
	s->value = value;
	color_sync(s);
	s->value = was;
	color_take(ic, s, value, true);
}

/* A key while the colour has the keyboard, the picker's keys among them: they stay with the control while it shows.
   Enter, Space and F4 open and close it, Alt+Down opens and Alt+Up closes it, Escape closes it and puts back the
   colour it opened with; while it shows, Left and Right move the hue (with Shift the saturation), Up and Down the
   brightness, each step committed. */
static bool color_key(ui_input_ctx* ic, ui_color_state* s, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	bool open = ui_popup_is_open(c);
	bool alt = (in->mods & UI_MOD_ALT) != 0 && (in->mods & (UI_MOD_CTRL | UI_MOD_META)) == 0;
	float hue = s->hue;
	float brightness = s->brightness;
	float saturation = s->saturation;
	if (alt && (in->key == UI_KEY_DOWN || in->key == UI_KEY_UP))
	{
		color_open(ic, s, in->key == UI_KEY_DOWN);
		return true;
	}
	if (!ui_key_plain(in))
	{
		return false;
	}
	switch (in->key)
	{
	case UI_KEY_ENTER:
	case UI_KEY_SPACE:
	case UI_KEY_F1 + 3: /* F4 */
		if ((in->mods & UI_MOD_REPEAT) == 0)
		{
			color_open(ic, s, !open);
		}
		return true;
	case UI_KEY_ESCAPE:
		if (!open)
		{
			return false;
		}
		color_set(ic, s, s->before);
		color_open(ic, s, false);
		return true;
	case UI_KEY_LEFT:
	case UI_KEY_RIGHT:
		if (!open)
		{
			return false;
		}
		if ((in->mods & UI_MOD_SHIFT) != 0)
		{
			saturation = ui_clampf(saturation + (in->key == UI_KEY_RIGHT ? 0.02f : -0.02f), 0.0f, 1.0f);
		}
		else
		{
			hue = fmodf(hue + (in->key == UI_KEY_RIGHT ? 3.0f : 357.0f), 360.0f);
		}
		break;
	case UI_KEY_UP:
	case UI_KEY_DOWN:
		if (!open)
		{
			return false;
		}
		brightness = ui_clampf(brightness + (in->key == UI_KEY_UP ? 0.02f : -0.02f), 0.0f, 1.0f);
		break;
	default: return false;
	}
	s->hue = hue;
	s->saturation = saturation;
	s->brightness = brightness;
	color_take(ic, s, color_from_hsv(hue, saturation, brightness, s->alpha), true);
	return true;
}

static bool color_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_color_state* s = (ui_color_state*)state;
	(void)d;
	if (ui_ctx_disabled(c))
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_FOCUS:
		if (in->value == 0)
		{
			color_open(ic, s, false);
		}
		ui_ctx_dirty(c);
		return true;
	case UI_IN_POINTER_DOWN:
		if (in->button != UI_POINTER_LEFT || !ld_rectf_contains(color_lay(c, s->control.bounds).row, in->at))
		{
			return false;
		}
		if ((s->control.flags & UI_NO_FOCUS) == 0)
		{
			ui_input_focus(ic);
		}
		color_open(ic, s, !ui_popup_is_open(c));
		return true;
	case UI_IN_KEY_DOWN: return color_key(ic, s, in);
	default: return false;
	}
}

/* The pointer in the picker, at in its popup's dips: a press on a part drags it, and its release commits. */
static bool color_popup_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_color_state* s = (ui_color_state*)state;
	color_picker k = color_picker_lay(c, color_popup_size_load(c, s));
	(void)d;
	switch (in->kind)
	{
	case UI_IN_POINTER_DOWN:
	{
		uint32_t part = color_part_at(&k, in->at);
		if (in->button != UI_POINTER_LEFT || part == COLOR_PART_NONE || ui_ctx_disabled(c))
		{
			return true;
		}
		s->dragging = (uint8_t)part;
		ui_input_capture(ic);
		color_drag(ic, s, &k, in->at);
		return true;
	}
	case UI_IN_POINTER_MOVE:
		if (s->dragging != 0)
		{
			color_drag(ic, s, &k, in->at);
		}
		return true;
	case UI_IN_POINTER_UP:
		if (in->button != UI_POINTER_LEFT || s->dragging == 0)
		{
			return true;
		}
		s->dragging = 0;
		ui_input_release(ic);
		color_take(ic, s, s->value, true);
		return true;
	case UI_IN_CAPTURE_LOST:
		if (s->dragging == 0)
		{
			return true;
		}
		s->dragging = 0;
		color_take(ic, s, s->value, true);
		return true;
	default: return false;
	}
}

/* The picker was dismissed - a press outside it: what was picked stays, a drag cut short committed. */
static void color_popup(ui_input_ctx* ic, const ui_def* d, void* state, uint32_t news, uint32_t row,
                        const ui_choice* choice)
{
	ui_color_state* s = (ui_color_state*)state;
	(void)d;
	(void)row;
	(void)choice;
	if (news != UI_POPUP_DISMISSED)
	{
		return;
	}
	if (s->dragging != 0)
	{
		s->dragging = 0;
		color_take(ic, s, s->value, true);
	}
	ui_ctx_dirty(ui_input_base(ic));
}

static void color_close(ui_ctx* c, const ui_def* d, void* state)
{
	ui_color_state* s = (ui_color_state*)state;
	(void)d;
	s->dragging = 0;
	ui_popup_close(c);
}

static void color_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_color_state* s = (const ui_color_state*)state;
	uint8_t storage[16];
	(void)d;
	node->value = (double)s->value;
	node->min = 0.0;
	node->max = 4294967295.0;
	node->text = entry_keep(c, color_hex(s->value, dd_slice_u8_make(storage, sizeof storage)));
	node->state |= UI_STATE_EXPANDABLE;
	if (ui_popup_is_open(c))
	{
		node->state |= UI_STATE_EXPANDED;
	}
	node->actions |= UI_CAN_SET_VALUE | UI_CAN_SET_TEXT | UI_CAN_PRESS | UI_CAN_EXPAND | UI_CAN_COLLAPSE;
}

static dd_status color_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_color_state* s = (ui_color_state*)state;
	ui_color value;
	(void)d;
	if (ui_ctx_disabled(ui_input_base(ic)))
	{
		return DD_ACCESS_DENIED;
	}
	switch (action->kind)
	{
	case UI_DO_SET_VALUE:
		if (!(action->number >= 0.0 && action->number <= 4294967295.0) || action->number != floor(action->number))
		{
			return DD_INVALID_ARGUMENT;
		}
		color_set(ic, s, (ui_color)action->number);
		return DD_OK;
	case UI_DO_SET_TEXT:
		if (!color_parse(action->text, &value))
		{
			return DD_INVALID_ARGUMENT;
		}
		color_set(ic, s, value);
		return DD_OK;
	case UI_DO_PRESS:
	case UI_DO_EXPAND:
	case UI_DO_COLLAPSE:
	{
		bool open = action->kind == UI_DO_PRESS ? !ui_popup_is_open(ui_input_base(ic)) : action->kind == UI_DO_EXPAND;
		color_open(ic, s, open);
		return open == ui_popup_is_open(ui_input_base(ic)) ? DD_OK : DD_LIMIT;
	}
	default: return DD_UNSUPPORTED;
	}
}

static const ui_kind_ops color_ops = {
	.kind = UI_COLOR,
	.state_size = sizeof(ui_color_state),
	.state_align = _Alignof(ui_color_state),
	.flags = UI_KIND_FOCUSABLE | UI_KIND_STATE | UI_KIND_HOVER | UI_KIND_PRESS,
	.role = UI_ROLE_COLOR_WELL,
	.init = color_init,
	.update = color_update,
	.measure = color_measure,
	.paint = color_paint,
	.input = color_input,
	.popup = color_popup,
	.snapshot = color_snapshot,
	.act = color_act,
	.close = color_close,
	.popup_paint = color_popup_paint,
	.popup_input = color_popup_input,
};

const ui_kind_ops* ui_ops_color(void)
{
	return &color_ops;
}
